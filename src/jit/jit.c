#include "dreampsx/jit.h"
#include "dreampsx/fast_cpu.h"
#include <stddef.h>
#include <string.h>

#if !defined(__sh__)

/* Hors SH4 : pas de compilateur dynamique, on utilise l'interpreteur rapide. */
bool psx_jit_available(void) { return false; }
bool psx_jit_init(PsxMachine *m, void *b, size_t s) { (void)m; (void)b; (void)s; return false; }
bool psx_jit_run_ex(PsxMachine *m, uint32_t c, uint32_t mx, uint32_t *d) { return psx_fast_run_ex(m, c, mx, d); }
bool psx_jit_run(PsxMachine *m, uint32_t c) { return psx_fast_run(m, c); }
void psx_jit_get_stats(PsxJitStats *o) { if (o) memset(o, 0, sizeof *o); }

#else

#ifdef DREAMPSX_KOS
#include <arch/cache.h>
#include <arch/timer.h>
#ifdef JIT_PROF
#define JNOW() ((uint32_t)timer_us_gettime64())
#else
#define JNOW() 0u
#endif
#else
#define JNOW() 0u
#endif

/* ============================================================================================================
 * Convention du code genere
 *   uint32_t bloc(uint32_t *gpr [r4], uint8_t *ram [r5], JitCtx *ctx [r6])
 *   r8 = &gpr[0], r9 = &gpr[16], r10 = ram, r11 = ctx (registres sauvegardes : r8-r14)
 *   r12 = 0x5f800003 (test d'adresse de mot), r13 = masque de la RAM, r14 = carte du code
 *   r0-r3 : temporaires (r0 sert d'index pour les acces RAM)
 *   retour : 0 = bloc termine (ctx->next_pc), 1 = abandon avant une instruction (ctx->bail_pc, ctx->bail_info)
 * Les registres PS1 vivent dans gpr[] en memoire : a chaque frontiere d'instruction l'etat est coherent, ce qui permet
 * d'abandonner un bloc n'importe ou en laissant l'instruction fautive au chemin lent.
 * ============================================================================================================ */

typedef struct {
    uint32_t next_pc;     /* 0  */
    uint32_t cycles;      /* 1  */
    uint32_t bail_pc;     /* 2  */
    uint32_t bail_info;   /* 3 : cycles | ninsn<<12 | ld_reg<<20 | ld_idx<<28 */
    uint32_t dirty;       /* 4 */
    uint32_t slot[2];     /* 5, 6 : valeurs de chargements en attente */
    uint32_t codemap;     /* 7 : adresse de la carte du code */
    uint32_t lim;         /* 8 : limite de cycles du chainage (acc >= lim<<12 -> retour au dispatcher) */
    uint32_t acc;         /* 9 : cumul (cycles<<12 | instructions) des blocs executes depuis l'appel */
    uint32_t link;        /* 10 : enregistrement de lien du dernier bloc sorti par un stub non relie */
    uint32_t ldinfo;      /* 11 : chargement en attente a la sortie (reg | slot<<8) */
    uint32_t tmp;         /* 12 : valeur lue par h_load */
    uint32_t scratch;     /* 13 : adresse de la memoire rapide - 0x1f800000 */
    uint32_t jr, jr_load; /* 14, 15 : tables des sauts */
} JitCtx;

enum { C_NPC = 0, C_CYC = 1, C_BPC = 2, C_BINFO = 3, C_DIRTY = 4, C_SLOT = 5, C_CMAP = 7, C_LIM = 8, C_ACC = 9, C_LINK = 10, C_LDI = 11, C_TMP = 12 };

typedef uint32_t (*JitFn)(uint32_t *, uint8_t *, JitCtx *);

#define JIT_MAX_INSNS 16u            /* longueur visee ; en cas d'echec (constantes trop loin...), on retente plus court */
#ifndef JIT_BATCH_CYCLES
#define JIT_BATCH_CYCLES PSX_FAST_BATCH_CYCLES
#endif
#ifndef JIT_BATCH_MAX
#define JIT_BATCH_MAX (2u * JIT_BATCH_CYCLES)
#endif
#define TBL_GAME 32768u
#define TBL_KERNEL 8192u                /* les 64 premiers Kio (noyau du BIOS) ont leur propre zone : le jeu ne les chasse jamais */
#define TBL_SIZE (TBL_GAME + TBL_KERNEL)
#define MAP_SIZE (PSX_RAM_SIZE >> PSX_CODE_MAP_SHIFT)

typedef struct { uint32_t pc; JitFn fn; uint16_t cycles; uint8_t ninsn; uint8_t state; uint8_t ldreg, ldslot; uint8_t entld; bool hle; uint32_t body; } Entry;   /* state 1 = bloc, 2 = aucun */

/* Disposition memoire : les donnees ecrites en permanence (ctx, compteurs) sont isolees sur leurs propres pages de 4 Kio,
 * jamais voisines du tampon de code. Sous Flycast (et tout emulateur qui detecte le code auto-modifiable par page), une ecriture
 * sur une page contenant du code deja traduit declenche une invalidation tres couteuse. */
typedef struct { uint32_t target; uint32_t *lit; uint32_t done; } Link;
#define LINK_MAX 24576u

/* Sauts par registre (retours de fonction surtout) : le code genere cherche lui-meme sa cible ici, sans repasser par le dispatcher. */
typedef struct { uint32_t pc, body; } JrSlot;
#define JR_SLOTS 1024u              /* valeur utilisee dans l'assembleur ci-dessous */

static struct {
    JitCtx ctx;
    PsxJitStats st;
    char pad0[4096];
    bool ready;
    PsxMachine *m;
    uint16_t *code;
    size_t cap_hw, used_hw;
    Entry tbl[TBL_SIZE];
    uint8_t map[MAP_SIZE];
    Link links[LINK_MAX];
    unsigned nlinks;
    char pad1[4096];
    JrSlot jr[JR_SLOTS];           /* cibles recentes des sauts par registre */
    JrSlot jr_load[JR_SLOTS];      /* idem, arrivee avec un chargement en attente : cle = pc ^ (registre << 21), valeur dans ctx->slot[0] */
    char pad2[4096];
} J __attribute__((aligned(4096)));

/* Position d'un bloc dans la table. Les bits hauts sont melanges : BIOS (0xbfc0xxxx), noyau (0x0000xxxx) et jeu (0x800xxxxx) tournent en
 * meme temps, et ne doivent pas s'ejecter mutuellement (chaque ejection coute une retraduction). */
static inline uint32_t tbl_index(uint32_t pc, unsigned entry_ld)
{
    const uint32_t phys = pc & 0x1fffffffu;
    if (phys < 0x10000u) return TBL_GAME + (((pc >> 2) ^ (entry_ld ? TBL_KERNEL / 2u : 0u)) & (TBL_KERNEL - 1u));
    return ((pc >> 2) ^ (pc >> 17) ^ (entry_ld ? TBL_GAME / 2u : 0u)) & (TBL_GAME - 1u);
}

/* Deux places possibles par bloc : deux blocs qui tomberaient au meme endroit ne se chassent plus a tour de role.
 * Rend l'entree du bloc si elle existe, sinon une place a prendre (libre de preference). */
static inline Entry *tbl_find(uint32_t pc, unsigned entry_ld)
{
    const uint32_t i = tbl_index(pc, entry_ld);
    Entry *const a = &J.tbl[i];
    Entry *b;
    static unsigned turn;
    if (a->pc == pc && a->entld == entry_ld && a->state != 0u) return a;
    b = &J.tbl[i ^ (i >= TBL_GAME ? TBL_KERNEL / 4u : TBL_GAME / 4u)];
    if (b->pc == pc && b->entld == entry_ld && b->state != 0u) return b;
    if (a->state == 0u) return a;
    if (b->state == 0u) return b;
    return (++turn & 1u) ? a : b;
}

/* ------------------------------------------------------------------------------------------------ */
/* Encodage SH4                                                                                        */

#define R_(n) ((unsigned)(n))
#define OP_MOV(n, m)    (0x6003u | R_(n) << 8 | R_(m) << 4)
#define OP_ADD(n, m)    (0x300cu | R_(n) << 8 | R_(m) << 4)
#define OP_ADDV(n, m)   (0x300fu | R_(n) << 8 | R_(m) << 4)
#define OP_SUB(n, m)    (0x3008u | R_(n) << 8 | R_(m) << 4)
#define OP_SUBV(n, m)   (0x300bu | R_(n) << 8 | R_(m) << 4)
#define OP_AND(n, m)    (0x2009u | R_(n) << 8 | R_(m) << 4)
#define OP_OR(n, m)     (0x200bu | R_(n) << 8 | R_(m) << 4)
#define OP_XOR(n, m)    (0x200au | R_(n) << 8 | R_(m) << 4)
#define OP_NOT(n, m)    (0x6007u | R_(n) << 8 | R_(m) << 4)
#define OP_NEG(n, m)    (0x600bu | R_(n) << 8 | R_(m) << 4)
#define OP_EXTUB(n, m)  (0x600cu | R_(n) << 8 | R_(m) << 4)
#define OP_EXTSW(n, m)  (0x600fu | R_(n) << 8 | R_(m) << 4)
#define OP_EXTUW(n, m)  (0x600du | R_(n) << 8 | R_(m) << 4)
#define OP_ADDI(n, i)   (0x7000u | R_(n) << 8 | ((unsigned)(i) & 0xffu))
#define OP_MOVI(n, i)   (0xe000u | R_(n) << 8 | ((unsigned)(i) & 0xffu))
#define OP_LDL(n, m, d) (0x5000u | R_(n) << 8 | R_(m) << 4 | ((unsigned)(d) & 15u))   /* mov.l @(d*4,Rm),Rn */
#define OP_STL(n, m, d) (0x1000u | R_(n) << 8 | R_(m) << 4 | ((unsigned)(d) & 15u))   /* mov.l Rm,@(d*4,Rn) */
#define OP_CMPEQ(n, m)  (0x3000u | R_(n) << 8 | R_(m) << 4)
#define OP_CMPGT(n, m)  (0x3007u | R_(n) << 8 | R_(m) << 4)
#define OP_CMPHI(n, m)  (0x3006u | R_(n) << 8 | R_(m) << 4)
#define OP_CMPHS(n, m)  (0x3002u | R_(n) << 8 | R_(m) << 4)
#define OP_JMP(n)       (0x402bu | R_(n) << 8)
#define OP_CMPPZ(n)     (0x4011u | R_(n) << 8)
#define OP_CMPPL(n)     (0x4015u | R_(n) << 8)
#define OP_MOVT(n)      (0x0029u | R_(n) << 8)
#define OP_TST(n, m)    (0x2008u | R_(n) << 8 | R_(m) << 4)
#define OP_TSTI0(i)     (0xc800u | ((unsigned)(i) & 0xffu))
#define OP_BT(d)        (0x8900u | ((unsigned)(d) & 0xffu))
#define OP_BF(d)        (0x8b00u | ((unsigned)(d) & 0xffu))
#define OP_BRA(d)       (0xa000u | ((unsigned)(d) & 0xfffu))
#define OP_NOP          0x0009u
#define OP_RTS          0x000bu
#define OP_SHLL(n)      (0x4000u | R_(n) << 8)
#define OP_SHLR(n)      (0x4001u | R_(n) << 8)
#define OP_SHLL2(n)     (0x4008u | R_(n) << 8)
#define OP_SHLR2(n)     (0x4009u | R_(n) << 8)
#define OP_SHLL8(n)     (0x4018u | R_(n) << 8)
#define OP_SHLR8(n)     (0x4019u | R_(n) << 8)
#define OP_SHLL16(n)    (0x4028u | R_(n) << 8)
#define OP_SHLR16(n)    (0x4029u | R_(n) << 8)
#define OP_SHLD(n, m)   (0x400du | R_(n) << 8 | R_(m) << 4)
#define OP_SHAD(n, m)   (0x400cu | R_(n) << 8 | R_(m) << 4)
#define OP_LDL_R0(n, m) (0x000eu | R_(n) << 8 | R_(m) << 4)    /* mov.l @(R0,Rm),Rn */
#define OP_LDW_R0(n, m) (0x000du | R_(n) << 8 | R_(m) << 4)
#define OP_LDB_R0(n, m) (0x000cu | R_(n) << 8 | R_(m) << 4)
#define OP_STL_R0(n, m) (0x0006u | R_(n) << 8 | R_(m) << 4)    /* mov.l Rm,@(R0,Rn) */
#define OP_STW_R0(n, m) (0x0005u | R_(n) << 8 | R_(m) << 4)
#define OP_STB_R0(n, m) (0x0004u | R_(n) << 8 | R_(m) << 4)
#define OP_PUSH(m)      (0x2006u | 15u << 8 | R_(m) << 4)      /* mov.l Rm,@-R15 */
#define OP_POP(n)       (0x6006u | R_(n) << 8 | 15u << 4)      /* mov.l @R15+,Rn */
#define OP_LITL(n)      (0xd000u | R_(n) << 8)                 /* mov.l @(disp,PC),Rn */
#define OP_LITW(n)      (0x9000u | R_(n) << 8)                 /* mov.w @(disp,PC),Rn */

/* ------------------------------------------------------------------------------------------------ */
/* Etat d'emission                                                                                     */

typedef struct { size_t at; uint32_t val; bool is32; unsigned uniq; } Lit;
typedef struct { size_t bra_at; uint32_t pc, info; uint32_t ins; size_t resume; uint8_t kind, host; } Stub;   /* kind : 0 abandon, 1 chargement, 2 ecriture (aide C d'abord) */
typedef struct { bool valid; uint8_t reg, slot; } Pend;

static struct {
    uint16_t *buf;
    size_t n, cap;
    bool fail, too_far;
    Lit lit[160];  unsigned nlit;
    size_t uniq_at[4];
    Stub stub[24]; unsigned nstub;
    bool in_delay;
    /* cache de registres du bloc : r4-r7 gardent des registres PS1 deja lus ou calcules. Toute ecriture va aussi en memoire : l'etat PS1 est donc
     * toujours complet dans gpr[], et un abandon peut se faire n'importe ou. */
    uint8_t cached[4];          /* registre PS1 + 1, 0 = libre */
    uint8_t turn, locked, held; /* locked : utilises par l'instruction en cours ; held : jusqu'a la fin du bloc */
    uint32_t known, value[32];  /* registres dont la valeur est connue a la traduction */
    /* cible de la branche finale : 0 = deja dans ctx->next_pc, 1 = constante tg[0], 2 = tg[0] ou tg[1] selon le registre cond */
    uint8_t npc_mode, cond;
    bool taken_if_set;
    uint32_t tg[2];
    uint8_t base;       /* registre de base de l'acces memoire en cours : r10 (RAM) ou r3 (memoire rapide) */
    bool no_code;       /* l'adresse n'est pas en RAM : rien a verifier dans la carte du code */
    uint32_t written;   /* registres PS1 modifies depuis le debut du bloc */
    bool commit;        /* le chargement en cours peut etre ecrit tout de suite */
} E;

static void em(unsigned op) { if (E.n >= E.cap) { E.fail = true; return; } E.buf[E.n++] = (uint16_t)op; }

static void em_lit32(unsigned reg, uint32_t v)
{
    if (E.nlit >= 160u) { E.fail = true; return; }
    E.lit[E.nlit++] = (Lit){ E.n, v, true, 0u };
    em(OP_LITL(reg));
}
static void em_lit16(unsigned reg, int32_t v)
{
    if (E.nlit >= 160u) { E.fail = true; return; }
    E.lit[E.nlit++] = (Lit){ E.n, (uint32_t)v & 0xffffu, false, 0u };
    em(OP_LITW(reg));
}

static void em_lit32_uniq(unsigned reg, unsigned id)
{
    if (E.nlit >= 160u) { E.fail = true; return; }
    E.lit[E.nlit++] = (Lit){ E.n, 0u, true, id + 1u };
    em(OP_LITL(reg));
}

/* constante 32 bits dans un registre hote */
static void em_const(unsigned reg, uint32_t v)
{
    const int32_t s = (int32_t)v;
    if (s >= -128 && s <= 127) em(OP_MOVI(reg, s));
    else if (s >= -32768 && s <= 32767) em_lit16(reg, s);
    else em_lit32(reg, v);
}

/* registres PS1 */
static void rc_clear(void) { memset(E.cached, 0, sizeof E.cached); }

static void rc_drop(unsigned g) { for (unsigned i = 0u; i < 4u; ++i) if (E.cached[i] == g + 1u) E.cached[i] = 0u; }

/* Un registre SH4 libre parmi r4-r7. */
static unsigned rc_alloc(void)
{
    const unsigned busy = E.locked | E.held;
    unsigned i;
    for (i = 0u; i < 4u; ++i) if (E.cached[i] == 0u && !((busy >> i) & 1u)) break;
    if (i == 4u) do { i = E.turn++ & 3u; } while ((busy >> i) & 1u);
    E.cached[i] = 0u;
    E.locked |= (uint8_t)(1u << i);
    return 4u + i;
}

static void ld_memory(unsigned host, unsigned g)
{
    if (g == 0u) em(OP_MOVI(host, 0));
    else if (g < 16u) em(OP_LDL(host, 8, g));
    else em(OP_LDL(host, 9, g - 16u));
}

/* Registre SH4 contenant le registre PS1 g (a ne pas modifier). */
static unsigned src(unsigned g)
{
    unsigned h;
    for (unsigned i = 0u; i < 4u; ++i) if (E.cached[i] == g + 1u) { E.locked |= (uint8_t)(1u << i); return 4u + i; }
    h = rc_alloc();
    ld_memory(h, g);
    E.cached[h - 4u] = (uint8_t)(g + 1u);
    return h;
}

/* Copie du registre PS1 g dans un registre SH4 donne. */
static void ldg(unsigned host, unsigned g)
{
    for (unsigned i = 0u; i < 4u; ++i) if (E.cached[i] == g + 1u) { if (host != 4u + i) em(OP_MOV(host, 4u + i)); return; }
    ld_memory(host, g);
}

static void st_memory(unsigned g, unsigned host) { if (g < 16u) em(OP_STL(8, host, g)); else em(OP_STL(9, host, g - 16u)); }

static void stg(unsigned g, unsigned host)
{
    if (g == 0u) return;
    st_memory(g, host);
    E.written |= 1u << g;
    rc_drop(g); E.known &= ~(1u << g);
}

/* Destination de l'instruction en cours : un registre SH4 neuf, ou celui de `from` s'il contient deja g (calcul sur place). */
static unsigned dst_new(unsigned g) { rc_drop(g); { const unsigned h = rc_alloc(); E.cached[h - 4u] = (uint8_t)(g + 1u); return h; } }
static unsigned dst_from(unsigned g, unsigned from)
{
    unsigned h;
    if (from >= 4u && from < 8u && E.cached[from - 4u] == g + 1u) return from;
    h = dst_new(g);
    em(OP_MOV(h, from));
    return h;
}
static void put(unsigned g, unsigned host) { st_memory(g, host); E.written |= 1u << g; E.known &= ~(1u << g); }
static void put_const(unsigned g, uint32_t v)
{
    const unsigned d = dst_new(g);
    em_const(d, v);
    st_memory(g, d);
    E.written |= 1u << g;
    E.known |= 1u << g; E.value[g] = v;
}
static bool is_known(unsigned g) { return g == 0u || ((E.known >> g) & 1u) != 0u; }
static uint32_t known_value(unsigned g) { return g == 0u ? 0u : E.value[g]; }


/* Garde : apres un test positionnant T. ok_if_t : T=1 signifie "tout va bien". Sinon on saute vers un stub d'abandon. */
static void em_guard(bool ok_if_t, uint32_t pc, uint32_t ndone, uint32_t cyc, const Pend *p)
{
    if (E.nstub >= 24u) { E.fail = true; return; }
    E.stub[E.nstub].kind = 0u;
    em(ok_if_t ? OP_BT(1) : OP_BF(1));
    E.stub[E.nstub].bra_at = E.n;
    E.stub[E.nstub].pc = pc;
    E.stub[E.nstub].info = cyc | (ndone << 12) | ((p->valid ? (uint32_t)p->reg : 0u) << 20) | ((p->valid ? (uint32_t)p->slot : 0u) << 28) | (E.in_delay ? 0x20000000u : 0u);
    E.nstub++;
    em(OP_BRA(0));      /* deplacement complete a la fin */
    em(OP_NOP);
}

/* ------------------------------------------------------------------------------------------------ */
/* Classification                                                                                      */

typedef enum { K_UNSUP, K_ALU, K_ALU_TRAP, K_LOAD, K_STORE, K_BRANCH, K_GTE, K_UNALIGNED } Kind;

static uint32_t special_zero_mask(uint32_t fn)
{
    const uint32_t RS = 0x03e00000u, RT = 0x001f0000u, RD = 0x0000f800u, SH = 0x000007c0u;
    switch (fn) {
    case 0x00: case 0x02: case 0x03: return RS;
    case 0x04: case 0x06: case 0x07: return SH;
    case 0x08: return RT | RD | SH;
    case 0x09: return RT | SH;
    case 0x21: case 0x23: case 0x24: case 0x25: case 0x26: case 0x27: case 0x2a: case 0x2b: return SH;
    case 0x20: case 0x22: return SH;
    case 0x10: case 0x12: return RS | RT | SH;
    case 0x11: case 0x13: return RT | RD | SH;
    case 0x18: case 0x19: case 0x1a: case 0x1b: return RD | SH;
    default: return 0u;
    }
}

static Kind kind_of(uint32_t ins)
{
    const uint32_t op = ins >> 26, fn = ins & 63u, rt = (ins >> 16) & 31u;
    switch (op) {
    case 0x00:
        if (ins & special_zero_mask(fn)) return K_UNSUP;
        switch (fn) {
        case 0x00: case 0x02: case 0x03: case 0x04: case 0x06: case 0x07:
        case 0x21: case 0x23: case 0x24: case 0x25: case 0x26: case 0x27: case 0x2a: case 0x2b:
        case 0x10: case 0x11: case 0x12: case 0x13: case 0x18: case 0x19: case 0x1a: case 0x1b: return K_ALU;
        case 0x20: case 0x22: return K_ALU_TRAP;
        case 0x08: case 0x09: return K_BRANCH;
        default: return K_UNSUP;
        }
    case 0x01: return (rt == 0u || rt == 1u || rt == 16u || rt == 17u) ? K_BRANCH : K_UNSUP;
    case 0x02: case 0x03: case 0x04: case 0x05: return K_BRANCH;
    case 0x06: case 0x07: return rt == 0u ? K_BRANCH : K_UNSUP;
    case 0x08: return K_ALU_TRAP;
    case 0x09: case 0x0a: case 0x0b: case 0x0c: case 0x0d: case 0x0e: case 0x0f: return K_ALU;
    case 0x20: case 0x21: case 0x23: case 0x24: case 0x25: return K_LOAD;
    case 0x28: case 0x29: case 0x2b: return K_STORE;
    case 0x22: case 0x26: case 0x2a: case 0x2e: return J.m->lite ? K_UNALIGNED : K_UNSUP;    /* LWL LWR SWL SWR */
    case 0x12:                                                    /* GTE : seulement en mode allege (resultat immediat) et coprocesseur actif */
        if (!J.m->lite || !(J.m->cop0_status & 0x40000000u)) return K_UNSUP;
        if (ins & 0x02000000u) return psx_gte_command_cycles(ins) ? K_GTE : K_UNSUP;
        if (ins & 0x7ffu) return K_UNSUP;
        { const uint32_t sub = (ins >> 21) & 31u; return (sub == 0u || sub == 2u || sub == 4u || sub == 6u) ? K_GTE : K_UNSUP; }
    case 0x32: case 0x3a: return (J.m->lite && (J.m->cop0_status & 0x40000000u)) ? K_GTE : K_UNSUP;
    default: return K_UNSUP;
    }
}

/* registre ecrit (annule un chargement en attente visant le meme registre) ; 0 = aucun */
static unsigned dest_of(uint32_t ins)
{
    const uint32_t op = ins >> 26, rt = (ins >> 16) & 31u, rd = (ins >> 11) & 31u;
    switch (op) {
    case 0x00: return ((ins & 63u) == 0x08u) ? 0u : rd;           /* JR n'ecrit rien ; JALR ecrit rd */
    case 0x01: return rt >= 16u ? 31u : 0u;
    case 0x03: return 31u;
    case 0x08: case 0x09: case 0x0a: case 0x0b: case 0x0c: case 0x0d: case 0x0e: case 0x0f: return rt;
    case 0x22: case 0x26: return rt;
    default: return 0u;
    }
}

/* ------------------------------------------------------------------------------------------------ */
/* Emission d'une instruction                                                                          */

static void em_shift_const(unsigned r, bool left, unsigned n)
{
    if (n == 0u) return;
    if (n > 5u + 0u && n >= 12u) {
        /* plus court avec un decalage par registre */
        em(OP_MOVI(2, left ? (int)n : -(int)n));
        em(left ? OP_SHLD(r, 2) : OP_SHLD(r, 2));
        return;
    }
    while (n) {
        if (n >= 16u) { em(left ? OP_SHLL16(r) : OP_SHLR16(r)); n -= 16u; }
        else if (n >= 8u) { em(left ? OP_SHLL8(r) : OP_SHLR8(r)); n -= 8u; }
        else if (n >= 2u) { em(left ? OP_SHLL2(r) : OP_SHLR2(r)); n -= 2u; }
        else { em(left ? OP_SHLL(r) : OP_SHLR(r)); n -= 1u; }
    }
}

/* r1 = r1 + r2 ou r1 - r2 avec detection du depassement signe (T=1 si pas de depassement).
 * (ADDV/SUBV du SH4 ne sont pas utilises : QEMU les emule mal, et ce code doit etre verifie sous QEMU.) */
static void em_addsub_checked(bool sub)
{
    if (!sub) {
        em(OP_MOV(3, 1)); em(OP_ADD(1, 2));            /* r3 = a ; r1 = a + b */
        em(OP_XOR(3, 1)); em(OP_XOR(2, 1));            /* r3 = a ^ r ; r2 = b ^ r */
        em(OP_AND(3, 2));
    } else {
        em(OP_MOV(0, 1)); em(OP_MOV(3, 1));            /* r0 = a ; r3 = a */
        em(OP_XOR(3, 2));                              /* r3 = a ^ b */
        em(OP_SUB(1, 2));                              /* r1 = a - b */
        em(OP_XOR(0, 1));                              /* r0 = a ^ r */
        em(OP_AND(3, 0));
    }
    em(OP_CMPPZ(3));                                   /* T = ((..) >= 0) = pas de depassement */
}

#define OP_DMULS(n, m)  (0x300du | R_(n) << 8 | R_(m) << 4)
#define OP_DMULU(n, m)  (0x3005u | R_(n) << 8 | R_(m) << 4)
#define OP_STS_MACH(n)  (0x000au | R_(n) << 8)
#define OP_STS_MACL(n)  (0x001au | R_(n) << 8)
#define OP_STL_AT(n, m) (0x2002u | R_(n) << 8 | R_(m) << 4)    /* mov.l Rm,@Rn */
#define OP_LDL_AT(n, m) (0x6002u | R_(n) << 8 | R_(m) << 4)    /* mov.l @Rm,Rn */

/* HI et LO suivent gpr[] dans PsxCpu : acces par r9 (= &gpr[16]) + r0 */
#define OFF_HI ((int)(offsetof(PsxCpu, hi) - offsetof(PsxCpu, gpr)) - 64)
#define OFF_LO ((int)(offsetof(PsxCpu, lo) - offsetof(PsxCpu, gpr)) - 64)
_Static_assert(OFF_HI >= 0 && OFF_HI <= 124 && OFF_LO >= 0 && OFF_LO <= 124, "HI/LO trop loin de gpr[]");

/* Appel d'une fonction C (arguments deja en r4.. ; resultat en r0). r8-r11 sont preserves par la convention d'appel. */
static void em_call(const void *fn)
{
    em_lit32(3, (uint32_t)(uintptr_t)fn);
    em(0x4f22u);                                          /* sts.l pr,@-r15 */
    em(0x430bu); em(OP_NOP);                              /* jsr @r3 */
    em(0x4f26u);                                          /* lds.l @r15+,pr */
    rc_clear();
}

static void h_div(uint32_t a, uint32_t b)
{
    PsxCpu *c = &J.m->cpu;
    if (b == 0u) { c->lo = (int32_t)a >= 0 ? 0xffffffffu : 1u; c->hi = a; }
    else if (a == 0x80000000u && b == 0xffffffffu) { c->lo = 0x80000000u; c->hi = 0u; }
    else { c->lo = (uint32_t)((int32_t)a / (int32_t)b); c->hi = (uint32_t)((int32_t)a % (int32_t)b); }
}
static void h_divu(uint32_t a, uint32_t b)
{
    PsxCpu *c = &J.m->cpu;
    if (b == 0u) { c->lo = 0xffffffffu; c->hi = a; } else { c->lo = a / b; c->hi = a % b; }
}
static uint32_t h_gte_rd(uint32_t i) { uint32_t v = 0u; (void)psx_gte_read_data(&J.m->gte, (uint8_t)i, &v); return v; }
static uint32_t h_gte_rc(uint32_t i) { uint32_t v = 0u; (void)psx_gte_read_control(&J.m->gte, (uint8_t)i, &v); return v; }
static void h_gte_wd(uint32_t i, uint32_t v) { (void)psx_gte_write_data(&J.m->gte, (uint8_t)i, v); }
static void h_gte_wc(uint32_t i, uint32_t v) { (void)psx_gte_write_control(&J.m->gte, (uint8_t)i, v); }

/* registres de donnees du GTE sans traitement particulier (voir psx_gte_read_data / psx_gte_write_data) */
static bool gte_plain(unsigned i) { return i == 0u || i == 2u || i == 4u || i == 6u || (i >= 12u && i <= 14u) || (i >= 20u && i <= 27u); }
static bool gte_signed_reg(unsigned i) { return i == 1u || i == 3u || i == 5u || (i >= 8u && i <= 11u); }
static bool gte_unsigned_reg(unsigned i) { return i == 7u || (i >= 16u && i <= 19u); }
static void em_gte_read(unsigned i)                       /* -> r1 */
{
    if (i == 15u) i = 14u;
    if (gte_plain(i) || i == 14u || i == 31u || gte_signed_reg(i) || gte_unsigned_reg(i)) {
        em_lit32(2, (uint32_t)(uintptr_t)&J.m->gte.data[i]); em(OP_LDL_AT(1, 2));
        if (gte_signed_reg(i)) em(OP_EXTSW(1, 1)); else if (gte_unsigned_reg(i)) em(OP_EXTUW(1, 1));
        return;
    }
    rc_clear();
    em(OP_MOVI(4, (int)i)); em_call((const void *)h_gte_rd); em(OP_MOV(1, 0));
}
static void em_gte_write(unsigned i)                      /* r1 -> registre */
{
    if (gte_plain(i) || gte_signed_reg(i) || gte_unsigned_reg(i)) {
        if (gte_signed_reg(i)) em(OP_EXTSW(1, 1)); else if (gte_unsigned_reg(i)) em(OP_EXTUW(1, 1));
        em_lit32(2, (uint32_t)(uintptr_t)&J.m->gte.data[i]); em(OP_STL_AT(2, 1)); return;
    }
    rc_clear();
    em(OP_MOV(5, 1)); em(OP_MOVI(4, (int)i)); em_call((const void *)h_gte_wd);
}

/* Acces hors RAM faits sans quitter le bloc (mode allege) : scratchpad, ROM du BIOS et registres qui changent lentement.
 * Retourne 0 si le chemin general doit s'en charger. */
typedef struct { uint32_t pc, val; uint32_t gpr[32]; uint8_t other; bool valid, copied; } IdleState;
static IdleState idle_io;
static bool idle_same(IdleState *s, const PsxCpu *c, uint32_t pc, uint32_t val);
static bool idle_wanted, flush_wanted;

static inline bool slow_register(uint32_t ph)
{
    return (ph >= 0x1f801100u && ph < 0x1f801130u) || ph == 0x1f801814u || (ph >= 0x1f801070u && ph < 0x1f801078u) || ph == 0x1f801044u ||
           ph == 0x1f80104au || (ph >= 0x1f801c00u && ph < 0x1f801e00u) || (ph >= 0x1f801080u && ph < 0x1f801100u);
}

void dreampsx_h_code_hit(uint32_t offset);
uint32_t __attribute__((used)) dreampsx_h_load(uint32_t ea, uint32_t ins, uint32_t pc)
{
    PsxMachine *const m = J.m;
    const uint32_t op = ins >> 26, ph = ea & 0x1fffffffu;
    const uint32_t mask = op == 0x23u ? 3u : (op == 0x21u || op == 0x25u) ? 1u : 0u;
    const uint8_t *p;
    uint32_t v;
    if (!m->lite || (ea & (0x40000000u | mask)) != 0u) return 0u;
    if (ph - PSX_SCRATCH_BASE < PSX_SCRATCH_SIZE && ea < 0xa0000000u) p = (const uint8_t *)m->memory.scratchpad + (ph - PSX_SCRATCH_BASE);
    else if (ph < PSX_RAM_MIRROR_END && ea < 0xc0000000u) p = m->memory.ram + (ph & (PSX_RAM_SIZE - 1u));      /* memoire rapide attendue a tort */
    else if (ph - PSX_BIOS_BASE < PSX_BIOS_SIZE) p = m->memory.bios + (ph - PSX_BIOS_BASE);
    else if (slow_register(ph)) {
        uint8_t v8; uint16_t v16;
        if (mask == 3u) { if (!psx_bus_read32(&m->bus, ea, &v)) return 0u; }
        else if (mask == 1u) { if (!psx_bus_read16(&m->bus, ea, &v16)) return 0u; v = op == 0x21u ? (uint32_t)(int32_t)(int16_t)v16 : v16; }
        else { if (!psx_bus_read8(&m->bus, ea, &v8)) return 0u; v = op == 0x20u ? (uint32_t)(int32_t)(int8_t)v8 : v8; }
        J.ctx.tmp = v;
        J.st.mmio_fast++;
        if (idle_same(&idle_io, &m->cpu, pc, v)) { idle_wanted = true; J.ctx.lim = 0u; }   /* attente : rendre la main a la fin du bloc */
        return 1u;
    } else return 0u;
    if (mask == 3u) v = *(const uint32_t *)(const void *)p;
    else if (mask == 1u) { const uint16_t h = *(const uint16_t *)(const void *)p; v = op == 0x21u ? (uint32_t)(int32_t)(int16_t)h : h; }
    else v = op == 0x20u ? (uint32_t)(int32_t)(int8_t)*p : *p;
    J.ctx.tmp = v;
    return 1u;
}

uint32_t __attribute__((used)) dreampsx_h_store(uint32_t ea, uint32_t ins, uint32_t v)
{
    PsxMachine *const m = J.m;
    const uint32_t op = ins >> 26, ph = ea & 0x1fffffffu;
    const uint32_t mask = (op == 0x2bu || op == 0x3au) ? 3u : op == 0x29u ? 1u : 0u;
    uint8_t *p;
    if (!m->lite || (ea & (0x40000000u | mask)) != 0u) return 0u;
    if (mask != 0u && ((ph >= 0x1f801c00u && ph < 0x1f801e00u) || (ph >= 0x1f801070u && ph < 0x1f801078u))) {     /* SPU, I_STAT, I_MASK */
        const bool ok = mask == 3u ? psx_bus_write32(&m->bus, ea, v) : psx_bus_write16(&m->bus, ea, (uint16_t)v);
        if (!ok) return 0u;
        J.st.mmio_fast++;
        if (ph < 0x1f801078u) { flush_wanted = true; J.ctx.lim = 0u; }          /* une interruption est peut-etre devenue possible */
        return 1u;
    }
    if (ph < PSX_RAM_MIRROR_END && ea < 0xc0000000u) { p = m->memory.ram + (ph & (PSX_RAM_SIZE - 1u)); dreampsx_h_code_hit(ph & (PSX_RAM_SIZE - 1u)); }
    else if (ph - PSX_SCRATCH_BASE < PSX_SCRATCH_SIZE && ea < 0xa0000000u) p = (uint8_t *)m->memory.scratchpad + (ph - PSX_SCRATCH_BASE);
    else return 0u;
    if (mask == 3u) *(uint32_t *)(void *)p = v; else if (mask == 1u) *(uint16_t *)(void *)p = (uint16_t)v; else *p = (uint8_t)v;
    return 1u;
}

/* Ecriture a cote de code traduit ou dessus. Dessus : le chainage s'arrete a la fin de ce bloc et le code sera refait. */
void __attribute__((used)) dreampsx_h_code_hit(uint32_t offset)
{
    if (psx_memory_is_code(&J.m->memory, offset)) { J.ctx.dirty = 1u; J.ctx.lim = 0u; }
}

/* Lectures et ecritures hors de la RAM : la memoire rapide (scratchpad) est traitee ici en quelques instructions, le reste va a l'aide C.
 * r0 = adresse, r2 = instruction, r1 = valeur a ecrire, r11 = ctx ; retour r0 = 1 (valeur lue dans r1). r4-r7 sont preserves. */
#define ASM_STR2(x) #x
#define ASM_STR(x) ASM_STR2(x)
#define ASM_SYM(n) ASM_STR(__USER_LABEL_PREFIX__) #n
#define ACCESS_TEST(slow, align) "\n\t.align 5\n" align "\tmov.l 91f,r3\n\txor r0,r3\n\tshlr8 r3\n\tshlr2 r3\n\ttst r3,r3\n\tbf " slow "\n\tmov.l @(52,r11),r3\n"
#define ALIGN4 "\ttst #3,r0\n\tbf 90f\n"
#define ALIGN2 "\ttst #1,r0\n\tbf 90f\n"
#define ACCESS_LOAD(name, op, ext, align) \
    ACCESS_TEST("90f", ASM_SYM(name) ":\n" align) "\t" op " @(r0,r3),r1\n\t" ext "\n\trts\n\tmov #1,r0\n90:\tbra 99f\n\tnop\n\t.align 2\n91:\t.long 0x1f800000\n"
#define ACCESS_STORE(name, op, align) \
    ACCESS_TEST("90f", ASM_SYM(name) ":\n" align) "\t" op " r1,@(r0,r3)\n\trts\n\tmov #1,r0\n90:\tbra 98f\n\tnop\n\t.align 2\n91:\t.long 0x1f800000\n"
#define SAVE47 "\tmov.l r4,@-r15\n\tmov.l r5,@-r15\n\tmov.l r6,@-r15\n\tmov.l r7,@-r15\n\tsts.l pr,@-r15\n"
#define LOAD47 "\tlds.l @r15+,pr\n\tmov.l @r15+,r7\n\tmov.l @r15+,r6\n\tmov.l @r15+,r5\n\trts\n\tmov.l @r15+,r4\n"
__asm__("\t.text\n"
    ACCESS_LOAD(dreampsx_lw, "mov.l", "nop", ALIGN4) ACCESS_LOAD(dreampsx_lh, "mov.w", "nop", ALIGN2) ACCESS_LOAD(dreampsx_lhu, "mov.w", "extu.w r1,r1", ALIGN2)
    ACCESS_LOAD(dreampsx_lb, "mov.b", "nop", "") ACCESS_LOAD(dreampsx_lbu, "mov.b", "extu.b r1,r1", "")
    "\t.align 2\n99:\n" SAVE47 "\tsts pr,r6\n\tmov r0,r4\n\tmov.l 97f,r1\n\tjsr @r1\n\tmov r2,r5\n\tmov.l @(48,r11),r1\n" LOAD47 "\t.align 2\n97:\t.long " ASM_SYM(dreampsx_h_load) "\n"
    ACCESS_STORE(dreampsx_sw, "mov.l", ALIGN4) ACCESS_STORE(dreampsx_sh, "mov.w", ALIGN2) ACCESS_STORE(dreampsx_sb, "mov.b", "")
    "\t.align 2\n98:\n" SAVE47 "\tmov r1,r6\n\tmov r0,r4\n\tmov.l 97f,r1\n\tjsr @r1\n\tmov r2,r5\n" LOAD47 "\t.align 2\n97:\t.long " ASM_SYM(dreampsx_h_store) "\n"
    "\t.align 2\n" ASM_SYM(dreampsx_code_hit) ":\n" SAVE47 "\tmov.l 97f,r0\n\tjsr @r0\n\tmov r1,r4\n" LOAD47 "\t.align 2\n97:\t.long " ASM_SYM(dreampsx_h_code_hit) "\n");
extern char dreampsx_code_hit[];

/* Fin de bloc par un saut dont la cible n'est connue qu'a l'execution : on la cherche dans la table des cibles recentes ; sinon (ou budget de
 * temps epuise), retour au dispatcher. dreampsx_jr_load : idem avec un chargement en attente (r6 = valeur, r7 = registre). r14 = cumul. */
#define JR_RETURN "\tmov.l r14,@(36,r11)\n\tmov #0,r0\n\tmov.l @r15+,r14\n\tmov.l @r15+,r13\n\tmov.l @r15+,r12\n\tmov.l @r15+,r11\n\tmov.l @r15+,r10\n\tmov.l @r15+,r9\n\trts\n\tmov.l @r15+,r8\n"
#define JR_PROBE(table, key) \
    "\tmov.l @(32,r11),r2\n\tcmp/hs r2,r14\n\tbt 90f\n\tmov.l @r11,r0\n\tmov.w 91f,r2\n\tmov r0,r1\n\tshll r1\n\tand r2,r1\n" key \
    "\tmov.l @(" table ",r11),r3\n\tadd r3,r1\n\tmov.l @r1,r2\n\tcmp/eq r2,r0\n\tbf 90f\n\tmov.l @(4,r1),r0\n\tjmp @r0\n\tnop\n"
__asm__("\t.text\n\t.align 5\n"
    ASM_SYM(dreampsx_jr) ":\n" JR_PROBE("56", "") "90:\n" JR_RETURN "91:\t.word 0x1ff8\n\t.align 5\n"
    ASM_SYM(dreampsx_jr_load) ":\n\tmov.l r6,@(20,r11)\n" JR_PROBE("60", "\tmov #21,r2\n\tmov r7,r3\n\tshld r2,r3\n\txor r3,r0\n")
    "90:\tmov.l r7,@(44,r11)\n" JR_RETURN "91:\t.word 0x1ff8\n\t.align 2\n");
extern char dreampsx_jr[], dreampsx_jr_load[];
_Static_assert(JR_SLOTS == 1024u && sizeof(JrSlot) == 8u && offsetof(JitCtx, slot) == 20u && offsetof(JitCtx, lim) == 32u && offsetof(JitCtx, acc) == 36u &&
               offsetof(JitCtx, ldinfo) == 44u && offsetof(JitCtx, jr) == 56u && offsetof(JitCtx, jr_load) == 60u, "decalages utilises dans l'assembleur");
extern char dreampsx_lw[], dreampsx_lh[], dreampsx_lhu[], dreampsx_lb[], dreampsx_lbu[], dreampsx_sw[], dreampsx_sh[], dreampsx_sb[];

static const void *access_helper(uint32_t op)
{
    _Static_assert(C_TMP == 12 && offsetof(JitCtx, scratch) == 52u, "decalages utilises dans l'assembleur ci-dessus");
    switch (op) {
    case 0x23u: return dreampsx_lw;
    case 0x21u: return dreampsx_lh;
    case 0x25u: return dreampsx_lhu;
    case 0x20u: return dreampsx_lb;
    case 0x24u: return dreampsx_lbu;
    case 0x29u: return dreampsx_sh;
    case 0x28u: return dreampsx_sb;
    default: return dreampsx_sw;
    }
}

/* LWL, LWR, SWL, SWR : RAM et memoire rapide. Retourne 0 si le chemin general doit s'en charger. */
static uint8_t *unaligned_ptr(uint32_t ea)
{
    PsxMachine *const m = J.m;
    const uint32_t ph = ea & 0x1ffffffcu;
    if (ea & 0x40000000u) return NULL;
    if (ph < PSX_RAM_MIRROR_END) return m->memory.ram + (ph & (PSX_RAM_SIZE - 1u));
    if (ph - PSX_SCRATCH_BASE < PSX_SCRATCH_SIZE && ea < 0xa0000000u) return (uint8_t *)m->memory.scratchpad + (ph - PSX_SCRATCH_BASE);
    return NULL;
}

static uint32_t h_unaligned_load(uint32_t ea, uint32_t ins, uint32_t cur)
{
    const uint8_t *const p = unaligned_ptr(ea);
    const uint32_t n = (ea & 3u) * 8u;
    uint32_t w;
    if (!p) return 0u;
    w = *(const uint32_t *)(const void *)p;
    J.ctx.tmp = (ins >> 26) == 0x22u ? (cur & (0x00ffffffu >> n)) | (w << (24u - n)) : (n ? cur & ~(0xffffffffu >> n) : 0u) | (w >> n);
    return 1u;
}

static uint32_t h_unaligned_store(uint32_t ea, uint32_t ins, uint32_t v)
{
    uint8_t *const p = unaligned_ptr(ea);
    const uint32_t n = (ea & 3u) * 8u;
    uint32_t w;
    if (!p) return 0u;
    w = *(const uint32_t *)(const void *)p;
    w = (ins >> 26) == 0x2au ? (w & (n == 24u ? 0u : 0xffffff00u << n)) | (v >> (24u - n)) : (w & ((1u << n) - 1u)) | (v << n);
    *(uint32_t *)(void *)p = w;
    if (p >= J.m->memory.ram && p < J.m->memory.ram + PSX_RAM_SIZE) dreampsx_h_code_hit((uint32_t)(p - J.m->memory.ram));
    return 1u;
}

static uint32_t extra_cycles(uint32_t ins)                /* memes couts que l'interpreteur rapide */
{
    const uint32_t op = ins >> 26, fn = ins & 63u;
    if (op == 0u) return (fn == 0x18u || fn == 0x19u) ? 5u : (fn == 0x1au || fn == 0x1bu) ? 35u : 0u;
    if (op == 0x12u && (ins & 0x02000000u)) return (uint32_t)psx_gte_command_cycles(ins) - 1u;
    return 0u;
}

static void em_alu(uint32_t ins, uint32_t pc, uint32_t ndone, uint32_t cyc, const Pend *pend)
{
    const uint32_t op = ins >> 26, rs = (ins >> 21) & 31u, rt = (ins >> 16) & 31u, rd = (ins >> 11) & 31u;
    const uint32_t sh = (ins >> 6) & 31u, fn = ins & 63u;
    const int32_t simm = (int16_t)ins;
    const uint32_t uimm = ins & 0xffffu;

    if (op == 0u) {
        switch (fn) {
        case 0x00: case 0x02: case 0x03:                                 /* SLL SRL SRA */
            if (rd == 0u) return;
            {
                const unsigned d = dst_from(rd, src(rt));
                if (fn == 0x03u) { if (sh) { em(OP_MOVI(2, -(int)sh)); em(OP_SHAD(d, 2)); } }
                else em_shift_const(d, fn == 0x00u, sh);
                put(rd, d); return;
            }
        case 0x04: case 0x06: case 0x07:                                 /* SLLV SRLV SRAV */
            if (rd == 0u) return;
            ldg(1, rt); ldg(2, rs); em(OP_MOVI(3, 31)); em(OP_AND(2, 3));
            if (fn != 0x04u) em(OP_NEG(2, 2));
            em(fn == 0x07u ? OP_SHAD(1, 2) : OP_SHLD(1, 2));
            stg(rd, 1); return;
        case 0x20: case 0x22: case 0x21: case 0x23:                      /* ADD SUB ADDU SUBU */
            if (fn == 0x20u || fn == 0x22u) {
                ldg(1, rs); ldg(2, rt); em_addsub_checked(fn == 0x22u); em_guard(true, pc, ndone, cyc, pend);
                if (rd) put(rd, dst_from(rd, 1));
                return;
            }
            if (rd == 0u) return;
            if (rt == 0u || (rs == 0u && fn == 0x21u)) { put(rd, dst_from(rd, src(rt == 0u ? rs : rt))); return; }      /* copie */
            {
                unsigned a = src(rs), b = src(rt), d;
                if (fn == 0x21u && rd == rt) { const unsigned t = a; a = b; b = t; }
                d = dst_from(rd, a);
                em(fn == 0x21u ? OP_ADD(d, b) : OP_SUB(d, b));
                put(rd, d); return;
            }
        case 0x24: case 0x25: case 0x26: case 0x27:
            if (rd == 0u) return;
            {
                unsigned a, b = 0u, d;
                const bool copy = fn != 0x24u && (rs == 0u || rt == 0u);
                if (copy) a = src(rs == 0u ? rt : rs);
                else { a = src(rs); b = src(rt); if (rd == rt) { const unsigned t = a; a = b; b = t; } }
                d = dst_from(rd, a);
                if (!copy) em(fn == 0x24u ? OP_AND(d, b) : (fn == 0x25u || fn == 0x27u) ? OP_OR(d, b) : OP_XOR(d, b));
                if (fn == 0x27u) em(OP_NOT(d, d));
                put(rd, d); return;
            }
        case 0x2a: case 0x2b:                                            /* SLT SLTU : rs < rt  <=>  rt > rs */
            if (rd == 0u) return;
            {
                const unsigned a = src(rs), b = src(rt), d = dst_new(rd);
                em(fn == 0x2au ? OP_CMPGT(b, a) : OP_CMPHI(b, a)); em(OP_MOVT(d));
                put(rd, d); return;
            }
        case 0x10: case 0x12:                                            /* MFHI MFLO */
            if (rd == 0u) return;
            em(OP_MOVI(0, fn == 0x10u ? OFF_HI : OFF_LO)); em(OP_LDL_R0(1, 9)); stg(rd, 1); return;
        case 0x11: case 0x13:                                            /* MTHI MTLO */
            ldg(1, rs); em(OP_MOVI(0, fn == 0x11u ? OFF_HI : OFF_LO)); em(OP_STL_R0(9, 1)); return;
        case 0x18: case 0x19:                                            /* MULT MULTU */
            { const unsigned a = src(rs), b = src(rt); em(fn == 0x18u ? OP_DMULS(a, b) : OP_DMULU(a, b)); }
            em(OP_STS_MACL(1)); em(OP_STS_MACH(2));
            em(OP_MOVI(0, OFF_LO)); em(OP_STL_R0(9, 1)); em(OP_MOVI(0, OFF_HI)); em(OP_STL_R0(9, 2)); return;
        case 0x1a: case 0x1b:                                            /* DIV DIVU */
            rc_clear(); ldg(4, rs); ldg(5, rt); em_call(fn == 0x1au ? (const void *)h_div : (const void *)h_divu); return;
        default: return;
        }
    }
    switch (op) {
    case 0x08:                                                           /* ADDI (piege au depassement) */
        ldg(1, rs); em_const(2, (uint32_t)simm); em_addsub_checked(false); em_guard(true, pc, ndone, cyc, pend);
        if (rt) put(rt, dst_from(rt, 1));
        return;
    case 0x09:                                                           /* ADDIU */
        if (rt == 0u) return;
        if (is_known(rs)) { put_const(rt, known_value(rs) + (uint32_t)simm); return; }
        {
            const unsigned d = dst_from(rt, src(rs));
            if (simm >= -128 && simm <= 127) { if (simm) em(OP_ADDI(d, simm)); }
            else { em_lit16(2, simm); em(OP_ADD(d, 2)); }
            put(rt, d); return;
        }
    case 0x0a: case 0x0b:                                                /* SLTI SLTIU : rs < imm <=> imm > rs */
        if (rt == 0u) return;
        {
            const unsigned a = src(rs), d = dst_new(rt);
            em_const(2, (uint32_t)simm);
            em(op == 0x0au ? OP_CMPGT(2, a) : OP_CMPHI(2, a)); em(OP_MOVT(d));
            put(rt, d); return;
        }
    case 0x0c: case 0x0d: case 0x0e:                                     /* ANDI ORI XORI */
        if (rt == 0u) return;
        if (is_known(rs)) { const uint32_t v = known_value(rs); put_const(rt, op == 0x0cu ? v & uimm : op == 0x0du ? v | uimm : v ^ uimm); return; }
        {
            const unsigned a = src(rs);
            unsigned d;
            if (op == 0x0cu && (uimm == 0xffu || uimm == 0xffffu)) {
                d = E.cached[a - 4u] == rt + 1u ? a : dst_new(rt);
                em(uimm == 0xffu ? OP_EXTUB(d, a) : OP_EXTUW(d, a));
                put(rt, d); return;
            }
            d = dst_from(rt, a);
            if (uimm < 128u) em(OP_MOVI(2, (int)uimm));
            else if (uimm < 32768u) em_lit16(2, (int32_t)uimm);
            else em_lit32(2, uimm);
            em(op == 0x0cu ? OP_AND(d, 2) : op == 0x0du ? OP_OR(d, 2) : OP_XOR(d, 2));
            put(rt, d); return;
        }
    case 0x0f:                                                           /* LUI */
        if (rt == 0u) return;
        put_const(rt, uimm << 16); return;
    default: return;
    }
}

/* Adresse effective dans r0 + garde d'alignement/plage (RAM seulement). Retourne apres le "bt ok". */
#define NO_STUB 0xffffu
static unsigned em_address(uint32_t ins, uint32_t pc, unsigned align_bits, uint32_t ndone, uint32_t cyc, const Pend *pend, unsigned kind)
{
    const unsigned st = E.nstub;
    const uint32_t rs = (ins >> 21) & 31u;
    const int32_t simm = (int16_t)ins;
    E.base = 10u; E.no_code = false;
    if (is_known(rs)) {                             /* adresse connue : RAM ou memoire rapide, aucun controle a faire */
        const uint32_t ea = known_value(rs) + (uint32_t)simm, ph = ea & 0x1fffffffu;
        if ((ea & (0x5f800000u | align_bits)) == 0u) { em_const(0, ph & (PSX_RAM_SIZE - 1u)); return NO_STUB; }
        if (J.m->lite && ph - PSX_SCRATCH_BASE < PSX_SCRATCH_SIZE && ea < 0xa0000000u && !(ea & align_bits)) {
            em_lit32(0, (uint32_t)(uintptr_t)J.m->memory.scratchpad + (ph - PSX_SCRATCH_BASE) - (uint32_t)(uintptr_t)J.m->memory.ram);
            E.no_code = true;
            return NO_STUB;
        }
    }
    ldg(0, rs);
    if (simm) {
        if (simm >= -128 && simm <= 127) em(OP_ADDI(0, simm));
        else { em_lit16(2, simm); em(OP_ADD(0, 2)); }
    }
    if (J.m->lite) {
        /* Le bloc est traduit juste avant sa premiere execution : si le registre de base vise maintenant la memoire rapide, il la visera
         * presque toujours. On teste alors ce cas d'abord ; les autres passent par l'aide. */
        const uint32_t now = J.m->cpu.gpr[rs] + (uint32_t)simm;
        if (now - PSX_SCRATCH_BASE < PSX_SCRATCH_SIZE && !((E.written >> rs) & 1u)) {
            em_lit32(2, PSX_SCRATCH_BASE); em(OP_XOR(2, 0));
            em_lit32(3, ~(PSX_SCRATCH_SIZE - 1u) | align_bits); em(OP_TST(3, 2));
            em_guard(true, pc, ndone, cyc, pend);
            em_lit32(3, (uint32_t)(uintptr_t)J.m->memory.scratchpad - PSX_SCRATCH_BASE);
            if (st < 24u) { E.stub[st].kind = (uint8_t)kind; E.stub[st].ins = ins; E.stub[st].host = 1u; }
            E.base = 3u; E.no_code = true;
            return st;
        }
    }
    /* bit 30 : exclut 0x4... 0x6... (non decodes) et kseg2 */
    if (align_bits == 3u) em(OP_TST(12, 0));
    else { em_lit32(2, 0x5f800000u | align_bits); em(OP_TST(2, 0)); }
    em_guard(true, pc, ndone, cyc, pend);                 /* T=1 : dans la RAM (miroirs compris) et aligne */
    em(OP_AND(0, 13));
    if (st < 24u) { E.stub[st].kind = (uint8_t)kind; E.stub[st].ins = ins; E.stub[st].host = 1u; }
    return st;
}
static void em_resume(unsigned st) { if (st < 24u) E.stub[st].resume = E.n; }      /* point de retour apres l'aide C */

/* ------------------------------------------------------------------------------------------------ */
/* Compilation d'un bloc                                                                               */

/* Registres lus par une instruction (masque) ; en cas de doute : tous. */
static uint32_t reads_of(uint32_t ins)
{
    const uint32_t op = ins >> 26, fn = ins & 63u, s = 1u << ((ins >> 21) & 31u), t = 1u << ((ins >> 16) & 31u);
    if (op == 0u) return (fn == 0u || fn == 2u || fn == 3u) ? t : (fn == 0x10u || fn == 0x12u) ? 0u : s | t;
    if (op == 1u || op == 6u || op == 7u || (op >= 8u && op <= 14u)) return s;
    if (op == 2u || op == 3u || op == 15u) return 0u;
    if (op == 4u || op == 5u) return s | t;
    if (op == 0x20u || op == 0x21u || op == 0x23u || op == 0x24u || op == 0x25u || op == 0x32u || op == 0x3au) return s;
    if (op == 0x22u || op == 0x26u || (op >= 0x28u && op <= 0x2bu) || op == 0x2eu) return s | t;
    if (op == 0x12u) return (ins & 0x02000000u) ? 0u : (((ins >> 21) & 31u) >= 4u ? t : 0u);       /* GTE */
    return 0xffffffffu;
}

static const uint8_t *fetch_ptr(const PsxMachine *m, uint32_t addr)
{
    if (addr & 3u) return NULL;
    if (addr & 0x40000000u) return NULL;
    const uint32_t phys = addr & 0x1fffffffu;
    if (phys < PSX_RAM_MIRROR_END) return m->memory.ram + (phys & (PSX_RAM_SIZE - 1u));
    if (phys - PSX_BIOS_BASE < PSX_BIOS_SIZE) return m->memory.bios + (phys - PSX_BIOS_BASE);
    return NULL;
}

static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }

static void sync_code(void *start, size_t bytes)
{
#ifdef DREAMPSX_KOS
    dcache_flush_range((uintptr_t)start, bytes);
    icache_flush_range((uintptr_t)start, bytes);
#else
    (void)start; (void)bytes;
#endif
}

/* Une instruction non-branche (calcul, chargement, ecriture), avec la gestion du chargement en attente. */
static void em_plain(uint32_t ins, uint32_t pc, Kind k, uint32_t n, uint32_t *cyc, Pend *pend, uint8_t *next_slot)
{
    const uint32_t op = ins >> 26, rt = (ins >> 16) & 31u;
    const unsigned dst = dest_of(ins);
    E.locked = 0u;
    if (k == K_LOAD) {
        unsigned h = 1u;
        const bool commit = E.commit && rt && !(pend->valid && pend->reg == rt);    /* l'instruction suivante ne lit pas ce registre */
        const unsigned align = (op == 0x23u) ? 3u : (op == 0x21u || op == 0x25u) ? 1u : 0u;
        const unsigned st_ = em_address(ins, pc, align, n, *cyc, pend, 1u);
        if (commit) { E.locked = 0u; h = dst_new(rt); }
        switch (op) {
        case 0x23: em(OP_LDL_R0(h, E.base)); break;
        case 0x21: em(OP_LDW_R0(h, E.base)); break;
        case 0x25: em(OP_LDW_R0(h, E.base)); em(OP_EXTUW(h, h)); break;
        case 0x20: em(OP_LDB_R0(h, E.base)); break;
        default:   em(OP_LDB_R0(h, E.base)); em(OP_EXTUB(h, h)); break;
        }
        if (st_ < 24u) E.stub[st_].host = (uint8_t)h;
        em_resume(st_);
        if (commit) {
            put(rt, h);
            if (pend->valid) { em(OP_LDL(1, 11, C_SLOT + pend->slot)); stg(pend->reg, 1); pend->valid = false; }
            *cyc += 1u + PSX_LOAD_CYCLES;
            return;
        }
        Pend np_ = { false, 0u, 0u };
        if (rt) { np_.valid = true; np_.reg = (uint8_t)rt; np_.slot = *next_slot; *next_slot ^= 1u; em(OP_STL(11, 1, C_SLOT + np_.slot)); }
        if (pend->valid && pend->reg != 0u) { em(OP_LDL(1, 11, C_SLOT + pend->slot)); stg(pend->reg, 1); }
        *pend = np_;
        *cyc += 1u + PSX_LOAD_CYCLES;
        return;
    }
    if (k == K_UNALIGNED) {
        const int32_t simm = (int16_t)ins;
        const bool load = op < 0x28u;
        rc_clear();
        ldg(4, (ins >> 21) & 31u);
        if (simm >= -128 && simm <= 127) { if (simm) em(OP_ADDI(4, simm)); } else { em_lit16(2, simm); em(OP_ADD(4, 2)); }
        em_lit32(5, ins);
        ldg(6, rt);
        em_call(load ? (const void *)h_unaligned_load : (const void *)h_unaligned_store);
        em(OP_TST(0, 0));
        em_guard(false, pc, n, *cyc, pend);
        if (load) { em(OP_LDL(1, 11, C_TMP)); stg(rt, 1); *cyc += PSX_LOAD_CYCLES; }
    } else if (k == K_GTE) {
        const uint32_t sub = (ins >> 21) & 31u, rd = (ins >> 11) & 31u;
        if (op == 0x12u && !(sub & 0x10u) && (sub == 0u || sub == 2u)) {            /* MFC2 CFC2 : chargement avec delai */
            const bool commit = E.commit && rt && !(pend->valid && pend->reg == rt);
            if (sub == 0u) em_gte_read(rd); else { rc_clear(); em(OP_MOVI(4, (int)rd)); em_call((const void *)h_gte_rc); em(OP_MOV(1, 0)); }
            if (commit) {
                put(rt, dst_from(rt, 1));
                if (pend->valid) { em(OP_LDL(1, 11, C_SLOT + pend->slot)); stg(pend->reg, 1); pend->valid = false; }
                *cyc += 1u;
                return;
            }
            Pend np_ = { false, 0u, 0u };
            if (rt) { np_.valid = true; np_.reg = (uint8_t)rt; np_.slot = *next_slot; *next_slot ^= 1u; em(OP_STL(11, 1, C_SLOT + np_.slot)); }
            if (pend->valid && pend->reg != 0u) { em(OP_LDL(1, 11, C_SLOT + pend->slot)); stg(pend->reg, 1); }
            *pend = np_;
            *cyc += 1u;
            return;
        }
        if (op == 0x12u && (sub & 0x10u)) {                                                        /* commande : appel direct de sa fonction */
            const PsxGteOperation fn_ = psx_gte_operation(ins);
            rc_clear();
            em_lit32(4, (uint32_t)(uintptr_t)&J.m->gte); em_lit32(5, ins); em_call((const void *)(uintptr_t)fn_);
        }
        else if (op == 0x12u && sub == 4u) { ldg(1, rt); em_gte_write(rd); }                                                /* MTC2 */
        else if (op == 0x12u) { rc_clear(); ldg(5, rt); em(OP_MOVI(4, (int)rd)); em_call((const void *)h_gte_wc); }                       /* CTC2 */
        else if (op == 0x32u) { const unsigned st_ = em_address((ins & 0x03ffffffu) | 0x8c000000u, pc, 3u, n, *cyc, pend, 1u); em(OP_LDL_R0(1, E.base)); em_resume(st_); em_gte_write(rt); *cyc += 1u; } /* LWC2 */
    }
    if (k == K_UNALIGNED || (k == K_GTE && op != 0x3au)) {
        /* deja emis ci-dessus */
    } else if (k == K_STORE || k == K_GTE) {
        const unsigned align = (op == 0x2bu || op == 0x3au) ? 3u : (op == 0x29u) ? 1u : 0u;
        unsigned v = 1u;
        if (op == 0x3au) em_gte_read(rt); else v = src(rt);                                                /* valeur (r1) preservee pendant le calcul d'adresse */
        const unsigned st_ = em_address(ins, pc, align, n, *cyc, pend, 2u);
        em((op == 0x2bu || op == 0x3au) ? OP_STL_R0(E.base, v) : op == 0x29u ? OP_STW_R0(E.base, v) : OP_STB_R0(E.base, v));
        if (st_ < 24u) E.stub[st_].host = (uint8_t)v;
        /* cette case de 16 octets contient-il du code traduit ? */
        if (!E.no_code && !(J.m->lite && ((ins >> 21) & 31u) == 29u)) {              /* la pile ne contient jamais de code */
        em(OP_MOV(1, 0));
        _Static_assert(PSX_CODE_MAP_SHIFT == 4u, "decalage emis ci-dessous");
        em(OP_SHLR2(0)); em(OP_SHLR2(0));
        em_lit32(3, (uint32_t)(uintptr_t)J.map);
        em(OP_LDB_R0(3, 3));
        em(OP_TST(3, 3));
        const size_t none_ = E.n;
        em(OP_BT(0));
        em_lit32(3, (uint32_t)(uintptr_t)dreampsx_code_hit);          /* ce mot precis ? (r1 = adresse ; garde r4-r7) */
        em(0x4f22u); em(0x430bu); em(OP_NOP); em(0x4f26u);
        if (none_ < E.cap) E.buf[none_] = (uint16_t)OP_BT(E.n - none_ - 2u);
        }
        em_resume(st_);
    } else {
        em_alu(ins, pc, n, *cyc, pend);
    }
    if (pend->valid) {
        if (pend->reg != dst) { em(OP_LDL(1, 11, C_SLOT + pend->slot)); stg(pend->reg, 1); }
        pend->valid = false;
    }
    *cyc += 1u + extra_cycles(ins);
}

/* Emet un bloc a partir de pc. Retourne false si rien de traduisible. */
/* ctx->next_pc = cible de la branche finale (E.npc_mode). */
static void em_next_pc(void)
{
    if (E.npc_mode == 1u) em_const(0, E.tg[0]);
    else {
        size_t skip;
        em(OP_TST(E.cond, E.cond));                                     /* T=1 : le test etait faux */
        em_lit32(0, E.tg[1]);
        skip = E.n; em(E.taken_if_set ? OP_BT(0) : OP_BF(0));
        (void)skip;                                                     /* saute exactement une instruction */
        em_lit32(0, E.tg[0]);
    }
    em(OP_STL(11, 0, C_NPC));
}

static bool compile_len(PsxMachine *m, uint32_t pc0, Entry *ent, unsigned entry_ld, uint32_t max_insns)
{
    memset(&E, 0, sizeof E);
    E.buf = J.code + J.used_hw;
    E.cap = J.cap_hw - J.used_hw;
    if (E.cap < 1400u) return false;                                  /* demande de vidage par l'appelant */

    uint32_t pc = pc0, n = 0u, cyc = 0u;
    /* entree avec un chargement en attente (registre entry_ld, valeur dans ctx->slot[0]) : il devient visible apres la 1re instruction */
    Pend pend = { entry_ld != 0u, (uint8_t)entry_ld, 0u };
    uint8_t next_slot = entry_ld ? 1u : 0u;
    bool ended_by_branch = false, by_register = false;
    uint32_t tg[2] = { 0u, 0u }; unsigned ntg = 0u;

    /* prologue */
    em(OP_PUSH(8)); em(OP_PUSH(9)); em(OP_PUSH(10)); em(OP_PUSH(11));
    em(OP_PUSH(12)); em(OP_PUSH(13)); em(OP_PUSH(14));
    em(OP_MOV(8, 4)); em(OP_MOV(9, 4)); em(OP_ADDI(9, 64)); em(OP_MOV(10, 5)); em(OP_MOV(11, 6));
    em_lit32(12, 0x5f800003u); em_lit32(13, PSX_RAM_SIZE - 1u); em(OP_MOVI(14, 0));      /* gardes par tous les blocs enchaines */
    const size_t body_start = E.n;

    /* ne pas s'arreter juste apres un chargement : sortir avec un chargement en attente oblige a repasser par le dispatcher */
    while (n < max_insns || (pend.valid && n < max_insns + 3u)) {
        const uint8_t *ip = fetch_ptr(m, pc);
        if (!ip) break;
        const uint32_t ins = rd32(ip);
        const Kind k = kind_of(ins);
        if (k == K_UNSUP) break;
        if (k == K_UNALIGNED && (ins >> 26) < 0x28u) {
            /* le resultat est ecrit tout de suite, sans delai : valable si l'instruction suivante ne lit pas le registre (sauf la seconde
             * moitie du couple LWL/LWR, qui lit justement la valeur en cours) */
            const uint32_t t = (ins >> 16) & 31u;
            const uint8_t *np = fetch_ptr(m, pc + 4u);
            const uint32_t nx = np ? rd32(np) : 0u, nop = nx >> 26;
            const bool pair = (nop == 0x22u || nop == 0x26u) && ((nx >> 16) & 31u) == t && ((nx >> 21) & 31u) != t;
            if (!np || (pend.valid && pend.reg == t) || (!pair && t && ((reads_of(nx) >> t) & 1u))) break;
        }
        const uint32_t rs = (ins >> 21) & 31u, rt = (ins >> 16) & 31u, rd = (ins >> 11) & 31u;
        const uint32_t op = ins >> 26;
        const unsigned dst = dest_of(ins);

        if (k == K_BRANCH) {
            /* la branche + son delai doivent tenir dans le bloc ; le delai doit etre un calcul sans piege */
            if (n + 2u > max_insns + 4u) break;
            const uint8_t *dp = fetch_ptr(m, pc + 4u);
            if (!dp) break;
            const uint32_t dins = rd32(dp);
            const Kind dk = kind_of(dins);
            if (dk == K_UNSUP || dk == K_BRANCH || (dk == K_UNALIGNED && (dins >> 26) < 0x28u)) break;
            const uint32_t tk = pc + 4u + ((uint32_t)(int32_t)(int16_t)ins << 2);
            const uint32_t nt = pc + 8u;
            const uint32_t cyc_here = cyc, n_here = n;

            if (op == 0x02u || op == 0x03u) {                         /* J JAL */
                tg[0] = ((pc + 4u) & 0xf0000000u) | ((ins & 0x03ffffffu) << 2); ntg = 1u;
                E.npc_mode = 1u;
                if (op == 0x03u) { E.locked = 0u; put_const(31, pc + 8u); }
            } else if (op == 0x00u) {                                  /* JR JALR */
                ldg(0, rs);
                em(OP_TSTI0(3));
                em_guard(true, pc, n_here, cyc_here, &pend);
                em(OP_STL(11, 0, C_NPC));
                by_register = true;
                if ((ins & 63u) == 0x09u && rd) { em_const(2, pc + 8u); stg(rd, 2); }
            } else {                                                   /* branches conditionnelles */
                bool taken_if_t;
                E.locked = 0u;
                tg[0] = tk; tg[1] = nt; ntg = 2u;
                if (op == 0x04u || op == 0x05u) {
                    if (rt == 0u) { const unsigned a = src(rs); em(OP_TST(a, a)); }
                    else { const unsigned a = src(rs), b = src(rt); em(OP_CMPEQ(b, a)); }
                    taken_if_t = (op == 0x04u);
                } else if (op == 0x01u) {
                    em(OP_CMPPZ(src(rs)));                        /* T = rs >= 0 */
                    taken_if_t = ((rt & 1u) != 0u);                     /* BGEZ(AL) : pris si T ; BLTZ(AL) : pris si !T */
                } else {
                    em(OP_CMPPL(src(rs)));                        /* T = rs > 0 */
                    taken_if_t = (op == 0x07u);                         /* BGTZ : pris si T ; BLEZ : pris si !T */
                }
                {                                                        /* le resultat du test attend la fin du bloc dans un registre */
                    const unsigned c = rc_alloc();
                    em(OP_MOVT(c));
                    E.held |= (uint8_t)(1u << (c - 4u));
                    E.cond = (uint8_t)c; E.taken_if_set = taken_if_t; E.npc_mode = 2u;
                }
                if (op == 0x01u && rt >= 16u) { E.locked = 0u; put_const(31, pc + 8u); }
            }
            E.tg[0] = tg[0]; E.tg[1] = tg[1];
            cyc += 1u; n += 1u;
            /* chargement en attente : devient visible avant le delai (fin de l'instruction de branche) */
            if (pend.valid) {
                if (pend.reg != dst) { em(OP_LDL(1, 11, C_SLOT + pend.slot)); stg(pend.reg, 1); }
                pend.valid = false;
            }
            /* delai : l'abandon dans le delai laisse le coeur precis en "delai de branchement" (voir psx_jit_run_ex) */
            E.in_delay = true;
            /* un appel de fonction C dans le delai perdrait le resultat du test : calculer la cible tout de suite */
            if (E.npc_mode != 0u && (dk == K_GTE || dk == K_UNALIGNED || (dk == K_ALU && (dins >> 26) == 0u && ((dins & 63u) == 0x1au || (dins & 63u) == 0x1bu)))) {
                em_next_pc(); E.npc_mode = 0u; E.held = 0u;
            }
            /* chargement dans le delai : si aucune cible ne lit ce registre dans sa premiere instruction, l'ecrire tout de suite donne le meme
             * resultat, et l'enchainement direct reste possible */
            if (ntg && m->lite && (dk == K_LOAD || (dk == K_GTE && (dins >> 26) == 0x12u))) {
                E.commit = true;
                for (unsigned k = 0; k < ntg; k++) {
                    const uint8_t *tp = fetch_ptr(m, tg[k]);
                    if (!tp || ((reads_of(rd32(tp)) >> ((dins >> 16) & 31u)) & 1u)) E.commit = false;
                }
                if (E.commit) for (unsigned k = 0; k < ntg; k++) {        /* ces mots comptent aussi comme du code de ce bloc */
                    const uint32_t phys = tg[k] & 0x1fffffffu;
                    if (phys < PSX_RAM_MIRROR_END) J.map[(phys & (PSX_RAM_SIZE - 1u)) >> PSX_CODE_MAP_SHIFT] |= (uint8_t)(1u << ((phys >> 2u) & 3u));
                }
            }
            em_plain(dins, pc + 4u, dk, n, &cyc, &pend, &next_slot);
            E.in_delay = false; E.commit = false;
            n += 1u;
            pc += 8u;
            ended_by_branch = true;
            break;
        }

        if (m->lite && (k == K_LOAD || (k == K_GTE && op == 0x12u && !(ins & 0x02000000u) && rs < 4u))) {
            const uint8_t *np = fetch_ptr(m, pc + 4u);
            E.commit = np && !((reads_of(rd32(np)) >> rt) & 1u);
        }
        em_plain(ins, pc, k, n, &cyc, &pend, &next_slot);
        E.commit = false;
        n += 1u; pc += 4u;
    }
    (void)body_start;

    if (n == 0u || E.fail) return false;
    if (n > 60u) return false;

    /* sortie normale */
    if (!ended_by_branch) { E.tg[0] = tg[0] = pc; ntg = 1u; E.npc_mode = 1u; }
    /* cumul (cycles<<12 | instructions) ; le dispatcher le relit au retour */
    em_lit32(2, (cyc << 12) | n); em(OP_ADD(14, 2));
    uint32_t lnk[2] = { 0u, 0u }; size_t lnk_stub_n = 0u;
    if (pend.valid && E.npc_mode != 0u) { em_next_pc(); E.npc_mode = 0u; }
    if (m->lite && pend.valid) {                                /* cible avec chargement en attente */
        em(OP_LDL(6, 11, C_SLOT + pend.slot)); em(OP_MOVI(7, (int)pend.reg));
        em_lit32(0, (uint32_t)(uintptr_t)dreampsx_jr_load); em(OP_JMP(0)); em(OP_NOP);
        ntg = 0u;
        pend.valid = false;
        ent->ldreg = 0u;
    } else if (m->lite && by_register) {
        em_lit32(0, (uint32_t)(uintptr_t)dreampsx_jr); em(OP_JMP(0)); em(OP_NOP);
    }
    if (pend.valid) {
        em(OP_MOVI(0, (int)((unsigned)pend.reg | ((unsigned)pend.slot << 5))));
        em(OP_STL(11, 0, C_LDI));
        ntg = 0u;
    }
    if (ntg && J.nlinks + ntg <= LINK_MAX) {
        size_t over;
        em(OP_LDL(2, 11, C_LIM)); em(OP_CMPHS(14, 2));
        over = E.n; em(OP_BT(0));                                      /* budget epuise : retour au dispatcher */
        if (ntg == 2u) {
            if (E.npc_mode == 2u) { em(OP_TST(E.cond, E.cond)); em(E.taken_if_set ? OP_BT(2) : OP_BF(2)); }      /* T=1 : test faux */
            else { em(OP_LDL(1, 11, C_NPC)); em_const(2, tg[0]); em(OP_CMPEQ(2, 1)); em(OP_BF(2)); }
        }
        for (unsigned k = 0; k < ntg; k++) {
            lnk[k] = J.nlinks++;
            J.links[lnk[k]].target = tg[k]; J.links[lnk[k]].lit = NULL; J.links[lnk[k]].done = 0u;
            em_lit32_uniq(0, k); em(OP_JMP(0)); em(OP_NOP);
        }
        lnk_stub_n = ntg;
        if (E.n < E.cap) E.buf[over] = (uint16_t)OP_BT(E.n - over - 2u);
    }
    if (E.npc_mode != 0u) em_next_pc();
    em(OP_MOVI(0, 0));
    const size_t epi = E.n;
    em(OP_STL(11, 14, C_ACC));
    em(OP_POP(14)); em(OP_POP(13)); em(OP_POP(12));
    em(OP_POP(11)); em(OP_POP(10)); em(OP_POP(9)); em(OP_POP(8));
    em(OP_RTS); em(OP_NOP);
    size_t lstub_at[2] = { 0u, 0u };
    for (unsigned k = 0; k < lnk_stub_n; k++) {
        lstub_at[k] = E.n;
        if (E.npc_mode != 0u) { em_lit32(0, tg[k]); em(OP_STL(11, 0, C_NPC)); }
        em_lit32(0, (uint32_t)(uintptr_t)&J.links[lnk[k]]); em(OP_STL(11, 0, C_LINK));
        em(OP_BRA((unsigned)(epi - E.n - 2u) & 0xfffu));
        em(OP_MOVI(0, 0));
    }

    /* stubs d'abandon */
    for (unsigned i = 0; i < E.nstub; i++) {
        const size_t here = E.n;
        E.buf[E.stub[i].bra_at] = (uint16_t)OP_BRA((unsigned)(here - E.stub[i].bra_at - 2u) & 0xfffu);
        if (E.stub[i].kind && J.m->lite) {
            const bool load = E.stub[i].kind == 1u;
            if (!load && E.stub[i].host != 1u) em(OP_MOV(1, E.stub[i].host));
            em_lit32(2, E.stub[i].ins); em_lit32(3, (uint32_t)(uintptr_t)access_helper(E.stub[i].ins >> 26));
            em(0x4f22u); em(0x430bu); em(OP_NOP); em(0x4f26u);          /* appel ; r4-r7 preserves */
            em(OP_TST(0, 0)); em(OP_BT(1));
            em(OP_BRA((unsigned)(E.stub[i].resume - E.n - 2u) & 0xfffu)); em(load && E.stub[i].host != 1u ? OP_MOV(E.stub[i].host, 1) : OP_NOP);
        }
        if ((E.stub[i].info & 0x20000000u) && E.npc_mode != 0u) em_next_pc();
        em_lit32(0, E.stub[i].pc); em(OP_STL(11, 0, C_BPC));
        em_lit32(0, E.stub[i].info); em(OP_STL(11, 0, C_BINFO));
        em(OP_BRA((unsigned)(epi - E.n - 2u) & 0xfffu));
        em(OP_MOVI(0, 1));
    }

    /* literaux : alignes sur 4 octets, apres tout le code (jamais atteints par l'execution) */
    if (((uintptr_t)(E.buf + E.n)) & 2u) em(OP_NOP);
    size_t pool32_at[160]; unsigned np32 = 0;
    for (unsigned i = 0; i < E.nlit; i++) {
        if (!E.lit[i].is32) continue;
        size_t at = 0; bool found = false;
        if (E.lit[i].uniq) {
            if (E.n + 2u > E.cap) return false;
            at = E.n; memset(E.buf + E.n, 0, 4); E.n += 2u; E.uniq_at[E.lit[i].uniq - 1u] = at;
            const uintptr_t instr_ = (uintptr_t)(E.buf + E.lit[i].at);
            const intptr_t d_ = ((intptr_t)(uintptr_t)(E.buf + at) - (intptr_t)((instr_ & ~(uintptr_t)3u) + 4u)) / 4;
            if (d_ < 0 || d_ > 255) { E.too_far = true; return false; }
            E.buf[E.lit[i].at] |= (uint16_t)d_;
            continue;
        }
        for (unsigned j = 0; j < np32 && !found; j++) {
            uint32_t v; memcpy(&v, E.buf + pool32_at[j], 4);
            if (v == E.lit[i].val) { at = pool32_at[j]; found = true; }
        }
        if (!found) {
            if (E.n + 2u > E.cap) return false;
            at = E.n; memcpy(E.buf + E.n, &E.lit[i].val, 4); E.n += 2u; pool32_at[np32++] = at;
        }
        const uintptr_t instr = (uintptr_t)(E.buf + E.lit[i].at);
        const intptr_t d = ((intptr_t)(uintptr_t)(E.buf + at) - (intptr_t)((instr & ~(uintptr_t)3u) + 4u)) / 4;
        if (d < 0 || d > 255) { E.too_far = true; return false; }
        E.buf[E.lit[i].at] |= (uint16_t)d;
    }
    for (unsigned i = 0; i < E.nlit; i++) {
        if (E.lit[i].is32) continue;
        if (E.n + 1u > E.cap) return false;
        const size_t at = E.n; E.buf[E.n++] = (uint16_t)E.lit[i].val;
        const intptr_t d = ((intptr_t)(uintptr_t)(E.buf + at) - (intptr_t)((uintptr_t)(E.buf + E.lit[i].at) + 4u)) / 2;
        if (d < 0 || d > 255) { E.too_far = true; return false; }
        E.buf[E.lit[i].at] |= (uint16_t)d;
    }
    if (E.fail) return false;

#ifdef JIT_DEBUG_DUMP
    { extern int printf(const char *, ...); printf("BLOC pc=%08x n=%u cyc=%u:", pc0, n, cyc); for (size_t i = 0; i < E.n; i++) printf(" %04x", E.buf[i]); printf("\n"); }
#endif
    for (unsigned k = 0; k < lnk_stub_n; k++) {
        uint32_t *lp = (uint32_t *)(void *)(E.buf + E.uniq_at[k]);
        *lp = (uint32_t)(uintptr_t)(E.buf + lstub_at[k]);
        J.links[lnk[k]].lit = lp;
    }
    sync_code(E.buf, E.n * 2u);
    ent->body = (uint32_t)(uintptr_t)(E.buf + body_start);
    ent->fn = (JitFn)(void *)E.buf;
    ent->cycles = (uint16_t)cyc;
    ent->ninsn = (uint8_t)n;
    ent->entld = (uint8_t)entry_ld;
    ent->ldreg = pend.valid ? pend.reg : 0u;           /* chargement encore en attente a la sortie du bloc */
    ent->ldslot = pend.slot;
    J.used_hw += (E.n + 1u) & ~(size_t)1u;                              /* garde 4 octets d'alignement */

    /* marquer les cases de RAM contenant ce code */
    for (uint32_t a = pc0; a < pc; a += 4u) {
        const uint32_t phys = a & 0x1fffffffu;
        if (phys < PSX_RAM_MIRROR_END) J.map[(phys & (PSX_RAM_SIZE - 1u)) >> PSX_CODE_MAP_SHIFT] |= (uint8_t)(1u << ((phys >> 2u) & 3u));
    }
    return true;
}

/* Boucle VSync() du kit Sony (libetc), reconnue par sa forme et non par son adresse : elle est dans la plupart des jeux.
 *   do { if (--essais == -1) erreur(); } while (compteur_vblank < a0);     essais = mot de la pile */
static uint32_t probe_wait, probe_backoff, idle_run, idle_left, probe_known[64];
static uint32_t hle_vs_pc[4];
static unsigned hle_vs_n;

static bool hle_vs_match(const PsxMachine *m, uint32_t pc, uint32_t *var, uint32_t *off)
{
    uint32_t w[24];
    const uint8_t *p = fetch_ptr(m, pc);
    if (!p || !fetch_ptr(m, pc + sizeof w - 4u)) return false;
    memcpy(w, p, 4u);
    if ((w[0] >> 16) != 0x8fa2u) return false;
    memcpy(w, p, sizeof w);
    if (w[1] || w[2] != 0x2442ffffu || w[3] != (0xafa20000u | (w[0] & 0xffffu)) || w[4] != w[0] || w[5] || w[6] != 0x1443000bu || w[7]) return false;
    if ((w[18] >> 16) != 0x3c02u || (w[19] >> 16) != 0x8c42u || w[20] || w[21] != 0x0044102au || w[22] != 0x1440ffe9u || w[23]) return false;
    *off = (uint32_t)(int32_t)(int16_t)w[0];
    *var = (w[18] << 16) + (uint32_t)(int32_t)(int16_t)w[19];
    return true;
}

static inline bool hle_pc(uint32_t pc)
{
    for (unsigned i = 0; i < hle_vs_n; i++) if (hle_vs_pc[i] == pc) return true;
    return pc == 0x80054160u || pc == 0x80059d54u || pc == 0x80059dc8u;
}

/* Traduit le plus long bloc possible ; un echec (constantes trop eloignees, trop de sorties) fait retenter plus court. */
static bool compile(PsxMachine *m, uint32_t pc0, Entry *ent, unsigned entry_ld)
{
    const unsigned links0 = J.nlinks;
    uint32_t var, off;
    if (m->lite && hle_vs_n < 4u && !hle_pc(pc0) && hle_vs_match(m, pc0, &var, &off)) hle_vs_pc[hle_vs_n++] = pc0;
    for (uint32_t len = JIT_MAX_INSNS; len >= 2u; len = len > 8u ? len - 4u : len / 2u) {
        if (compile_len(m, pc0, ent, entry_ld, len)) return true;
        J.nlinks = links0;
        if (!E.fail && !E.too_far) return false;          /* rien de traduisible ici : inutile d'insister */
    }
    return false;
}

static void flush_cache(void)
{
    hle_vs_n = 0u;
    memset(J.tbl, 0, sizeof J.tbl);
    memset(J.map, 0, sizeof J.map);
    memset(J.jr, 0, sizeof J.jr);
    memset(J.jr_load, 0, sizeof J.jr_load);
    J.used_hw = 0u;
    J.nlinks = 0u;
    J.ctx.acc = 0u; J.ctx.link = 0u; J.ctx.ldinfo = 0u;
    J.m->memory.code_dirty = 0u;
    J.st.flushes++;
}

/* ------------------------------------------------------------------------------------------------ */
/* Dispatcher                                                                                          */

#ifdef JIT_DEBUG_HIST
uint32_t J_hist[132];
#endif
bool psx_jit_available(void) { return true; }

bool psx_jit_init(PsxMachine *m, void *code_buffer, size_t code_size)
{
    if (!m || !code_buffer || code_size < 65536u || ((uintptr_t)code_buffer & 3u)) return false;
    memset(&J, 0, sizeof J);
    /* un autre jeu a pu tourner avant : oublier ce qui avait ete reconnu dans son code */
    memset(&idle_io, 0, sizeof idle_io);
    memset(probe_known, 0, sizeof probe_known);
    memset(hle_vs_pc, 0, sizeof hle_vs_pc);
    probe_wait = probe_backoff = idle_run = idle_left = 0u;
    hle_vs_n = 0u;
    idle_wanted = flush_wanted = false;
    m->fast_timing = true;
    J.m = m;
    J.code = (uint16_t *)code_buffer;
    J.cap_hw = code_size / 2u;
    J.ctx.codemap = (uint32_t)(uintptr_t)J.map;
    J.ctx.jr = (uint32_t)(uintptr_t)J.jr;
    J.ctx.jr_load = (uint32_t)(uintptr_t)J.jr_load;
    J.ctx.scratch = (uint32_t)(uintptr_t)m->memory.scratchpad - PSX_SCRATCH_BASE;
    m->memory.code_map = J.map;
    m->memory.code_dirty = 0u;
    J.ready = true;
    return true;
}

void psx_jit_get_stats(PsxJitStats *o) { if (o) *o = J.st; }

static bool jit_is_clean(const PsxMachine *m)
{
    return !m->cpu.memory_transaction.active && !m->cpu.hilo_pending &&
           m->bus.write_queue_count == 0u && !m->dma.chopping_in_progress;
}

#define SR_USER    0x00000002u
#define SR_ISOLATE 0x00010000u

/* ------------------------------------------------------------------------------------------------ */
/* Boucles d'attente connues du BIOS (facon Bleemcast) : on emule la boucle en forme close, et on fait passer le temps          */
/* au lieu d'executer des millions d'instructions. Chaque boucle est reconnue par ses mots d'instruction exacts.              */

#define HLE_CHUNK 8192u
#define HLE_VSYNC_CYCLES (13u + 3u * PSX_LOAD_CYCLES)    /* un tour de VSync() : 3 lectures */

enum { HLE_NONE = 0, HLE_DELAY = 1, HLE_POLL = 2, HLE_VSYNC = 3 };

static const uint32_t hle_sig_delay[13] = { 0x0, 0xfc080, 0x30fc023, 0xafb80000, 0x8fb90004, 0x0, 0x27280001, 0xafa80004, 0x8fa90004, 0x0, 0x292100f0, 0x1420fff4, 0x8faf0000 };
static const uint32_t hle_sig_poll[6] = { 0x8cac0000, 0x0, 0x6c6826, 0x1a27024, 0x11c0fffb, 0x0 };
static const uint32_t hle_sig_vs1[6] = { 0x8fa2001c, 0x8fb8001c, 0x0, 0x2719ffff, 0x14400008, 0xafb9001c };
static const uint32_t hle_sig_vs2[6] = { 0x3c088008, 0x8d089d9c, 0x0, 0x0105082a, 0x1420ffee, 0x0 };

static bool hle_sig(const PsxMachine *m, uint32_t pc, const uint32_t *w, unsigned n)
{
    const uint8_t *p = fetch_ptr(m, pc);
    if (!p) return false;
    for (unsigned i = 0; i < n; i++) { uint32_t v; memcpy(&v, p + 4u * i, 4); if (v != w[i]) return false; }
    return true;
}

static uint32_t *hle_ram(PsxMachine *m, uint32_t addr)
{
    const uint32_t ph = addr & 0x1fffffffu;
    if ((addr & 3u) || ph >= PSX_RAM_MIRROR_END || (addr & 0x40000000u)) return NULL;
    return (uint32_t *)(void *)(m->memory.ram + (ph & (PSX_RAM_SIZE - 1u)));
}

/* Retourne true si l'etat du CPU a ete avance ; *cyc / *ins : temps et instructions consommes. */
static bool hle_run(PsxMachine *m, uint32_t pc, uint32_t budget, uint32_t *cyc, uint32_t *ins)
{
    PsxCpu *c = &m->cpu;
    uint32_t *g = c->gpr;
    if (pc == 0x80054160u) {
        if (!hle_sig(m, pc, hle_sig_delay, 13)) return false;
        if (c->load_delay_pending) {                     /* le 1er mot est un nop : le chargement en attente (delai de la branche) s'applique ici */
            if (c->load_delay_register) g[c->load_delay_register] = c->load_delay_value;
            c->load_delay_pending = false;
        }
        uint32_t *sp0 = hle_ram(m, g[29]), *sp4 = hle_ram(m, g[29] + 4u);
        if (!sp0 || !sp4) return false;
        const int32_t i = (int32_t)*sp4;
        int64_t k = (i + 1 >= 240) ? 1 : (int64_t)240 - i;
        if (k > 4096 || (int64_t)i + 1 < -1000000) return false;
        uint32_t t8 = g[15];
        for (int64_t j = 0; j < k; j++) t8 = t8 * 3u;
        const uint32_t iv = (uint32_t)((int64_t)i + k);
        *sp0 = t8; *sp4 = iv;
        g[24] = t8; g[15] = t8; g[25] = iv - 1u; g[8] = iv; g[9] = iv; g[1] = 0u;
        c->pc = 0x80054194u; c->next_pc = 0x80054198u;
        *cyc = (uint32_t)k * (15u + 3u * PSX_LOAD_CYCLES); *ins = (uint32_t)k * 13u;
        return true;
    }
    uint32_t var_, off_;
    if (hle_vs_match(m, pc, &var_, &off_)) {
        uint32_t *cp = hle_ram(m, g[29] + off_), *vp = hle_ram(m, var_);
        if (!cp || !vp || g[3] != 0xffffffffu || c->load_delay_pending) return false;
        const int32_t cv = (int32_t)*cp;
        if (!((int32_t)*vp < (int32_t)g[4]) || cv < 2) return false;
        uint32_t n = budget / HLE_VSYNC_CYCLES;
        if (n > (uint32_t)cv - 1u) n = (uint32_t)cv - 1u;
        if (n < 1u) return false;
        *cp = (uint32_t)cv - n; g[2] = 1u;
        *cyc = n * HLE_VSYNC_CYCLES; *ins = n * 14u;
        return true;
    }
    if (pc == 0x80059d54u) {
        if (!hle_sig(m, pc, hle_sig_poll, 6)) return false;
        const uint32_t *w = hle_ram(m, g[5]);
        if (!w) return false;
        const uint32_t mem = *w;
        if (((g[3] ^ mem) & g[2]) != 0u) return false;        /* la condition est deja remplie : la boucle sort normalement */
        const uint32_t n = budget / (7u + PSX_LOAD_CYCLES);
        if (n < 2u) return false;
        g[12] = mem; g[13] = g[3] ^ mem; g[14] = 0u;
        *cyc = n * (7u + PSX_LOAD_CYCLES); *ins = n * 6u;
        return true;                                           /* pc inchange : on reste en attente */
    }
    if (pc == 0x80059dc8u) {
        if (!hle_sig(m, pc, hle_sig_vs1, 6) || !hle_sig(m, 0x80059dfcu, hle_sig_vs2, 6)) return false;
        uint32_t *cp = hle_ram(m, g[29] + 28u), *vp = hle_ram(m, 0x80079d9cu);
        if (!cp || !vp) return false;
        const uint32_t cv = *cp, V = *vp;
        if (!((int32_t)V < (int32_t)g[5]) || cv < 2u) return false;
        uint32_t n = budget / HLE_VSYNC_CYCLES;
        if (n > cv - 1u) n = cv - 1u;
        if (n < 1u) return false;
        *cp = cv - n;
        g[2] = cv - n + 1u; g[24] = cv - n + 1u; g[25] = cv - n; g[8] = V; g[1] = 1u;
        *cyc = n * HLE_VSYNC_CYCLES; *ins = n * 12u;
        return true;
    }
    return false;
}

/* ------------------------------------------------------------------------------------------------ */
/* Boucles d'attente quelconques (mode allege). Si le programme repasse au meme endroit avec exactement les memes registres, il ne
 * fait qu'attendre : on laisse passer le temps au lieu de le refaire tourner. C'est toujours sans danger, car seul le temps avance
 * (comme si un tour de boucle avait dure plus longtemps) : aucun registre ni aucune memoire n'est invente. */

static bool idle_same(IdleState *s, const PsxCpu *c, uint32_t pc, uint32_t val)
{
    /* une boucle peut lire plusieurs registres : on garde le meme point de repere tant qu'il revient regulierement */
    if (s->valid && s->pc != pc && ++s->other < 12u) return false;
    s->other = 0u;
    if (s->valid && s->pc == pc && s->val == val) {
        unsigned i = 1u;
        if (s->copied) while (i < 32u && s->gpr[i] == c->gpr[i]) i++;
        if (i == 32u) return true;
        memcpy(s->gpr, c->gpr, sizeof s->gpr);                 /* les registres ne sont releves qu'a la deuxieme lecture identique */
        s->copied = true;
        return false;
    }
    s->pc = pc; s->val = val; s->valid = true; s->copied = false;
    return false;
}

/* Cycles jusqu'au prochain evenement du port manette (0xffffffff : aucun). */
static uint32_t sio_event(const PsxMachine *m)
{
    uint32_t e = 0xffffffffu;
    if (m->sio.transfer_pending) e = m->sio.transfer_cycles_remaining;
    if (m->sio.ack_scheduled && m->sio.ack_delay_remaining < e) e = m->sio.ack_delay_remaining;
    if (m->sio.dsr_cycles_remaining != 0u && m->sio.dsr_cycles_remaining < e) e = m->sio.dsr_cycles_remaining;
    return e;
}

/* Temps a laisser passer : jusqu'a la fin de la ligne video (c'est la que tombent HBlank et VBlank). */
/* far : attente qu'une interruption seule peut terminer ; on saute d'un coup jusqu'au prochain evenement connu. */
static uint32_t idle_skip(PsxMachine *m, uint32_t pending, uint64_t target, bool far)
{
    if (far && m->bus.lazy_quiet > pending) {
        const uint64_t at = m->elapsed_system_cycles + pending;
        const uint32_t q = m->bus.lazy_quiet - pending;
        return at >= target ? 0u : target - at < q ? (uint32_t)(target - at) : q;
    }
    psx_machine_sync(m);
    const uint32_t line = m->gpu_timing_pal ? 2169u : 2153u, used = m->gpu_scanline_cycle_phase + pending;
    const uint64_t cur = m->elapsed_system_cycles + pending;
    uint32_t n = used < line ? line - used : 0u;
    /* dialogue avec la manette en cours : s'arreter pile au prochain evenement (l'impulsion /ACK est tres courte) */
    {
        uint32_t e = sio_event(m);
        if (e != 0xffffffffu) { e = e > pending ? e - pending : 0u; if (e < n) n = e; }
    }
    if (cur >= target) return 0u;
    if (target - cur < n) n = (uint32_t)(target - cur);
    return n;
}

/* Lecture d'un registre materiel qui vient de rendre val : le code qui suit va-t-il relire en boucle ? Reconnu par la forme.
 *  1) lw/lhu r ; nop ; andi t,r,bits ; beqz|bnez t -> lw ; nop
 *  2) la meme avec un compteur d'essais dans la pile (pilote manette du BIOS : 81 essais, 60 fois par seconde pour un port vide).
 * Retour : 0 non, 1 attente simple, 2 attente avec compteur (*left essais restants, *ctr le compteur). */
static unsigned poll_shape(const PsxMachine *m, uint32_t pc, uint32_t val, uint32_t **ctr, uint32_t *left)
{
    const uint8_t *const p = fetch_ptr(m, pc);
    uint32_t w[5], b[6];
    if (!p || (pc & 0xffffu) < 24u || (pc & 0xffffu) > 0xffe0u) return 0u;
    memcpy(w, p, sizeof w);
    const uint32_t rt = (w[0] >> 16) & 31u, rd = (w[2] >> 16) & 31u, br = w[3] >> 26;
    if (w[1] || (w[2] >> 26) != 0x0cu || ((w[2] >> 21) & 31u) != rt || rd == 0u || (br != 4u && br != 5u) || (w[3] & 0x03ff0000u) != rd << 21) return 0u;
    if (((val & w[2] & 0xffffu) == 0u) != (br == 4u)) return 0u;                 /* la condition est remplie : on sort */
    if ((w[3] & 0xffffu) == 0xfffcu) return w[4] == 0u ? 1u : 0u;
    if ((w[3] & 0xffffu) != 0xfff6u || (w[4] & 0xffe00000u) != 0x8fa00000u) return 0u;
    memcpy(b, p - 24, sizeof b);
    const uint32_t v = (w[4] >> 16) & 31u, off = w[4] & 0xffffu, ra = (b[0] >> 16) & 31u, rb = (b[3] >> 16) & 31u;
    if (b[0] != (0x8fa00000u | ra << 16 | off) || (b[1] >> 16) != (0x2800u | v << 5 | v) || b[2] != (0x38000001u | v << 21 | v << 16) ||
        b[3] != (0x24000001u | ra << 21 | rb << 16) || (b[4] >> 16) != (0x1400u | v << 5) || b[5] != (0xafa00000u | rb << 16 | off)) return 0u;
    const uint32_t sp = m->cpu.gpr[29] + (uint32_t)(int32_t)(int16_t)off;
    if ((sp & 3u) || (sp & 0x1fffffffu) >= PSX_RAM_MIRROR_END || (sp & 0x40000000u)) return 0u;
    *ctr = (uint32_t *)(void *)(m->memory.ram + (sp & (PSX_RAM_SIZE - 1u)));
    const int32_t n = (int32_t)(int16_t)b[1] - (int32_t)**ctr;
    if (n <= 0 || n > 4096) return 0u;
    *left = (uint32_t)n;
    return 2u;
}

/* Le programme est-il en train d'attendre ? On suit un tour de boucle instruction par instruction : c'est une attente s'il revient au meme
 * endroit avec les memes registres sans avoir fait avancer la memoire (a part, au plus, deux compteurs augmentes ou diminues de 1 : les
 * delais de garde du kit Sony). Reconnait CdSync, CdReadSync, DrawSync, la lecture de manette en boucle, etc. sans adresse fixe.
 * Les instructions suivies sont reellement executees ; *ins et *cyc recoivent leur cout. Retour : 2 attente
 * d'une interruption, 1 attente, 0 non, -1 erreur. */
#ifndef JIT_PROBE
#define JIT_PROBE 1
#endif
#define PROBE_STEPS 300u
#define PROBE_STORES 24u
typedef struct { uint32_t ins; uint8_t word; } ProbeStep;      /* word : numero du mot ecrit par la boucle qui est lu ou ecrit, 0xff sinon */

/* La boucle change des registres ou de la memoire (compteur, generateur aleatoire...), mais sa sortie en depend-elle ? On suit la propagation
 * des valeurs qui changent d'un tour a l'autre (regs, words) dans la trace d'un tour. Si aucune branche ni aucune adresse n'en depend, tous les
 * tours suivants prendront le meme chemin : seule une interruption peut arreter la boucle, comme si ce tour durait plus longtemps. */
static bool loop_is_blind(const ProbeStep *t, unsigned n, uint32_t regs, uint32_t words)
{
    for (unsigned round = 0u; round < 6u; ++round) {
        uint32_t r = regs, w = words, late = 0u, late_reg = 0u;
        bool hl = true;                                            /* HI/LO : suppose variable tant qu'il n'est pas recalcule */
        for (unsigned i = 0u; i < n; ++i) {
            const uint32_t ins = t[i].ins, op = ins >> 26, fn = ins & 63u, rt = (ins >> 16) & 31u, rd = (ins >> 11) & 31u;
            const uint32_t base = 1u << ((ins >> 21) & 31u), in = reads_of(ins) & ~1u;
            const uint32_t due = late, due_reg = late_reg;         /* chargement precedent : visible apres cette instruction */
            bool hot = (r & in) != 0u;
            late_reg = 0u;
            if (op == 0u) {
                if (fn == 0x08u || fn == 0x09u) { if (hot) return false; if (fn == 0x09u) r &= ~(1u << rd); }
                else if (fn >= 0x18u && fn <= 0x1bu) hl = hot;
                else if (fn == 0x11u || fn == 0x13u) hl |= hot;
                else if (fn == 0x0cu || fn == 0x0du) return false;
                else { if (fn == 0x10u || fn == 0x12u) hot = hl; if (hot) r |= 1u << rd; else r &= ~(1u << rd); }
            } else if (op == 1u || (op >= 4u && op <= 7u)) { if (hot) return false; if (op == 1u && rt >= 16u) r &= ~(1u << 31); }
            else if (op == 2u) { }
            else if (op == 3u) r &= ~(1u << 31);
            else if (op >= 8u && op <= 15u) { if (hot) r |= 1u << rt; else r &= ~(1u << rt); }
            else if (op >= 0x20u && op <= 0x26u) {
                if (r & base) return false;
                hot = t[i].word != 0xffu && ((w >> t[i].word) & 1u);
                if ((op == 0x22u || op == 0x26u) && ((r >> rt) & 1u)) hot = true;
                late_reg = 1u << rt; late = hot;
            } else if ((op >= 0x28u && op <= 0x2bu) || op == 0x2eu) {
                if (r & base) return false;
                if ((r >> rt) & 1u) w |= 1u << t[i].word;
                else if (op == 0x2bu) w &= ~(1u << t[i].word);
            } else return false;
            if (due_reg) { if (due) r |= due_reg; else r &= ~due_reg; }
            r &= ~1u;
        }
        if (((r & ~regs) | (w & ~words)) == 0u) return true;       /* stable : rien d'autre ne change */
        regs |= r; words |= w;
    }
    return false;
}

static int idle_probe(PsxMachine *m, uint32_t *ins, uint32_t *cyc)
{
    PsxCpu *const c = &m->cpu;
    static ProbeStep trace[PROBE_STEPS];
    static uint32_t load_at[PROBE_STEPS];
    uint32_t at[PROBE_STORES], old[PROBE_STORES], gpr[32];
    unsigned n = 0u;
    bool io = false, first = true;
    const uint32_t pc0 = c->pc;
    int result = 0;
    memcpy(gpr, c->gpr, sizeof gpr);
    m->defer_advance = true;
    for (unsigned k = 0u; k < PROBE_STEPS; ++k) {
        const uint8_t *ip = fetch_ptr(m, c->pc);
        uint32_t d = 0u;
        if (!ip) break;
        {
            const uint32_t w = rd32(ip), op = w >> 26;
            trace[k].ins = w; trace[k].word = 0xffu; load_at[k] = 0u;
            if ((op >= 0x20u && op <= 0x26u) || op == 0x32u) {
                const uint32_t ph = (c->gpr[(w >> 21) & 31u] + (uint32_t)(int32_t)(int16_t)w) & 0x1fffffffu;
                if (ph >= 0x1f801000u && ph < 0x1f803000u) io = true;
                else if (ph < PSX_RAM_MIRROR_END) load_at[k] = (uint32_t)(uintptr_t)(m->memory.ram + (ph & (PSX_RAM_SIZE - 1u) & ~3u));
                else if (ph - PSX_SCRATCH_BASE < PSX_SCRATCH_SIZE) load_at[k] = (uint32_t)(uintptr_t)((const uint8_t *)m->memory.scratchpad + ((ph - PSX_SCRATCH_BASE) & ~3u));
            }
            if ((op >= 0x28u && op <= 0x2eu) || op == 0x3au) {
                const uint32_t ph = (c->gpr[(w >> 21) & 31u] + (uint32_t)(int32_t)(int16_t)w) & 0x1ffffffcu;
                const uint32_t *word;
                unsigned i = 0u;
                if (ph < PSX_RAM_MIRROR_END) word = (const uint32_t *)(const void *)(m->memory.ram + (ph & (PSX_RAM_SIZE - 1u)));
                else if (ph - PSX_SCRATCH_BASE < PSX_SCRATCH_SIZE) word = (const uint32_t *)(const void *)((const uint8_t *)m->memory.scratchpad + (ph - PSX_SCRATCH_BASE));
                else break;                                                    /* ecriture vers un peripherique : pas une simple attente */
                while (i < n && at[i] != (uint32_t)(uintptr_t)word) i++;
                if (i == n) {
                    if (n == PROBE_STORES) break;
                    at[n] = (uint32_t)(uintptr_t)word; old[n] = *word; n++;
                }
                trace[k].word = (uint8_t)i;
            }
        }
        if (!psx_fast_run_ex(m, 0x7fffffffu, 1u, &d)) { result = -1; break; }
        *ins += d ? d : 1u;
        if (first && c->pc == pc0 && !c->delay_slot_pending && !c->load_delay_pending) {
            first = false;
            if (!io && (m->cop0_status & 1u) != 0u) {
                uint32_t regs = 0u, words = 0u;
                /* lectures d'un mot ecrit par la boucle : retrouver son numero (l'ecriture vient souvent apres la lecture) */
                for (unsigned i = 1u; i < 32u; i++) if (gpr[i] != c->gpr[i]) regs |= 1u << i;
                for (unsigned i = 0u; i < n; i++) if (*(const uint32_t *)(uintptr_t)at[i] != old[i]) words |= 1u << i;
                for (unsigned i = 0u; i <= k; i++)
                    if (load_at[i]) for (unsigned j = 0u; j < n; j++) if (at[j] == load_at[i]) trace[i].word = (uint8_t)j;
                if (loop_is_blind(trace, k + 1u, regs, words)) { result = 2; break; }
            }
        }
        if (c->pc == pc0 && !c->delay_slot_pending && !c->load_delay_pending && memcmp(gpr, c->gpr, sizeof gpr) == 0) {
            unsigned changed = 0u;
            for (unsigned i = 0u; i < n; i++) {
                const uint32_t diff = *(const uint32_t *)(uintptr_t)at[i] - old[i];
                if (diff == 0u) continue;
                if ((diff != 1u && diff != 0xffffffffu) || ++changed > 2u) { changed = 99u; break; }
            }
            /* interruptions coupees : un compteur est un delai de garde court (manette) ; l'allonger ferait rater des images */
            result = changed == 0u || (changed <= 2u && (m->cop0_status & 1u) != 0u);
            if (result && !io && (m->cop0_status & 1u) != 0u) result = 2;       /* memoire seule : seule une interruption y mettra fin */
            break;
        }
    }
    m->defer_advance = false;
    *cyc += m->deferred_cycles;
    m->deferred_cycles = 0u;
    return result;
}

/* MFC0, MTC0 et RFE, seuls ou juste apres un « jr ». Rend les cycles consommes, 0 si ce n'est pas un cas simple (rien n'a change). */
static int quick_cop0(PsxMachine *m, uint32_t pc)
{
    PsxCpu *const c = &m->cpu;
    const uint8_t *ip = fetch_ptr(m, pc);
    uint32_t ins, target = pc + 4u;
    bool jump = false;
    if (!ip) return 0;
    ins = rd32(ip);
    if ((ins & 0xfc1fffffu) == 0x00000008u) {                                      /* jr rs */
        target = c->gpr[(ins >> 21) & 31u];
        ip = fetch_ptr(m, pc + 4u);
        if (!ip || (target & 3u) != 0u) return 0;
        ins = rd32(ip);
        jump = true;
    }
    if ((ins >> 26) != 0x10u) return 0;
    {
        const uint32_t rs = (ins >> 21) & 31u, rt = (ins >> 16) & 31u, rd = (ins >> 11) & 31u;
        const bool rfe = rs == 16u && (ins & 0x7ffu) == 0x10u, load = rs == 0u, store = rs == 4u;
        uint32_t value = 0u;
        if (!rfe && !(rd == 12u || rd == 13u || rd == 14u) ) return 0;
        if (!rfe && !load && !store) return 0;
        if (store && rd != 12u) return 0;
        if (load && rd == 13u) psx_machine_refresh_interrupts(m);
        if (load) value = rd == 12u ? m->cop0_status : rd == 13u ? m->cop0_cause : m->cop0_epc;
        /* le chargement precedent arrive : apres un « jr » il est visible dans la case de delai, sinon seulement apres cette instruction */
        if (store && !jump) value = c->gpr[rt];
        if (c->load_delay_pending) {
            if (!(load && !jump && c->load_delay_register == rt) && c->load_delay_register != 0u) c->gpr[c->load_delay_register] = c->load_delay_value;
            c->load_delay_pending = false;
        }
        if (store && jump) value = c->gpr[rt];
        if (load && rt != 0u) { c->load_delay_pending = true; c->load_delay_register = (uint8_t)rt; c->load_delay_value = value; c->load_delay_mergeable = false; }
        if (store) { m->cop0_status = value; flush_wanted = true; }
        if (rfe) { m->cop0_status = (m->cop0_status & ~15u) | ((m->cop0_status >> 2) & 15u); flush_wanted = true; }
        c->gpr[0] = 0u;
        c->pc = target; c->next_pc = target + 4u;
    }
    return jump ? 2 : 1;
}

bool psx_jit_run_ex(PsxMachine *m, uint32_t cycles, uint32_t max_instructions, uint32_t *instructions_done)
{
    if (!m || !J.ready || m != J.m) return psx_fast_run_ex(m, cycles, max_instructions, instructions_done);
    PsxCpu *c = &m->cpu;
    const uint64_t target = m->elapsed_system_cycles + cycles;
    const bool bounded = max_instructions != 0xffffffffu;
    uint32_t pending = 0u, since_flush = 0u, insns = 0u;
    uint32_t batch = JIT_BATCH_CYCLES;           /* duree du lot en cours : allongee quand l'horloge sait que rien ne peut arriver */
    bool force_step = false;
    Entry *ent = NULL;
    uint32_t rc = 0u;
    if (m->gte.busy_cycles) psx_gte_advance_cycles(&m->gte, 255u);
    m->gte.immediate = m->lite;
    if (instructions_done) *instructions_done = 0u;

#define FLUSH() do { uint32_t c_ = pending; pending = 0u; if (c_) { const uint32_t t_ = JNOW(); if (m->debug_noadv) m->elapsed_system_cycles += c_; else if (!psx_machine_advance_system_cycles(m, c_)) return false; J.st.us_adv += JNOW() - t_; } } while (0)

    while (m->elapsed_system_cycles + pending < target && (!bounded || insns < max_instructions)) {
        const uint32_t tl0_ = JNOW();
        if (m->memory.code_dirty) flush_cache();
        if (idle_wanted) {
            idle_wanted = false;
            const uint32_t n_ = idle_skip(m, pending, target, false);
            pending += n_; since_flush = 0x7fffffffu; J.st.idle_cycles += n_;
            if (n_) continue;
        }

        const bool forced_ = flush_wanted;                 /* simple verification d'interruption : pas un bon endroit pour chercher une attente */
        if (flush_wanted) { flush_wanted = false; since_flush = 0x7fffffffu; }
        if (since_flush >= batch) {
            since_flush = 0u;
            FLUSH();
            batch = m->lite && m->bus.lazy_quiet > JIT_BATCH_CYCLES ? (m->bus.lazy_quiet < JIT_BATCH_MAX ? m->bus.lazy_quiet : JIT_BATCH_MAX) : JIT_BATCH_CYCLES;
            const uint32_t ti_ = JNOW();
            psx_machine_refresh_interrupts(m);
            J.st.us_compile += JNOW() - ti_;
            if (!c->delay_slot_pending && psx_machine_interrupt_eligible(m)) {
                const uint32_t te_ = JNOW();
                if (!psx_machine_step(m)) return false;
                J.st.us_top += JNOW() - te_;
                insns++;
                idle_run = idle_left = 0u;
                continue;
            }
            if (JIT_PROBE && m->lite && !bounded && !forced_) {
                /* attente reconnue : une ligne video a la fois, pour qu'une interruption y mette fin tout de suite */
                /* les endroits deja reconnus sont verifies tout de suite, le reste de moins en moins souvent */
                uint32_t *const known_ = &probe_known[(c->pc >> 2) & 63u];
                if (idle_left == 0u && probe_wait != 0u && *known_ != c->pc) probe_wait--;
                else if (idle_left == 0u && !c->delay_slot_pending && !c->load_delay_pending && !(c->pc & 3u) && jit_is_clean(m) &&
                         (m->cop0_status & (SR_USER | SR_ISOLATE | 1u)) == 1u) {      /* pas dans un gestionnaire d'interruption */
                    uint32_t cy_ = 0u;
                    const uint32_t from_ = c->pc;
                    const int r_ = idle_probe(m, &insns, &cy_);
                    pending += cy_;
                    if (r_ < 0) return false;
                    if (r_) { idle_run = r_ == 2 ? 64u : idle_run ? (idle_run < 8u ? idle_run * 4u : 32u) : 1u; idle_left = idle_run; *known_ = from_; }
                    else {
                        if (*known_ == from_) *known_ = 0xffffffffu;
                        idle_run = 0u; probe_backoff = probe_backoff ? (probe_backoff < 512u ? probe_backoff * 2u : 512u) : 32u; probe_wait = probe_backoff; }     /* une recherche ratee coute ~300 pas */
                }
                if (idle_left != 0u) {
                    /* boucle serree : ligne apres ligne, jusqu'a ce qu'une interruption soit prete */
                    while (idle_left != 0u) {
                        const uint32_t n_ = idle_skip(m, pending, target, true);
                        if (n_ == 0u) { idle_left--; break; }
                        idle_left--;
                        pending += n_; J.st.idle_cycles += n_;
                        FLUSH();
                        psx_machine_refresh_interrupts(m);
                        since_flush = 0x7fffffffu;
                        if (psx_machine_interrupt_eligible(m)) break;
                    }
                    continue;
                }
            }
        }
        if (!jit_is_clean(m)) {
            /* transaction memoire / DMA en cours : pas precis, mais le temps est regroupe quand c'est possible */
            if (m->dma.chopping_in_progress) { FLUSH(); const uint32_t tc_ = JNOW(); J.st.chop_steps++; if (!psx_machine_step(m)) return false; J.st.us_post += JNOW() - tc_; insns++; continue; }
            const uint32_t t1_ = JNOW();
            m->defer_advance = true;
            const bool ok_ = psx_machine_step(m);
            m->defer_advance = false;
            J.st.us_step += JNOW() - t1_;
            { const uint32_t d_ = m->deferred_cycles; m->deferred_cycles = 0u; pending += d_; since_flush += d_ ? d_ : 1u; }
            if (!ok_) return false;
            insns++;
            continue;
        }

        /* Boucle rapide : enchaine les blocs deja traduits sans repasser par le reste du dispatcher. Valable seulement tant que
         * aucun etat "precis" n'est en attente (delai de branche/chargement, transaction, mode utilisateur...). */
        if (!bounded && !force_step && !c->delay_slot_pending && !c->load_delay_pending && !(c->pc & 3u) &&
            !(m->cop0_status & (SR_USER | SR_ISOLATE))) {
            uint32_t fpc = c->pc;
            uint32_t fpend = pending, fsince = since_flush, fins = insns, runs = 0u;
            const uint64_t room64 = target > m->elapsed_system_cycles ? target - m->elapsed_system_cycles : 0u;
            const uint32_t room = room64 > 0x7fffffffu ? 0x7fffffffu : (uint32_t)room64;
            Entry *e;
            bool jumped = true;
            for (;;) {
                if (fpend >= room || fsince >= batch || m->memory.code_dirty || idle_wanted || flush_wanted) break;
                e = tbl_find(fpc, 0u);
                if (e->pc != fpc || e->state != 1u || e->entld != 0u || (e->hle && m->lite)) break;
                if (jumped) {
                    JrSlot *const js = &J.jr[(fpc >> 2) & (JR_SLOTS - 1u)];
                    js->pc = fpc; js->body = e->body;
                }
                uint32_t lim = batch - fsince, lim2 = room - fpend;
                if (lim2 < lim) lim = lim2;
                J.ctx.lim = lim << 12;
#ifdef JIT_HOT
                { extern unsigned long hot_pc[1u << 22]; hot_pc[((fpc >> 2) & 0xfffffu) | ((fpc >> 31) << 20)]++; }
#endif
                const uint32_t frc = e->fn(c->gpr, m->memory.ram, &J.ctx);
                runs++;
                if (frc != 0u || J.ctx.ldinfo) {
                    /* abandon ou chargement en attente : traite par le chemin general (qui relit le cumul) */
                    ent = e; rc = frc;
                    J.st.block_runs += runs; J.st.insns_in_blocks += fins - insns;
                    pending = fpend; since_flush = fsince; insns = fins;
                    c->pc = fpc;
                    goto run_done;
                }
                const uint32_t acc = J.ctx.acc, lk = J.ctx.link;
                J.ctx.acc = 0u; J.ctx.link = 0u;
                const uint32_t cyc_ = acc >> 12, nin_ = acc & 4095u;
                fpc = J.ctx.next_pc;
                fpend += cyc_; fsince += cyc_; fins += nin_;
                if (m->gte.busy_cycles) psx_gte_advance_cycles(&m->gte, cyc_);
                if (J.ctx.dirty) { J.ctx.dirty = 0u; m->memory.code_dirty = 1u; }
                jumped = lk == 0u;
                if (lk) {
                    Link *L = (Link *)(uintptr_t)lk;
                    Entry *B = tbl_find(fpc, 0u);
                    if (!L->done && L->lit && L->target == fpc && !(m->lite && hle_pc(fpc)) && B->pc == fpc && B->state == 1u && B->entld == 0u) {
                        *L->lit = B->body; sync_code(L->lit, 4u); L->done = 1u; J.st.links++;
                    }
                }
            }
            J.st.block_runs += runs; J.st.insns_in_blocks += fins - insns;
            pending = fpend; since_flush = fsince; insns = fins;
            c->pc = fpc; c->next_pc = fpc + 4u; c->load_delay_pending = false;
            if (runs) continue;
        }

        const uint32_t tl1_ = JNOW();
        J.st.us_top += tl1_ - tl0_;
        bool fresh = false;
        const uint32_t pc = c->pc;
        if (m->lite && !bounded && hle_pc(pc) && !c->delay_slot_pending && (!c->load_delay_pending || pc == 0x80054160u) && !(m->cop0_status & (SR_USER | SR_ISOLATE)) &&
            jit_is_clean(m)) {
            uint64_t cur = m->elapsed_system_cycles + pending;
            uint32_t budget = HLE_CHUNK;
            if (target > cur && target - cur < budget) budget = (uint32_t)(target - cur);
            uint32_t hc = 0u, hi = 0u;
            if (budget && hle_run(m, pc, budget, &hc, &hi)) {
                pending += hc; since_flush += hc; insns += hi;
                J.st.hle_runs++; J.st.hle_cycles += hc;
                if (m->gte.busy_cycles) psx_gte_advance_cycles(&m->gte, hc);
                continue;
            }
        }
        /* un chargement en attente (non LWL/LWR) n'empeche pas le JIT : le bloc est compile pour cette entree */
        const unsigned entry_ld = (c->load_delay_pending && !c->load_delay_mergeable) ? c->load_delay_register : 0u;
        ent = tbl_find(pc, entry_ld);
        bool step_only = force_step || c->delay_slot_pending || (c->load_delay_pending && !entry_ld) ||
                         (m->cop0_status & (SR_USER | SR_ISOLATE)) || (pc & 3u);
        const bool force_mmio_off = false;
        force_step = false;

        if (!step_only) {
            if (ent->state == 0u || ent->pc != pc || ent->entld != entry_ld) {
                if (J.cap_hw - J.used_hw < 1400u) { flush_cache(); ent = tbl_find(pc, entry_ld); }
                ent->pc = pc;
                ent->entld = (uint8_t)entry_ld;
                const uint32_t t3_ = JNOW();
                if (compile(m, pc, ent, entry_ld)) { ent->state = 1u; ent->hle = hle_pc(pc); J.st.blocks_compiled++; fresh = true; }
                else ent->state = 2u;
                J.st.us_compile += JNOW() - t3_;
            }
            if (ent->state != 1u) step_only = true;
            else if (entry_ld && !(pc & 0x03e00000u) && !hle_pc(pc)) {
                JrSlot *const js = &J.jr_load[(pc >> 2) & (JR_SLOTS - 1u)];
                js->pc = pc ^ (entry_ld << 21); js->body = ent->body;
            }
        }

        if (step_only && m->lite && !bounded && !c->delay_slot_pending && !(m->cop0_status & (SR_USER | SR_ISOLATE)) && !(pc & 3u) && !m->defer_advance) {
            /* COP0 (sections critiques, retour d'interruption), seul ou dans la case de delai d'un jr : tres frequent, et le coeur precis recopie tout l'etat. */
            const int q_ = quick_cop0(m, pc);
            if (q_ != 0) {
                pending += (uint32_t)q_; since_flush += (uint32_t)q_; insns += q_ > 1 ? 2u : 1u;
                if (m->gte.busy_cycles) psx_gte_advance_cycles(&m->gte, (uint32_t)q_);
                continue;
            }
        }

        if (step_only && !force_mmio_off && !c->delay_slot_pending && !(m->cop0_status & (SR_USER | SR_ISOLATE)) && !(pc & 3u) &&
            !m->defer_advance) {
            /* Voie rapide MMIO : un chargement/ecriture simple vers un peripherique, sans passer par le coeur precis. */
            const uint8_t *ip = fetch_ptr(m, pc);
            if (ip) {
                const uint32_t ins = rd32(ip);
                const uint32_t op = ins >> 26, rs = (ins >> 21) & 31u, rt = (ins >> 16) & 31u;
                if ((op == 0x20u || op == 0x21u || op == 0x23u || op == 0x24u || op == 0x25u || op == 0x28u || op == 0x29u || op == 0x2bu)) {
                    const uint32_t addr = c->gpr[rs] + (uint32_t)(int32_t)(int16_t)ins;
                    const bool st = op >= 0x28u;
                    const uint32_t sz = (op == 0x20u || op == 0x24u || op == 0x28u) ? 1u : (op == 0x21u || op == 0x25u || op == 0x29u) ? 2u : 4u;
                    const uint32_t ph = addr & 0x1fffffffu;
                    if (!(addr & (sz - 1u)) && !(addr & 0x40000000u) && ph >= 0x1f801000u && ph < 0x1f803000u) {
#ifdef JIT_MMIO_HIST
                        { extern unsigned long mmio_hist[2048][2]; mmio_hist[(ph - 0x1f801000u) >> 1][st]++; }
#endif
                        /* Mode allege : ces registres changent lentement (compteurs, GPUSTAT, I_MASK, DMA) ; une valeur vieille d'au plus un
                         * lot suffit, inutile de mettre toute la machine a jour a chaque lecture. */
                        const bool slow_reg = slow_register(ph);
                        if (st || !m->lite || !slow_reg) FLUSH();
                        uint32_t val = 0u; bool ok = true;
                        if (st) {
                            const uint32_t b = c->gpr[rt];
                            ok = sz == 1u ? psx_bus_write8(&m->bus, addr, (uint8_t)b) : sz == 2u ? psx_bus_write16(&m->bus, addr, (uint16_t)b)
                                                                                           : psx_bus_cpu_write32(&m->bus, addr, b);
                        } else if (sz == 1u) { uint8_t v8; ok = psx_bus_read8(&m->bus, addr, &v8); val = (op == 0x20u) ? (uint32_t)(int32_t)(int8_t)v8 : v8; }
                        else if (sz == 2u) { uint16_t v16; ok = psx_bus_read16(&m->bus, addr, &v16); val = (op == 0x21u) ? (uint32_t)(int32_t)(int16_t)v16 : v16; }
                        else ok = psx_bus_read32(&m->bus, addr, &val);
                        if (ok) {
                            const bool had_ld = c->load_delay_pending;
                            const uint32_t old_reg = c->load_delay_register, old_val = c->load_delay_value;
                            if (had_ld && !(!st && rt == old_reg)) { if (old_reg) c->gpr[old_reg] = old_val; }
                            if (!st && rt) { c->load_delay_pending = true; c->load_delay_register = (uint8_t)rt; c->load_delay_value = val; c->load_delay_mergeable = false; }
                            else c->load_delay_pending = false;
                            c->gpr[0] = 0u;
                            c->pc = c->next_pc; c->next_pc += 4u;
                            const uint32_t cost = st ? 2u : 5u;
                            pending += cost; since_flush += cost; insns++;
                            if (m->gte.busy_cycles) psx_gte_advance_cycles(&m->gte, cost);
                            J.st.mmio_fast++;
                            if (st) idle_io.valid = false;
                            else if (m->lite && !bounded) {
                                uint32_t *ctr_ = NULL, left_ = 0u;
                                const unsigned shape_ = slow_reg ? 0u : poll_shape(m, pc, val, &ctr_, &left_);
                                if (shape_ == 2u && ph == 0x1f801070u && (rd32(ip + 8) & 0xffffu) == 0x80u) {
                                    /* seul le port manette peut y mettre fin : passer les essais d'un coup, jusqu'a son prochain evenement */
                                    const uint32_t e_ = sio_event(m);
                                    if (e_ != 0xffffffffu && e_ / 12u + 1u < left_) left_ = e_ / 12u + 1u;
                                    *ctr_ += left_; pending += left_ * 12u; insns += left_ * 10u; since_flush = 0x7fffffffu; J.st.idle_cycles += left_ * 12u;
                                    continue;
                                }
                                if (shape_ != 1u && !idle_same(&idle_io, c, pc, val)) continue;
                                uint32_t n_ = idle_skip(m, pending, target, false);
                                const uint32_t cap_ = ph == 0x1f801070u ? 1024u : 256u;
                                if (!slow_reg && n_ > cap_) n_ = cap_;   /* manette, I_STAT : reponse en quelques centaines de cycles */
                                pending += n_; since_flush = 0x7fffffffu; J.st.idle_cycles += n_;
                            }
                            continue;
                        }
                    }
                }
            }
        }

        if (step_only) {
#ifdef JIT_DEBUG_HIST
            { const uint8_t *hp = fetch_ptr(m, pc); if (hp) { uint32_t w = rd32(hp); unsigned k = (w >> 26) == 0u ? 64u + (w & 63u) : (w >> 26);
              J_hist[k]++;
              if (k == 0x2bu || k == 0x28u || k == 0x29u) { extern int printf(const char *, ...); static unsigned nn; if (++nn % 9973u == 0u) printf("PC %08x ins %08x ea %08x ld%d ds%d fs%d ent%d\n", pc, w, c->gpr[(w >> 21) & 31u] + (uint32_t)(int32_t)(int16_t)w, c->load_delay_pending, c->delay_slot_pending, 0, ent->state); }
              if (c->load_delay_pending) J_hist[128]++; if (c->delay_slot_pending) J_hist[129]++; if (force_step) J_hist[130]++; if (ent->state == 2u) J_hist[131]++; } }
#endif
            uint32_t d = 0u;
            const uint32_t t2_ = JNOW();
            m->defer_advance = true;
#ifdef JIT_DEBUG_DUMP
            { extern int printf(const char *, ...); printf("STEP pc=%08x ld=%u reg=%u val=%08x\n", pc, c->load_delay_pending, c->load_delay_register, c->load_delay_value); }
#endif
            const bool ok2_ = psx_fast_run_ex(m, 0x7fffffffu, 1u, &d);
            m->defer_advance = false;
            J.st.us_step += JNOW() - t2_;
            { const uint32_t d_ = m->deferred_cycles; m->deferred_cycles = 0u; pending += d_; since_flush += d_; }
            if (!ok2_) return false;
#ifdef JIT_DEBUG_DUMP
            { extern int printf(const char *, ...); printf("  apres: pc=%08x ld=%u reg=%u val=%08x d=%u\n", c->pc, c->load_delay_pending, c->load_delay_register, c->load_delay_value, d); }
#endif
            insns += d ? d : 1u;
            J.st.fallback_steps++;
            since_flush += 1u;
            continue;
        }

        if (entry_ld) J.ctx.slot[0] = c->load_delay_value;
        const uint32_t tl2_ = JNOW();
        J.st.us_look += tl2_ - tl1_;
        const uint32_t tf_ = tl2_;
        {
            const uint64_t r64 = target > m->elapsed_system_cycles + pending ? target - m->elapsed_system_cycles - pending : 0u;
            uint32_t lim = batch > since_flush ? batch - since_flush : 1u;
            if (r64 < lim) lim = (uint32_t)r64;
            if (lim == 0u || bounded) lim = 1u;
            J.ctx.lim = lim << 12;
        }
        rc = ent->fn(c->gpr, m->memory.ram, &J.ctx);
        const uint32_t tl3_ = JNOW();
        J.st.us_first += tl3_ - tf_;
        J.st.block_runs++;
run_done:
        {
            const uint32_t acc = J.ctx.acc;
            const uint32_t cyc_acc = acc >> 12, nin_acc = acc & 4095u, ldi = J.ctx.ldinfo;
            J.ctx.acc = 0u; J.ctx.link = 0u; J.ctx.ldinfo = 0u;
            if (J.ctx.dirty) { J.ctx.dirty = 0u; m->memory.code_dirty = 1u; }
            pending += cyc_acc; since_flush += cyc_acc; insns += nin_acc;
            J.st.insns_in_blocks += nin_acc;
            if (m->gte.busy_cycles && cyc_acc) psx_gte_advance_cycles(&m->gte, cyc_acc);
            if (rc == 0u) {
                c->pc = J.ctx.next_pc; c->next_pc = J.ctx.next_pc + 4u;
                if (ldi) {
                    c->load_delay_pending = true; c->load_delay_register = (uint8_t)(ldi & 31u);
                    c->load_delay_value = J.ctx.slot[ldi >> 5]; c->load_delay_mergeable = false;
                } else c->load_delay_pending = false;
            } else {
                const uint32_t info = J.ctx.bail_info;
                const uint32_t cyc = info & 0xfffu, nd = (info >> 12) & 0xffu, ldr = (info >> 20) & 31u, ldx = (info >> 28) & 1u;
                c->pc = J.ctx.bail_pc; c->next_pc = J.ctx.bail_pc + 4u;
                c->delay_slot_pending = false;
                if (info & 0x20000000u) {                     /* abandon dans un delai : la branche est deja resolue */
                    c->next_pc = J.ctx.next_pc;
                    c->delay_branch_pc = J.ctx.bail_pc - 4u;
                    c->delay_slot_pending = true;
                }
                c->load_delay_mergeable = false;
                if (ldr) { c->load_delay_pending = true; c->load_delay_register = (uint8_t)ldr; c->load_delay_value = J.ctx.slot[ldx]; }
                else c->load_delay_pending = false;
                pending += cyc; since_flush += cyc; insns += nd;
                J.st.insns_in_blocks += nd;
                if (m->gte.busy_cycles) psx_gte_advance_cycles(&m->gte, cyc);
                J.st.bails++;
                force_step = true;
            }
        }
        J.st.us_post += JNOW() - tl3_;
    }
    FLUSH();
    if (instructions_done) *instructions_done = insns;
    return true;
#undef FLUSH
}

bool psx_jit_run(PsxMachine *machine, uint32_t cycles)
{
    return psx_jit_run_ex(machine, cycles, 0xffffffffu, NULL);
}

#endif
