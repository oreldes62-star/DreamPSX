#include "dreampsx/jit.h"
#include "dreampsx/native.h"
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
 *   r12 = 0x7fe00003 (test d'adresse de mot), r14 = cumul (cycles << ACC_SHIFT | instructions), r4-r7 et r13 = cache de registres PS1
 *   r0-r3 : temporaires (r0 sert d'index pour les acces RAM)
 *   retour : 0 = bloc termine (ctx->next_pc), 1 = abandon avant une instruction (ctx->bail_pc, ctx->bail_info)
 * Les registres PS1 vivent dans gpr[] en memoire ; entre deux blocs tout y est. A l'interieur d'un bloc les resultats restent dans le cache de
 * registres, et chaque sortie possible (abandon, branche prise en cours de route) range elle-meme ce qui manque : un bloc peut donc etre
 * abandonne n'importe ou, en laissant l'instruction fautive au chemin lent.
 * ============================================================================================================ */

typedef struct {
    uint32_t next_pc;     /* 0  */
    uint32_t noptr;       /* 1 : bloc dont une adresse preparee ne visait ni la RAM ni la memoire rapide */
    uint32_t bail_pc;     /* 2  */
    uint32_t bail_info;   /* 3 : cycles | ninsn<<12 | ld_reg<<20 | ld_idx<<28 */
    uint32_t unused;      /* 4 */
    uint32_t slot[2];     /* 5, 6 : valeurs de chargements en attente */
    uint32_t codemap;     /* 7 : adresse de la carte du code */
    uint32_t lim;         /* 8 : limite de cycles du chainage (acc >= lim -> retour au dispatcher) */
    uint32_t acc;         /* 9 : cumul (cycles << ACC_SHIFT | instructions) des blocs executes depuis l'appel */
    uint32_t link;        /* 10 : enregistrement de lien du dernier bloc sorti par un stub non relie */
    uint32_t ldinfo;      /* 11 : chargement en attente a la sortie (reg | slot<<8) */
    uint32_t tmp;         /* 12 : valeur lue par h_load */
    uint32_t scratch;     /* 13 : adresse de la memoire rapide - 0x1f800000 */
    uint32_t jr, jr_load; /* 14, 15 : tables des sauts */
} JitCtx;

enum { C_NPC = 0, C_NOPTR = 1, C_BPC = 2, C_BINFO = 3, C_SLOT = 5, C_CMAP = 7, C_LIM = 8, C_ACC = 9, C_LINK = 10, C_LDI = 11, C_TMP = 12 };

typedef uint32_t (*JitFn)(uint32_t *, uint8_t *, JitCtx *);

/* r10 : sur Dreamcast, RAM - 0x80000000 ; les adresses 0x80xxxxxx et 0x00xxxxxx du jeu s'y ajoutent telles quelles et tombent sur la meme RAM,
 * vue par P1 ou par P0 (meme cache). Ailleurs (qemu), les bits hauts sont retires par une instruction de plus (em_strip). */
#ifdef DREAMPSX_KOS
#define RAM_ARG(m) ((uint8_t *)((uintptr_t)(m)->memory.ram - 0x80000000u))
#else
#define RAM_ARG(m) ((m)->memory.ram)
#endif
#ifndef JIT_MAX_INSNS
#define JIT_MAX_INSNS 32u
#endif
/* longueur visee ; en cas d'echec (constantes trop loin...), on retente plus court */
#ifndef JIT_BATCH_CYCLES
#define JIT_BATCH_CYCLES PSX_FAST_BATCH_CYCLES
#endif
#define ACC_SHIFT 14u                /* cumul d'un lot : cycles << ACC_SHIFT | instructions */
#ifndef JIT_BATCH_MAX
#define JIT_BATCH_MAX (2u * JIT_BATCH_CYCLES)      /* plus long, les attentes du jeu (reconnues en fin de lot) tournent pour rien */
#endif
#define TBL_GAME 32768u
#define TBL_KERNEL 8192u                /* les 64 premiers Kio (noyau du BIOS) ont leur propre zone : le jeu ne les chasse jamais */
#define TBL_SIZE (TBL_GAME + TBL_KERNEL)
#define MAP_SIZE (PSX_RAM_SIZE >> PSX_CODE_MAP_SHIFT)

typedef struct { uint32_t pc; JitFn fn; uint16_t cycles; uint8_t ninsn; uint8_t state; uint8_t ldreg, ldslot; uint8_t entld; bool hle; uint32_t body; } Entry;   /* state 1 = bloc, 2 = aucun */

/* Disposition memoire : les donnees ecrites en permanence (ctx, compteurs) sont isolees sur leurs propres pages de 4 Kio,
 * jamais voisines du tampon de code. Sous Flycast (et tout emulateur qui detecte le code auto-modifiable par page), une ecriture
 * sur une page contenant du code deja traduit declenche une invalidation tres couteuse. */
typedef struct { uint32_t target; uint32_t *lit; uint32_t stub; } Link;     /* *lit : ou va ce saut ; stub : son retour au dispatcher, tant qu'il n'est relie a rien */
/* Fiche d'un bloc, rangee juste apres son code : mots de RAM dont il depend. Une fiche figure dans la liste de chaque page de 256 octets touchee. */
typedef struct { uint32_t low, high; } Run;
typedef struct { uint16_t *body; uint32_t pc; uint8_t entld, dead, nrun, pad; Run run[]; } Meta;
typedef struct Node { struct Node *next; Meta *meta; } Node;
#define MAX_RUN 24u
#define LINK_MAX 24576u
#ifndef SEG_MAX
#define SEG_MAX 8u
#endif

/* Sauts par registre (retours de fonction surtout) : le code genere cherche lui-meme sa cible ici, sans repasser par le dispatcher. */
typedef struct { uint32_t pc, body; } JrSlot;
#define JR_INDEX(pc) ((((pc) ^ (pc) >> 10) >> 2) & (JR_SLOTS - 1u))      /* idem */
#define JR_SLOTS 4096u              /* valeur utilisee dans l'assembleur ci-dessous */

static struct {
    JitCtx ctx;
    PsxJitStats st;
    char pad0[4096];
    bool ready;
    PsxMachine *m;
    uint16_t *code;
    size_t cap_hw, used_hw, end_hw;  /* end_hw : fin du segment en cours */
    Entry tbl[TBL_SIZE];
    uint8_t map[MAP_SIZE];
    uint8_t near[PSX_RAM_SIZE >> 8];  /* 1 : du code traduit dans ces 256 octets ou les suivants */
    Link links[LINK_MAX];
    unsigned nlinks, end_links;
    unsigned seg, nseg;             /* le tampon est rempli segment par segment ; plein, seul le plus ancien est libere (next_segment) */
    Node *page[PSX_RAM_SIZE >> 8];
    unsigned ndead;
    bool flush_all;
    uint32_t base, flushed;        /* temps en attente au debut du bloc ; part deja donnee a la machine pendant le bloc */
    bool mirror;                   /* le jeu utilise les copies de la RAM : voir guard_mask */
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

typedef struct { bool valid; uint8_t reg, slot; } Pend;

/* Cache de registres du bloc : r4-r7 (perdus a chaque appel C) et r13 (conserve). Une case contient un registre PS1, ou l'adresse SH4 prete a
 * l'emploi de la zone visee par un registre PS1. Les ecritures ne vont en memoire (gpr[]) qu'a la sortie du bloc, ou quand la case doit servir
 * a autre chose ; chaque sortie possible sait donc ce qui reste a ranger (copie de cet etat dans Stub). */
#define NSLOT 5u
#define TAG_PTR 64u
static const uint8_t HOST[NSLOT] = { 4u, 5u, 6u, 7u, 13u };
typedef struct { uint8_t tag[NSLOT]; uint8_t dirty; uint32_t lazy; } Rc;     /* tag : registre + 1, ou TAG_PTR + registre ; lazy : constantes connues pas encore rangees */

typedef struct { uint32_t at, val; uint8_t is32, uniq; } Lit;
/* sorties et cas rares, emis apres le chemin normal */
enum { S_BAIL, S_LOAD, S_STORE, S_PTR, S_PTR_SCRATCH, S_HIT, S_EXIT, S_LIMIT };
typedef struct {
    size_t at, resume, tramp;
    uint32_t pc, info, ins, mask, acc;
    uint32_t value[32];
    Rc rc;
    uint8_t kind, host, align, how;
    uint8_t br;                 /* branche en cours (abandon dans un delai) : voir E.br */
    bool taken_if_set;
    uint32_t br_ins, br_taken, br_next;
    uint16_t last;
} Stub;
enum { F_NONE, F_END, F_FALL, F_JUMP };
typedef struct { uint32_t pc, ins, taken, next; uint8_t kind, follow; bool commit; } Tr;

#define MAX_STUB 56u
#define MAX_LIT 400u
#define MAX_EXIT 10u
#define MAX_TR 44u
static struct {
    uint16_t *buf;
    size_t n, cap;
    bool fail, too_far, relong;
    unsigned nlit, lit0;
    size_t uniq_at[MAX_EXIT], exit_at[MAX_EXIT];
    uint32_t exit_link[MAX_EXIT];
    unsigned nexit;
    unsigned nstub;
    bool in_delay;
    Rc rc;
    uint8_t turn, locked, held; /* locked : cases utilisees par l'instruction en cours ; held : jusqu'a la fin de la branche */
    int32_t anchor[NSLOT];      /* cases adresse : adresse SH4 = zone(registre + anchor) ; valable de 0 a PTR_SPAN octets */
    uint8_t palign[NSLOT];
    uint32_t pmask[NSLOT];      /* ecritures prevues */
    uint32_t known, value[32];  /* registres dont la valeur est connue a la traduction */
    uint32_t written;   /* registres PS1 modifies depuis le debut du bloc */
    uint32_t scratchy;  /* registres qui visent sans doute la memoire rapide (voir hint_after) */
    uint32_t noptr;     /* registres de base qui ne visent pas la RAM */
    bool commit;        /* le chargement en cours peut etre ecrit tout de suite */
    bool fused;         /* l'instruction suivante est deja faite */
    bool fp_cleared;
    bool nshare;
    uint8_t br;         /* 0 : pas de branche ; 1 : cible constante ; 2 : test a refaire depuis les registres ; 3 : resultat du test dans r13 ; 4 : cible deja dans ctx */
    bool taken_if_set;
    uint32_t br_ins, br_taken, br_next;
    uint32_t pc0;
    unsigned ntr, cur;
    /* a partir d'ici : pas remis a zero a chaque bloc */
    Tr tr[MAX_TR];
    Lit lit[MAX_LIT];
    Stub stub[MAX_STUB];
} E;
#define PTR_SPAN 124
static uint8_t E_long[MAX_STUB];           /* sorties trop loin pour un branchement court (conserve d'un essai a l'autre) */
static bool E_far16;

static void em(unsigned op) { if (E.n >= E.cap) { E.fail = true; return; } E.buf[E.n++] = (uint16_t)op; }

static void em_lit32(unsigned reg, uint32_t v)
{
    if (E.nlit >= MAX_LIT) { E.fail = true; return; }
    E.lit[E.nlit++] = (Lit){ (uint32_t)E.n, v, 1u, 0u };
    em(OP_LITL(reg));
}
static void em_lit16(unsigned reg, int32_t v)
{
    if (E_far16) { em_lit32(reg, (uint32_t)v); return; }
    if (E.nlit >= MAX_LIT) { E.fail = true; return; }
    E.lit[E.nlit++] = (Lit){ (uint32_t)E.n, (uint32_t)v & 0xffffu, 0u, 0u };
    em(OP_LITW(reg));
}

static void em_lit32_uniq(unsigned reg, unsigned id)
{
    if (E.nlit >= MAX_LIT) { E.fail = true; return; }
    E.lit[E.nlit++] = (Lit){ (uint32_t)E.n, 0u, 1u, (uint8_t)(id + 1u) };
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

/* ajoute une petite constante (r2 : temporaire) */
static void em_addi(unsigned reg, int32_t v)
{
    if (v >= -128 && v <= 127) { if (v) em(OP_ADDI(reg, v)); }
    else if (v >= -256 && v <= 254) { em(OP_ADDI(reg, v / 2)); em(OP_ADDI(reg, v - v / 2)); }
    else { em_const(2, (uint32_t)v); em(OP_ADD(reg, 2)); }
}

/* Reserve une sortie prise si T vaut 0 (ok_if_t) ou 1. */
static unsigned em_stub(bool ok_if_t, unsigned kind)
{
    const unsigned i = E.nstub;
    Stub *s;
    if (i >= MAX_STUB) { E.fail = true; return MAX_STUB - 1u; }
    s = &E.stub[E.nstub++];
    s->kind = (uint8_t)kind; s->rc = E.rc; s->br = E.in_delay ? E.br : 0u; s->br_ins = E.br_ins; s->br_taken = E.br_taken; s->br_next = E.br_next; s->taken_if_set = E.taken_if_set;
    s->host = 0u; s->how = 0u; s->align = 0u; s->last = OP_NOP;
    if (E.rc.lazy) memcpy(s->value, E.value, sizeof s->value);
    if (E_long[i]) { em(ok_if_t ? OP_BT(1) : OP_BF(1)); s->at = E.n; em(OP_BRA(0)); em(OP_NOP); }
    else { s->at = E.n; em(ok_if_t ? OP_BF(0) : OP_BT(0)); }
    s->resume = E.n;
    return i;
}

/* registres PS1 */
static uint32_t reads_of(uint32_t ins);
static unsigned writes_of(uint32_t ins)
{
    const uint32_t op = ins >> 26, rt = (ins >> 16) & 31u, rd = (ins >> 11) & 31u, fn = ins & 63u;
    if (op == 0u) return (fn == 8u || fn == 0x11u || fn == 0x13u || (fn >= 0x18u && fn <= 0x1bu)) ? 0u : rd;
    if (op == 1u) return rt >= 16u ? 31u : 0u;
    if (op == 3u) return 31u;
    if ((op >= 8u && op <= 15u) || (op >= 0x20u && op <= 0x26u)) return rt;
    if (op == 0x12u && !(ins & 0x02000000u) && ((ins >> 21) & 31u) < 4u) return rt;
    if (op == 0x10u && ((ins >> 21) & 31u) == 0u) return rt;
    return 0u;
}

/* Dans combien d'instructions le registre sera-t-il relu ? 255 : pas dans ce bloc. */
static unsigned next_use(unsigned g)
{
    for (unsigned k = E.cur + 1u; k < E.ntr; ++k) {
        if ((reads_of(E.tr[k].ins) >> g) & 1u) return k - E.cur;
        if (writes_of(E.tr[k].ins) == g) return 255u;
    }
    return 255u;
}
static unsigned next_access(unsigned g)
{
    for (unsigned k = E.cur + 1u; k < E.ntr; ++k) {
        const uint32_t w = E.tr[k].ins, op = w >> 26;
        if (op >= 0x20u && ((w >> 21) & 31u) == g) return k - E.cur;
        if (writes_of(w) == g && !(op == 9u && ((w >> 21) & 31u) == g)) return 255u;
    }
    return 255u;
}

static void ld_memory(unsigned host, unsigned g)
{
    if (g == 0u) em(OP_MOVI(host, 0));
    else if (g < 16u) em(OP_LDL(host, 8, g));
    else em(OP_LDL(host, 9, g - 16u));
}
static unsigned st_op(unsigned g, unsigned host) { return g < 16u ? OP_STL(8, host, g) : OP_STL(9, host, g - 16u); }
static void st_memory(unsigned g, unsigned host) { em(st_op(g, host)); }

static void slot_free(unsigned i)
{
    if ((E.rc.dirty >> i) & 1u) { st_memory(E.rc.tag[i] - 1u, HOST[i]); E.rc.dirty &= (uint8_t)~(1u << i); }
    E.rc.tag[i] = 0u;
}

/* Avant un appel C : r4-r7 vont etre perdus. */
static void rc_clear(void) { for (unsigned i = 0u; i < 4u; ++i) slot_free(i); }

/* Range tout ce qui ne l'est pas encore, sans changer l'etat. r3 : temporaire. La derniere ecriture est rendue si hold (a mettre dans la case de
 * delai du saut qui suit). */
static unsigned em_flush(const Rc *rc, const uint32_t *value, bool hold)
{
    unsigned last = OP_NOP;
    for (unsigned g = 1u; g < 32u; ++g) if ((rc->lazy >> g) & 1u) {
        if (last != OP_NOP) em(last);
        em_const(3, value[g]); last = st_op(g, 3u);
        em(last); last = OP_NOP;
    }
    for (unsigned i = 0u; i < NSLOT; ++i) if ((rc->dirty >> i) & 1u) {
        if (last != OP_NOP) em(last);
        last = st_op(rc->tag[i] - 1u, HOST[i]);
    }
    if (hold) return last;
    if (last != OP_NOP) em(last);
    return OP_NOP;
}

static void rc_drop(unsigned g) { for (unsigned i = 0u; i < NSLOT; ++i) if (E.rc.tag[i] == g + 1u) { E.rc.tag[i] = 0u; E.rc.dirty &= (uint8_t)~(1u << i); } }
static void ptr_drop(unsigned g) { for (unsigned i = 0u; i < NSLOT; ++i) if (E.rc.tag[i] == TAG_PTR + g) E.rc.tag[i] = 0u; }

/* Une case libre ; sinon, celle dont le contenu servira le plus tard. */
static unsigned slot_alloc(bool keep)
{
    const unsigned busy = E.locked | E.held;
    unsigned best = NSLOT, score = 0u;
    if (keep && !((busy >> 4u) & 1u) && (E.rc.tag[4] == 0u || E.rc.tag[4] < TAG_PTR)) best = 4u;
    for (unsigned i = 0u; i < NSLOT && best == NSLOT; ++i) if (E.rc.tag[i] == 0u && !((busy >> i) & 1u)) best = i;
    if (best == NSLOT) for (unsigned i = 0u; i < NSLOT; ++i) {
        const unsigned t = E.rc.tag[i];
        unsigned s;
        if ((busy >> i) & 1u) continue;
        if (t >= TAG_PTR) { s = next_access(t - TAG_PTR); s = s == 255u ? 400u : s; }
        else { s = next_use(t - 1u); s = s == 255u ? 300u : s + 60u; if (!((E.rc.dirty >> i) & 1u)) s += 2u; }
        if (s >= score) { score = s; best = i; }
    }
    if (best == NSLOT) { E.fail = true; best = 0u; }
    slot_free(best);
    E.locked |= (uint8_t)(1u << best);
    return best;
}

static bool is_known(unsigned g) { return g == 0u || ((E.known >> g) & 1u) != 0u; }
static uint32_t known_value(unsigned g) { return g == 0u ? 0u : E.value[g]; }

/* Copie du registre PS1 g dans un registre SH4 donne. */
static void ldg(unsigned host, unsigned g)
{
    for (unsigned i = 0u; i < NSLOT; ++i) if (E.rc.tag[i] == g + 1u) { if (host != HOST[i]) em(OP_MOV(host, HOST[i])); return; }
    if (is_known(g) && (((E.rc.lazy >> g) & 1u) || known_value(g) + 128u < 256u)) em_const(host, known_value(g));
    else ld_memory(host, g);
}

/* Registre SH4 contenant le registre PS1 g (a ne pas modifier). */
static unsigned src(unsigned g)
{
    unsigned i;
    for (i = 0u; i < NSLOT; ++i) if (E.rc.tag[i] == g + 1u) { E.locked |= (uint8_t)(1u << i); return HOST[i]; }
    i = slot_alloc(false);
    ldg(HOST[i], g);
    E.rc.tag[i] = (uint8_t)(g + 1u);
    if ((E.rc.lazy >> g) & 1u) { E.rc.lazy &= ~(1u << g); E.rc.dirty |= (uint8_t)(1u << i); }
    return HOST[i];
}

/* Destination de l'instruction en cours : un registre SH4 neuf, ou celui de `from` s'il contient deja g (calcul sur place). */
static unsigned dst_new(unsigned g) { rc_drop(g); { const unsigned i = slot_alloc(false); E.rc.tag[i] = (uint8_t)(g + 1u); return HOST[i]; } }
static unsigned dst_from(unsigned g, unsigned from)
{
    unsigned h;
    for (unsigned i = 0u; i < NSLOT; ++i) if (HOST[i] == from) {
        const unsigned t = E.rc.tag[i];
        if (t == g + 1u) return from;
        if (t != 0u && t < TAG_PTR && !((E.held >> i) & 1u) && next_use(t - 1u) == 255u) {      /* la source ne sert plus : sa case change de registre */
            slot_free(i); rc_drop(g);
            E.rc.tag[i] = (uint8_t)(g + 1u);
            return from;
        }
    }
    h = dst_new(g);
    em(OP_MOV(h, from));
    return h;
}
static void changed(unsigned g) { E.written |= 1u << g; E.known &= ~(1u << g); E.rc.lazy &= ~(1u << g); }
/* host = case de g : elle est a jour, la memoire non */
static void put_keep(unsigned g, unsigned host) { for (unsigned i = 0u; i < NSLOT; ++i) if (HOST[i] == host) E.rc.dirty |= (uint8_t)(1u << i); changed(g); }
static void put(unsigned g, unsigned host) { put_keep(g, host); ptr_drop(g); }
/* host = temporaire */
static void stg(unsigned g, unsigned host)
{
    if (g == 0u) return;
    if (next_use(g) != 255u) { const unsigned d = dst_new(g); em(OP_MOV(d, host)); put(g, d); return; }
    rc_drop(g); ptr_drop(g); st_memory(g, host); changed(g);
}
static void put_const(unsigned g, uint32_t v)
{
    rc_drop(g); ptr_drop(g);
    E.written |= 1u << g;
    E.known |= 1u << g; E.rc.lazy |= 1u << g; E.value[g] = v;
}

/* Garde : apres un test positionnant T. ok_if_t : T=1 signifie "tout va bien". Sinon on saute vers un stub d'abandon. */
static uint32_t bail_info(uint32_t ndone, uint32_t cyc, const Pend *p)
{
    return cyc | (ndone << 12) | ((p->valid ? (uint32_t)p->reg : 0u) << 20) | ((p->valid ? (uint32_t)p->slot : 0u) << 28) | (E.in_delay ? 0x20000000u : 0u);
}
static unsigned em_guard(bool ok_if_t, uint32_t pc, uint32_t ndone, uint32_t cyc, const Pend *p)
{
    const unsigned i = em_stub(ok_if_t, S_BAIL);
    E.stub[i].pc = pc;
    E.stub[i].info = bail_info(ndone, cyc, p);
    return i;
}

/* ------------------------------------------------------------------------------------------------ */
/* Classification                                                                                      */

typedef enum { K_UNSUP, K_ALU, K_ALU_TRAP, K_LOAD, K_STORE, K_BRANCH, K_GTE, K_UNALIGNED, K_COP0 } Kind;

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
    case 0x10:                                                    /* COP0 : etat, cause, retour d'interruption */
        if (!J.m->lite) return K_UNSUP;
        if (ins == 0x42000010u) return K_COP0;                    /* RFE */
        if (ins & 0x7ffu) return K_UNSUP;
        { const uint32_t sub = (ins >> 21) & 31u, rd = (ins >> 11) & 31u; return (sub == 0u && rd >= 12u && rd <= 14u) || (sub == 4u && rd == 12u) ? K_COP0 : K_UNSUP; }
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
    if (n != 1u && n != 2u && n != 4u && n != 8u && n != 16u && n != 3u && n != 9u && n != 10u && n != 17u && n != 18u && n != 24u) {
        /* plus court avec un decalage par registre */
        em(OP_MOVI(2, left ? (int)n : -(int)n));
        em(OP_SHLD(r, 2));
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
#define OP_LDW_AT(n, m) (0x6001u | R_(n) << 8 | R_(m) << 4)
#define OP_LDB_AT(n, m) (0x6000u | R_(n) << 8 | R_(m) << 4)
#define OP_STW_AT(n, m) (0x2001u | R_(n) << 8 | R_(m) << 4)
#define OP_STB_AT(n, m) (0x2000u | R_(n) << 8 | R_(m) << 4)
#define OP_SHAR(n)      (0x4021u | R_(n) << 8)
#define OP_EXTSB(n, m)  (0x600eu | R_(n) << 8 | R_(m) << 4)
#define OP_LDL_AT(n, m) (0x6002u | R_(n) << 8 | R_(m) << 4)    /* mov.l @Rm,Rn */

/* HI et LO suivent gpr[] dans PsxCpu : acces par r9 (= &gpr[16]) + r0 */
#define OFF_HI ((int)(offsetof(PsxCpu, hi) - offsetof(PsxCpu, gpr)) - 64)
#define OFF_LO ((int)(offsetof(PsxCpu, lo) - offsetof(PsxCpu, gpr)) - 64)
_Static_assert(OFF_HI >= 0 && OFF_HI <= 124 && OFF_LO >= 0 && OFF_LO <= 124, "HI/LO trop loin de gpr[]");

/* Appel d'une fonction C (arguments deja en r4.. ; resultat en r0). r8-r11 sont preserves par la convention d'appel. */
static bool s_is(unsigned host, unsigned g) { for (unsigned i = 0u; i < NSLOT; ++i) if (HOST[i] == host) return E.rc.tag[i] == g + 1u; return false; }

static void em_call(const void *fn)
{
    em_lit32(3, (uint32_t)(uintptr_t)fn);
    em(0x430bu); em(OP_NOP);                              /* jsr @r3 (pr est range par le prologue ; l'appelant a deja vide r4-r7) */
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
static uint32_t h_cause(void) { psx_machine_refresh_interrupts(J.m); return J.m->cop0_cause; }
static bool idle_wanted, flush_wanted;
/* l'etat a change : verifier les interruptions des la fin du bloc */
static void h_status(uint32_t v) { J.m->cop0_status = v; flush_wanted = true; J.ctx.lim = 0u; }
static void h_rfe(void) { h_status((J.m->cop0_status & ~15u) | ((J.m->cop0_status >> 2) & 15u)); }
static uint32_t h_gte_rd(uint32_t i) { uint32_t v = 0u; (void)psx_gte_read_data(&J.m->gte, (uint8_t)i, &v); return v; }
static void h_gte_wd(uint32_t i, uint32_t v) { (void)psx_gte_write_data(&J.m->gte, (uint8_t)i, v); }
static void h_gte_wc(uint32_t i, uint32_t v) { (void)psx_gte_write_control(&J.m->gte, (uint8_t)i, v); }

/* registres de donnees du GTE sans traitement particulier (voir psx_gte_read_data / psx_gte_write_data) */
static bool gte_plain(unsigned i) { return i == 0u || i == 2u || i == 4u || i == 6u || (i >= 12u && i <= 14u) || (i >= 20u && i <= 27u); }
static bool gte_signed_reg(unsigned i) { return i == 1u || i == 3u || i == 5u || (i >= 8u && i <= 11u); }
static bool gte_unsigned_reg(unsigned i) { return i == 7u || (i >= 16u && i <= 19u); }
/* i : 0-31 registre de donnees, 32-63 registre de controle */
static bool gte_ctl_signed(unsigned i) { return i == 27u || i == 29u || i == 30u; }
static unsigned em_gte_read(unsigned i, unsigned g)       /* -> case du registre g, ou r1 si g = 0 */
{
    unsigned h = 1u;
    if (i == 15u) i = 14u;
    if (i >= 32u || gte_plain(i) || i == 14u || i == 31u || gte_signed_reg(i) || gte_unsigned_reg(i)) {
        const bool sx = i >= 32u ? gte_ctl_signed(i - 32u) : gte_signed_reg(i), zx = i >= 32u ? i == 58u : gte_unsigned_reg(i);
        if (g) h = dst_new(g);
        em_lit32(2, (uint32_t)(uintptr_t)(i >= 32u ? &J.m->gte.control[i - 32u] : &J.m->gte.data[i])); em(OP_LDL_AT(h, 2));
        if (sx) em(OP_EXTSW(h, h)); else if (zx) em(OP_EXTUW(h, h));
        return h;
    }
    rc_clear();
    em(OP_MOVI(4, (int)i)); em_call((const void *)h_gte_rd);
    if (g) h = dst_new(g);
    em(OP_MOV(h, 0));
    return h;
}
static void em_gte_write(unsigned i, unsigned v)          /* v : registre SH4 (non modifie) */
{
    if (i >= 32u ? i != 63u : (gte_plain(i) || gte_signed_reg(i) || gte_unsigned_reg(i))) {
        const bool sx = i >= 32u ? gte_ctl_signed(i - 32u) : gte_signed_reg(i), zx = i >= 32u ? i == 58u : gte_unsigned_reg(i);
        if (sx) em(OP_EXTSW(1, v)); else if (zx) em(OP_EXTUW(1, v));
        em_lit32(2, (uint32_t)(uintptr_t)(i >= 32u ? &J.m->gte.control[i - 32u] : &J.m->gte.data[i])); em(OP_STL_AT(2, sx || zx ? 1u : v));
        if (i >= 32u && (i < 40u || (i >= 56u && i < 61u)) && !E.fp_cleared) {          /* matrice ou projection : a recharger dans le FPU */
            em_lit32(2, (uint32_t)(uintptr_t)&J.m->gte.fp_state); em(OP_MOVI(0, 0)); em(OP_STB_AT(2, 0));
            E.fp_cleared = true;
        }
        return;
    }
    em(OP_MOV(1, v));
    rc_clear();
    em(OP_MOV(5, 1)); em(OP_MOVI(4, (int)(i & 31u))); em_call(i >= 32u ? (const void *)h_gte_wc : (const void *)h_gte_wd);
}

/* Acces hors RAM faits sans quitter le bloc (mode allege) : scratchpad, ROM du BIOS et registres qui changent lentement.
 * Retourne 0 si le chemin general doit s'en charger. */
typedef struct { uint32_t pc, val; uint32_t gpr[32]; uint8_t other; bool valid, copied; } IdleState;
static IdleState idle_io;
static bool idle_same(IdleState *s, const PsxCpu *c, uint32_t pc, uint32_t val);
static bool jit_is_clean(const PsxMachine *m);

static inline bool slow_register(uint32_t ph)
{
    return (ph >= 0x1f801100u && ph < 0x1f801130u) || ph == 0x1f801814u || (ph >= 0x1f801070u && ph < 0x1f801078u) || ph == 0x1f801044u ||
           ph == 0x1f80104au || (ph >= 0x1f801c00u && ph < 0x1f801e00u) || (ph >= 0x1f801080u && ph < 0x1f801100u);
}

void dreampsx_h_code_hit(uint32_t offset);
#ifdef JIT_DEBUG_COST
uint32_t J_hits;
#define J_HIT_COUNT J_hits++
#else
#define J_HIT_COUNT ((void)0)
#endif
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
    if (ph - 0x1f801000u < 0x2000u) {
        /* autre registre : mettre d'abord la machine a l'heure (le cumul des blocs est dans ctx->acc), puis ecrire comme le dispatcher */
        const uint32_t now = J.base + (J.ctx.acc >> ACC_SHIFT);
        bool ok;
        if (m->defer_advance || !jit_is_clean(m)) return 0u;
        if (now > J.flushed) { const uint32_t d = now - J.flushed; J.flushed = now; if (!psx_machine_advance_system_cycles(m, d)) return 0u; if (!jit_is_clean(m)) { J.ctx.lim = 0u; return 0u; } }
        ok = mask == 0u ? psx_bus_write8(&m->bus, ea, (uint8_t)v) : mask == 1u ? psx_bus_write16(&m->bus, ea, (uint16_t)v) : psx_bus_cpu_write32(&m->bus, ea, v);
        if (!ok) return 0u;
        J.st.mmio_fast++;
        idle_io.valid = false;
        if (!jit_is_clean(m)) J.ctx.lim = 0u;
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
    if (psx_memory_is_code(&J.m->memory, offset)) { psx_memory_code_written(&J.m->memory, offset & ~3u, offset | 3u); J.ctx.lim = 0u; }
}

/* Idem pour un groupe d'ecritures : bit i de mask = octet (how = 1) ou mot (how = 4) numero i a partir de l'adresse SH4 at.
 * how & 0x80 : at est une adresse PS1. */
void __attribute__((used)) dreampsx_h_code_range(uint32_t at, uint32_t mask, uint32_t how)
{
    const uint32_t step = how & 7u, off = ((how & 0x80u) ? at : at - (uint32_t)(uintptr_t)J.m->memory.ram) & (PSX_RAM_SIZE - 1u);
    J_HIT_COUNT;
    for (uint32_t i = 0u; mask; ++i, mask >>= 1) if ((mask & 1u) && off + i * step < PSX_RAM_SIZE) dreampsx_h_code_hit(off + i * step);
}

/* Lectures et ecritures hors de la RAM : la memoire rapide (scratchpad) est traitee ici en quelques instructions, le reste va a l'aide C.
 * r0 = adresse, r2 = instruction, r1 = valeur a ecrire, r11 = ctx ; retour r0 = 1 (valeur lue dans r1). r4-r7 sont preserves. */
#define ASM_STR2(x) #x
#define ASM_STR(x) ASM_STR2(x)
#define ASM_SYM(n) ASM_STR(__USER_LABEL_PREFIX__) #n
#define ACCESS_TEST(slow, align) "\n\t.align 5\n" align "\tmov.l 91f,r3\n\txor r0,r3\n\tshlr8 r3\n\tshlr2 r3\n\ttst r3,r3\n\tbf " slow "\n\tmov.l @(52,r11),r3\n"
#define ALIGN4 "\ttst #3,r0\n\tbf 90f\n"
#define ALIGN2 "\ttst #1,r0\n\tbf 90f\n"
/* (memoire rapide attendue a tort : la RAM est lue ici aussi, meme methode que em_strip) */
#define ASM_STRIP "\tmov.l 94f,r3\n\tand r3,r0\n"            /* adresses 0xa0xxxxxx (sans cache sur PS1) et miroirs compris */
#define ASM_STRIP_LIT "94:\t.long 0x001fffff\n"
#define ACCESS_LOAD(name, op, ext, align, mask) \
    ACCESS_TEST("90f", ASM_SYM(name) ":\n" align) "\t" op " @(r0,r3),r1\n\t" ext "\n\trts\n\tmov #1,r0\n90:\tmov.l 92f,r3\n\ttst r0,r3\n\tbf 93f\n" ASM_STRIP "\t" op " @(r0,r10),r1\n\t" ext "\n\trts\n\tmov #1,r0\n93:\tbra 99f\n\tnop\n\t.align 2\n91:\t.long 0x1f800000\n92:\t.long " mask "\n" ASM_STRIP_LIT
#define ACCESS_STORE(name, op, align) \
    ACCESS_TEST("90f", ASM_SYM(name) ":\n" align) "\t" op " r1,@(r0,r3)\n\trts\n\tmov #1,r0\n90:\tbra 98f\n\tnop\n\t.align 2\n91:\t.long 0x1f800000\n"
#define SAVE47 "\tmov.l r4,@-r15\n\tmov.l r5,@-r15\n\tmov.l r6,@-r15\n\tmov.l r7,@-r15\n\tsts.l pr,@-r15\n"
#define LOAD47 "\tlds.l @r15+,pr\n\tmov.l @r15+,r7\n\tmov.l @r15+,r6\n\tmov.l @r15+,r5\n\trts\n\tmov.l @r15+,r4\n"
__asm__("\t.text\n"
    ACCESS_LOAD(dreampsx_lw, "mov.l", "nop", ALIGN4, "0x5f800003") ACCESS_LOAD(dreampsx_lh, "mov.w", "nop", ALIGN2, "0x5f800001") ACCESS_LOAD(dreampsx_lhu, "mov.w", "extu.w r1,r1", ALIGN2, "0x5f800001")
    ACCESS_LOAD(dreampsx_lb, "mov.b", "nop", "", "0x5f800000") ACCESS_LOAD(dreampsx_lbu, "mov.b", "extu.b r1,r1", "", "0x5f800000")
    "\t.align 2\n99:\n" SAVE47 "\tsts pr,r6\n\tmov r0,r4\n\tmov.l 97f,r1\n\tjsr @r1\n\tmov r2,r5\n\tmov.l @(48,r11),r1\n" LOAD47 "\t.align 2\n97:\t.long " ASM_SYM(dreampsx_h_load) "\n"
    ACCESS_STORE(dreampsx_sw, "mov.l", ALIGN4) ACCESS_STORE(dreampsx_sh, "mov.w", ALIGN2) ACCESS_STORE(dreampsx_sb, "mov.b", "")
    "\t.align 2\n98:\n" SAVE47 "\tmov.l r14,@(36,r11)\n\tmov r1,r6\n\tmov r0,r4\n\tmov.l 97f,r1\n\tjsr @r1\n\tmov r2,r5\n" LOAD47 "\t.align 2\n97:\t.long " ASM_SYM(dreampsx_h_store) "\n"
    "\t.align 2\n" ASM_SYM(dreampsx_code_hit) ":\n" SAVE47 "\tmov r0,r6\n\tmov.l 97f,r0\n\tmov r2,r5\n\tjsr @r0\n\tmov r1,r4\n" LOAD47 "\t.align 2\n97:\t.long " ASM_SYM(dreampsx_h_code_range) "\n");
extern char dreampsx_code_hit[];

/* Fin de bloc par un saut dont la cible n'est connue qu'a l'execution : on la cherche dans la table des cibles recentes ; sinon (ou budget de
 * temps epuise), retour au dispatcher. dreampsx_jr_load : idem avec un chargement en attente (r6 = valeur, r7 = registre). r14 = cumul. */
#define JR_RETURN "\tmov.l r14,@(36,r11)\n\tmov #0,r0\n\tlds.l @r15+,pr\n\tmov.l @r15+,r14\n\tmov.l @r15+,r13\n\tmov.l @r15+,r12\n\tmov.l @r15+,r11\n\tmov.l @r15+,r10\n\tmov.l @r15+,r9\n\trts\n\tmov.l @r15+,r8\n"
#define JR_PROBE(table, key) \
    "\tmov.l @(32,r11),r2\n\tcmp/hs r2,r14\n\tbt 90f\n\tmov.l @r11,r0\n\tmov.w 91f,r2\n\tmov r0,r1\n\tshlr8 r1\n\tshlr2 r1\n\txor r0,r1\n\tshll r1\n\tand r2,r1\n" key \
    "\tmov.l @(" table ",r11),r3\n\tadd r3,r1\n\tmov.l @r1,r2\n\tcmp/eq r2,r0\n\tbf 90f\n\tmov.l @(4,r1),r0\n\tjmp @r0\n\tnop\n"
__asm__("\t.text\n\t.align 5\n"
    ASM_SYM(dreampsx_jr) ":\n" JR_PROBE("56", "") "90:\n" JR_RETURN "91:\t.word 0x7ff8\n\t.align 5\n"
    ASM_SYM(dreampsx_jr_load) ":\n\tmov.l r6,@(20,r11)\n" JR_PROBE("60", "\tmov #21,r2\n\tmov r7,r3\n\tshld r2,r3\n\txor r3,r0\n")
    "90:\tmov.l r7,@(44,r11)\n" JR_RETURN "91:\t.word 0x7ff8\n\t.align 2\n");
/* Bloc perime (son code a ete reecrit) : r0 = adresse PS1, r7 = registre du chargement en attente ou 0. Retour au dispatcher. */
__asm__("\t.text\n\t.align 5\n" ASM_SYM(dreampsx_stale) ":\n\tmov.l r7,@(44,r11)\n" JR_RETURN);
extern char dreampsx_stale[];
extern char dreampsx_jr[], dreampsx_jr_load[];
_Static_assert(JR_SLOTS == 4096u && sizeof(JrSlot) == 8u && offsetof(JitCtx, slot) == 20u && offsetof(JitCtx, lim) == 32u && offsetof(JitCtx, acc) == 36u &&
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

/* Bits qui doivent etre nuls dans une adresse de RAM. La PS1 repete ses 2 Mio quatre fois ; la plupart des jeux n'utilisent que la premiere copie.
 * Tomb Raider met sa pile dans la derniere (0x807fxxxx) : les copies sont alors acceptees partout, contre une instruction de plus. */
static uint32_t guard_mask(void) { return J.mirror ? 0x5f800000u : 0x7fe00000u; }

static bool lite_alu(void) { return J.m->lite; }

static void em_alu(uint32_t ins, uint32_t pc, uint32_t ndone, uint32_t cyc, const Pend *pend)
{
    const uint32_t op = ins >> 26, rs = (ins >> 21) & 31u, rt = (ins >> 16) & 31u, rd = (ins >> 11) & 31u;
    const uint32_t sh = (ins >> 6) & 31u, fn = ins & 63u;
    const int32_t simm = (int16_t)ins;
    const uint32_t uimm = ins & 0xffffu;

    if (E.fused) { E.fused = false; return; }
    if (op == 0u) {
        switch (fn) {
        case 0x00: case 0x02: case 0x03:                                 /* SLL SRL SRA */
            if (rd == 0u) return;
            if (is_known(rt)) { const uint32_t v = known_value(rt); put_const(rd, fn == 0u ? v << sh : fn == 2u ? v >> sh : (uint32_t)((int32_t)v >> sh)); return; }
            if (fn == 0u && (sh == 16u || sh == 24u) && !E.in_delay && !pend->valid && E.cur + 1u < E.ntr) {
                /* sll d,s,16 ; sra|srl d,d,16 : extension de signe ou de zero */
                const uint32_t nx = E.tr[E.cur + 1u].ins, nf = nx & 63u;
                if ((nx >> 26) == 0u && (nf == 2u || nf == 3u) && ((nx >> 16) & 31u) == rd && ((nx >> 11) & 31u) == rd && ((nx >> 6) & 31u) == sh) {
                    const unsigned a = src(rt);
                    unsigned d = a;
                    if (rt != rd) d = dst_new(rd);
                    em(sh == 16u ? (nf == 2u ? OP_EXTUW(d, a) : OP_EXTSW(d, a)) : (nf == 2u ? OP_EXTUB(d, a) : OP_EXTSB(d, a)));
                    put(rd, d);
                    E.fused = true;
                    return;
                }
            }
            {
                const unsigned d = dst_from(rd, src(rt));
                if (fn == 0x03u) { if (sh == 1u) em(OP_SHAR(d)); else if (sh) { em(OP_MOVI(2, -(int)sh)); em(OP_SHAD(d, 2)); } }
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
            /* mode allege : aucun jeu ne compte sur l'exception de depassement */
            if ((fn == 0x20u || fn == 0x22u) && !lite_alu()) {
                ldg(1, rs); ldg(2, rt); em_addsub_checked(fn == 0x22u); em_guard(true, pc, ndone, cyc, pend);
                if (rd) stg(rd, 1);
                return;
            }
            {
                const bool sub = fn >= 0x22u;
                unsigned a, b, d;
                if (rd == 0u) return;
                if (is_known(rs) && is_known(rt)) { put_const(rd, sub ? known_value(rs) - known_value(rt) : known_value(rs) + known_value(rt)); return; }
                if (rt == 0u || (rs == 0u && !sub)) { const unsigned s = rt == 0u ? rs : rt; if (s != rd) put(rd, dst_from(rd, src(s))); return; }      /* copie */
                a = src(rs); b = src(rt);
                if (!sub && rd == rt) { const unsigned t = a; a = b; b = t; }
                if (sub && rd == rt && rs != rt) { em(OP_NEG(b, b)); em(OP_ADD(b, a)); put(rd, b); return; }
                d = dst_from(rd, a);
                em(sub ? OP_SUB(d, b) : OP_ADD(d, b));
                put(rd, d); return;
            }
        case 0x24: case 0x25: case 0x26: case 0x27:
            if (rd == 0u) return;
            if (is_known(rs) && is_known(rt)) {
                const uint32_t x = known_value(rs), y = known_value(rt);
                put_const(rd, fn == 0x24u ? x & y : fn == 0x25u ? x | y : fn == 0x26u ? x ^ y : ~(x | y)); return;
            }
            if (fn == 0x24u && (rs == 0u || rt == 0u)) { put_const(rd, 0u); return; }
            {
                unsigned a, b = 0u, d;
                const bool copy = fn != 0x24u && (rs == 0u || rt == 0u);
                if (copy) { const unsigned s = rs == 0u ? rt : rs; if (s == rd && fn != 0x27u) return; a = src(s); }
                else { a = src(rs); b = src(rt); if (rd == rt) { const unsigned t = a; a = b; b = t; } }
                if (copy && fn == 0x27u) { d = s_is(a, rd) ? a : dst_new(rd); em(OP_NOT(d, a)); put(rd, d); return; }
                d = dst_from(rd, a);
                if (!copy) em(fn == 0x24u ? OP_AND(d, b) : (fn == 0x25u || fn == 0x27u) ? OP_OR(d, b) : OP_XOR(d, b));
                if (fn == 0x27u) em(OP_NOT(d, d));
                put(rd, d); return;
            }
        case 0x2a: case 0x2b:                                            /* SLT SLTU : rs < rt  <=>  rt > rs */
            if (rd == 0u) return;
            {
                const unsigned a = src(rs), b = src(rt);
                unsigned d;
                em(fn == 0x2au ? OP_CMPGT(b, a) : OP_CMPHI(b, a));
                d = dst_new(rd); em(OP_MOVT(d));
                put(rd, d); return;
            }
        case 0x10: case 0x12:                                            /* MFHI MFLO */
            if (rd == 0u) return;
            em(OP_MOVI(0, fn == 0x10u ? OFF_HI : OFF_LO)); { const unsigned d = dst_new(rd); em(OP_LDL_R0(d, 9)); put(rd, d); } return;
        case 0x11: case 0x13:                                            /* MTHI MTLO */
            { const unsigned a = src(rs); em(OP_MOVI(0, fn == 0x11u ? OFF_HI : OFF_LO)); em(OP_STL_R0(9, a)); } return;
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
        if (!lite_alu()) {
            ldg(1, rs); em_const(2, (uint32_t)simm); em_addsub_checked(false); em_guard(true, pc, ndone, cyc, pend);
            if (rt) stg(rt, 1);
            return;
        }
        /* fallthrough */
    case 0x09:                                                           /* ADDIU */
        if (rt == 0u) return;
        if (is_known(rs)) { put_const(rt, known_value(rs) + (uint32_t)simm); return; }
        {
            const unsigned a = src(rs);
            if (rt == rs) {                                              /* l'adresse deja preparee reste valable, vue du nouveau registre */
                em_addi(a, simm); put_keep(rt, a);
                for (unsigned i = 0u; i < NSLOT; ++i) if (E.rc.tag[i] == TAG_PTR + rs) E.anchor[i] -= simm;
                return;
            }
            { const unsigned d = dst_from(rt, a); em_addi(d, simm); put(rt, d); }
            return;
        }
    case 0x0a: case 0x0b:                                                /* SLTI SLTIU : rs < imm <=> imm > rs */
        if (rt == 0u) return;
        {
            const unsigned a = src(rs);
            unsigned d;
            if (op == 0x0au && simm == 0) { em(OP_CMPPZ(a)); d = dst_new(rt); em(OP_MOVT(d)); em(OP_MOVI(2, 1)); em(OP_XOR(d, 2)); put(rt, d); return; }
            em_const(2, (uint32_t)simm);
            em(op == 0x0au ? OP_CMPGT(2, a) : OP_CMPHI(2, a));
            d = dst_new(rt); em(OP_MOVT(d));
            put(rt, d); return;
        }
    case 0x0c: case 0x0d: case 0x0e:                                     /* ANDI ORI XORI */
        if (rt == 0u) return;
        if (is_known(rs)) { const uint32_t v = known_value(rs); put_const(rt, op == 0x0cu ? v & uimm : op == 0x0du ? v | uimm : v ^ uimm); return; }
        {
            const unsigned a = src(rs);
            unsigned d;
            if (op == 0x0cu && (uimm == 0xffu || uimm == 0xffffu)) {
                d = rs == rt ? a : dst_new(rt);
                em(uimm == 0xffu ? OP_EXTUB(d, a) : OP_EXTUW(d, a));
                put(rt, d); return;
            }
            if (op == 0x0cu && rs != rt) { em_const(2, uimm); d = dst_from(rt, a); em(OP_AND(d, 2)); put(rt, d); return; }
            d = dst_from(rt, a);
            if (uimm) { em_const(2, uimm); em(op == 0x0cu ? OP_AND(d, 2) : op == 0x0du ? OP_OR(d, 2) : OP_XOR(d, 2)); }
            else if (op == 0x0cu) em(OP_MOVI(d, 0));
            put(rt, d); return;
        }
    case 0x0f:                                                           /* LUI */
        if (rt == 0u) return;
        put_const(rt, uimm << 16); return;
    default: return;
    }
}

/* ------------------------------------------------------------------------------------------------ */
/* Acces memoire                                                                                       */

static unsigned size_of(uint32_t op)      /* octets, 0 : pas un acces simple */
{
    switch (op) {
    case 0x20u: case 0x24u: case 0x28u: return 1u;
    case 0x21u: case 0x25u: case 0x29u: return 2u;
    case 0x23u: case 0x2bu: case 0x32u: case 0x3au: return 4u;
    default: return 0u;
    }
}
static bool is_store(uint32_t op) { return op == 0x28u || op == 0x29u || op == 0x2bu || op == 0x3au; }

/* r0 = adresse PS1 (deja verifiee) -> indice utilisable avec r10 */
static void em_strip(void)
{
    if (J.mirror) { em_lit32(3, PSX_RAM_SIZE - 1u); em(OP_AND(0, 3)); return; }
#ifndef DREAMPSX_KOS
    em_lit32(3, 0x1fffffffu); em(OP_AND(0, 3));     /* sur Dreamcast r10 = RAM - 0x80000000 : 0x80xxxxxx et 0x00xxxxxx tombent tous deux sur la RAM (P1 ou P0) */
#endif
}

/* r0 = adresse PS1 : y a-t-il du code traduit dans les environs ? */
static unsigned em_code_check(void)
{
    em(OP_SHLR8(0)); em(OP_EXTUW(0, 0));
    em_lit32(3, (uint32_t)(uintptr_t)J.near);
    em(OP_LDB_R0(3, 3)); em(OP_TST(3, 3));
    return em_stub(true, S_HIT);
}

/* Quels registres visent la memoire rapide ? Le bloc est traduit juste avant sa premiere execution : les registres d'entree le disent, et l'indice
 * se transmet aux adresses calculees a partir d'eux (tableau + indice). Une erreur ne coute que du temps : le controle reste fait. */
static bool near_scratch(uint32_t v) { return v - (PSX_SCRATCH_BASE - 0x1000u) < 0x2000u; }
static void hint_init(void) { for (unsigned g = 1u; g < 32u; ++g) if (near_scratch(J.m->cpu.gpr[g])) E.scratchy |= 1u << g; }
static void hint_after(uint32_t ins)
{
    const unsigned w = writes_of(ins);
    const uint32_t op = ins >> 26, fn = ins & 63u, rs = (ins >> 21) & 31u, rt = (ins >> 16) & 31u;
    bool h = false;
    if (w == 0u) return;
    if (is_known(w)) h = near_scratch(known_value(w));
    else if (op == 8u || op == 9u) h = (E.scratchy >> rs) & 1u;
    else if (op == 0u && (fn == 0x20u || fn == 0x21u || fn == 0x25u)) h = ((E.scratchy >> rs) | (E.scratchy >> rt)) & 1u;
    if (h) E.scratchy |= 1u << w; else E.scratchy &= ~(1u << w);
}
/* adresse effective probable dans la memoire rapide ? */
static bool likely_scratch(uint32_t rs, int32_t simm)
{
    if ((E.written >> rs) & 1u) return (E.scratchy >> rs) & 1u;
    return J.m->cpu.gpr[rs] + (uint32_t)simm - PSX_SCRATCH_BASE < PSX_SCRATCH_SIZE;
}

/* Adresse SH4 prete a l'emploi pour l'acces en cours (registre de base rs) : numero de case, ou NSLOT s'il faut un acces isole.
 * Regarde les acces suivants par le meme registre : un seul controle pour tous. */
static unsigned ptr_for(uint32_t ins, uint32_t pc, uint32_t ndone, uint32_t cyc, const Pend *pend)
{
    const uint32_t rs = (ins >> 21) & 31u;
    const int32_t first = (int16_t)ins;
    int32_t lo = first, hi = first + (int32_t)size_of(ins >> 26) - 1, shift = 0, anchor, phase = -1;
    unsigned count = 0u, align = 0u;
    uint32_t mask = 0u;
    bool stores = false, bytes;
    if (!J.m->lite || E.nshare || ((E.noptr >> rs) & 1u)) return NSLOT;
    for (unsigned i = 0u; i < NSLOT; ++i) if (E.rc.tag[i] == TAG_PTR + rs) {
        const int32_t d = first - E.anchor[i];
        const uint32_t sz = size_of(ins >> 26);
        if (d < 0 || d + (int32_t)sz > PTR_SPAN || ((uint32_t)d & (sz - 1u)) != 0u || (E.palign[i] & (sz - 1u)) != sz - 1u) return NSLOT;
        /* une ecriture doit avoir ete prevue dans le controle « y a-t-il du code ici ? » */
        if (is_store(ins >> 26) && rs != 29u && (E.palign[i] == 3u ? !((E.pmask[i] >> (d >> 2)) & 1u) : d > 31 || !((E.pmask[i] >> d) & 1u))) return NSLOT;
        E.locked |= (uint8_t)(1u << i);
        return i;
    }
    {
        const uint32_t now = J.m->cpu.gpr[rs] + (uint32_t)first, ph = now & 0x1fffffffu;
        if (!((E.written >> rs) & 1u) && !((now & guard_mask()) == 0u) && !(ph - PSX_SCRATCH_BASE < PSX_SCRATCH_SIZE)) { E.noptr |= 1u << rs; return NSLOT; }
    }
    /* deux passages : 1) fenetre et alignement 2) mots ecrits */
    for (unsigned pass = 0u; pass < 2u; ++pass) {
        shift = 0;
        if (pass == 1u) {
            if (count < 2u) return NSLOT;
            anchor = lo;
            if (align == 3u) anchor -= (lo - phase) & 3; else if (align == 1u) anchor -= (lo - phase) & 1;
            lo = anchor;
        }
        for (unsigned k = E.cur; k < E.ntr; ++k) {
            const uint32_t w = E.tr[k].ins, op = w >> 26, sz = size_of(op);
            if (sz && ((w >> 21) & 31u) == rs) {
                const int32_t o = (int32_t)(int16_t)w + shift, l = o < lo ? o : lo, h = o + (int32_t)sz - 1 > hi ? o + (int32_t)sz - 1 : hi;
                const int32_t span = align == 3u || (sz == 4u) ? PTR_SPAN - 4 : 28;
                if (pass == 0u) {
                    if (h - l <= span && (sz == 1u || phase < 0 || ((o - phase) & (int32_t)((sz < align + 1u ? sz : align + 1u) - 1u)) == 0)) {
                        lo = l; hi = h; count++;
                        if (sz - 1u > align || phase < 0) { if (sz > 1u) { align = sz - 1u; phase = o & 3; } }
                        if (is_store(op)) stores = true;
                    }
                } else if (is_store(op) && o >= lo && o + (int32_t)sz <= lo + PTR_SPAN && (align & (sz - 1u)) == sz - 1u && (((o - lo) & (int32_t)(sz - 1u)) == 0)) {
                    if (align == 3u) mask |= 1u << ((o - lo) >> 2); else for (unsigned b = 0u; b < sz; ++b) if (o - lo + (int32_t)b < 32) mask |= 1u << (o - lo + (int32_t)b);
                }
            }
            if (op == 9u && ((w >> 21) & 31u) == rs && ((w >> 16) & 31u) == rs) { shift += (int16_t)w; continue; }
            if (op == 8u && ((w >> 21) & 31u) == rs && ((w >> 16) & 31u) == rs) { shift += (int16_t)w; continue; }
            if (writes_of(w) == rs) break;
        }
    }
    bytes = align != 3u;
    {
        const bool scratch = likely_scratch(rs, lo);
        const unsigned i = slot_alloc(true), p = HOST[i];
        unsigned st;
        ldg(0, rs); em_addi(0, lo);
        if (scratch) {
            em_lit32(3, PSX_SCRATCH_BASE); em(OP_XOR(3, 0));
            em_lit32(2, ~(PSX_SCRATCH_SIZE - 1u) | align); em(OP_TST(2, 3));
            st = em_stub(true, S_PTR_SCRATCH);
            em(OP_LDL(p, 11, 13)); em(OP_ADD(p, 0));
        } else {
            if (align == 3u) em(OP_TST(12, 0)); else { em_lit32(2, guard_mask() | align); em(OP_TST(2, 0)); }
            st = em_stub(true, S_PTR);
            em_strip();
            em(OP_MOV(p, 0)); em(OP_ADD(p, 10));
            if (stores && rs != 29u) { const unsigned h = em_code_check(); E.stub[h].host = (uint8_t)p; E.stub[h].mask = mask; E.stub[h].how = bytes ? 1u : 4u; }
        }
        E.stub[st].pc = pc; E.stub[st].info = bail_info(ndone, cyc, pend); E.stub[st].host = (uint8_t)p; E.stub[st].align = (uint8_t)align;
        E.stub[st].mask = stores && rs != 29u ? mask : 0u; E.stub[st].how = bytes ? 1u : 4u;
        E.stub[st].resume = E.n;
        E.rc.tag[i] = (uint8_t)(TAG_PTR + rs); E.anchor[i] = lo; E.palign[i] = (uint8_t)align; E.pmask[i] = mask;
        return i;
    }
}

/* L'acces lui-meme : [r0 + base] ou [base + d]. h : registre SH4 lu ou ecrit. */
static void em_mem(uint32_t op, unsigned h, unsigned base, int32_t d, bool indexed)
{
    const unsigned sz = size_of(op);
    const bool st = is_store(op);
    if (!indexed) {
        if (sz == 4u && d <= 60) { em(st ? OP_STL(base, h, (unsigned)d / 4u) : OP_LDL(h, base, (unsigned)d / 4u)); return; }
        if (d == 0) {
            if (sz == 2u) em(st ? OP_STW_AT(base, h) : OP_LDW_AT(h, base)); else em(st ? OP_STB_AT(base, h) : OP_LDB_AT(h, base));
        } else em(OP_MOVI(0, d));
    }
    if (indexed || d != 0) {
        if (sz == 4u) em(st ? OP_STL_R0(base, h) : OP_LDL_R0(h, base));
        else if (sz == 2u) em(st ? OP_STW_R0(base, h) : OP_LDW_R0(h, base));
        else em(st ? OP_STB_R0(base, h) : OP_LDB_R0(h, base));
    }
    if (op == 0x25u) em(OP_EXTUW(h, h));
    if (op == 0x24u) em(OP_EXTUB(h, h));
}

/* Lecture ou ecriture complete. fixed : registre SH4 impose (0 : la case du registre rt, lecture). Rend le registre lu. */
static unsigned em_access(uint32_t ins, uint32_t pc, uint32_t ndone, uint32_t cyc, const Pend *pend, unsigned fixed)
{
    const uint32_t op = ins >> 26, rs = (ins >> 21) & 31u, rt = (ins >> 16) & 31u;
    const int32_t simm = (int16_t)ins;
    const uint32_t bits = size_of(op) - 1u;
    const bool st = is_store(op);
    unsigned h = fixed, g, s2 = MAX_STUB;
    if (is_known(rs)) {                             /* adresse connue : RAM ou memoire rapide, aucun controle a faire */
        const uint32_t ea = known_value(rs) + (uint32_t)simm, ph = ea & 0x1fffffffu;
        uint32_t host = 0u;
        if ((ea & (0x5f800000u | bits)) == 0u) host = (uint32_t)(uintptr_t)J.m->memory.ram + (ph & (PSX_RAM_SIZE - 1u));
        else if (J.m->lite && ph - PSX_SCRATCH_BASE < PSX_SCRATCH_SIZE && ea < 0xa0000000u && !(ea & bits)) host = (uint32_t)(uintptr_t)J.m->memory.scratchpad + (ph - PSX_SCRATCH_BASE);
        if (host) {
            em_lit32(3, host);
            if (!h) h = dst_new(rt);
            em_mem(op, h, 3u, 0, false);
            if (st && (ea & 0x1f800000u) == 0u) {
                const uint32_t off = ph & (PSX_RAM_SIZE - 1u);
                em_lit32(3, (uint32_t)(uintptr_t)&J.map[off >> PSX_CODE_MAP_SHIFT]); em(OP_LDB_AT(0, 3)); em(OP_TSTI0(1u << ((off >> 2u) & 3u)));
                g = em_stub(true, S_HIT); E.stub[g].host = 0u; E.stub[g].ins = off; E.stub[g].mask = 1u; E.stub[g].how = 0x84u;
            }
            return h;
        }
    } else {
        const unsigned i = ptr_for(ins, pc, ndone, cyc, pend);
        if (i < NSLOT) {
            const int32_t d = simm - E.anchor[i];
            if (!h) h = dst_new(rt);
            em_mem(op, h, HOST[i], d, false);
            return h;
        }
    }
    ldg(0, rs);
    em_addi(0, simm);
    {
        /* Le bloc est traduit juste avant sa premiere execution : si le registre de base vise maintenant la memoire rapide, il la visera
         * presque toujours. On teste alors ce cas d'abord ; les autres passent par l'aide. */
        const bool scratch = J.m->lite && likely_scratch(rs, simm);
        if (scratch) {
            em_lit32(3, PSX_SCRATCH_BASE); em(OP_XOR(3, 0));
            em_lit32(2, ~(PSX_SCRATCH_SIZE - 1u) | bits); em(OP_TST(2, 3));
        } else if (bits == 3u) em(OP_TST(12, 0));
        else { em_lit32(2, guard_mask() | bits); em(OP_TST(2, 0)); }
        g = em_stub(true, J.m->lite ? (st ? S_STORE : S_LOAD) : S_BAIL);
        E.stub[g].pc = pc; E.stub[g].info = bail_info(ndone, cyc, pend);
        E.stub[g].ins = op == 0x32u ? (ins & 0x03ffffffu) | 0x8c000000u : ins;       /* LWC2 : l'aide lit un mot, comme LW */
        if (scratch) em(OP_LDL(3, 11, 13)); else em_strip();
        if (!h) h = dst_new(rt);
        em_mem(op, h, scratch ? 3u : 10u, 0, true);
        E.stub[g].host = (uint8_t)h;
        if (st && !scratch && !(J.m->lite && rs == 29u)) {              /* la pile ne contient jamais de code */
            s2 = em_code_check(); E.stub[s2].host = 0u; E.stub[s2].ins = ins; E.stub[s2].mask = 1u; E.stub[s2].how = 0x94u;
        }
        E.stub[g].resume = E.n;
    }
    return h;
}

/* ------------------------------------------------------------------------------------------------ */
/* Choix des instructions du bloc                                                                      */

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
    if (op == 0x10u) return ((ins >> 21) & 31u) == 4u ? t : 0u;                                  /* COP0 */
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

/* Marque un mot de la RAM comme traduit. */
static void mark_code(uint32_t pc)
{
    const uint32_t phys = pc & 0x1fffffffu, off = phys & (PSX_RAM_SIZE - 1u);
    if (phys >= PSX_RAM_MIRROR_END) return;
    J.map[off >> PSX_CODE_MAP_SHIFT] |= (uint8_t)(1u << ((off >> 2u) & 3u));
    J.near[off >> 8u] = 1u;
    if (off >= 256u) J.near[(off >> 8u) - 1u] = 1u;          /* une zone preparee juste avant peut deborder jusqu'ici */
}

static bool is_delayed(uint32_t ins, Kind k)          /* chargement avec delai : LB..LW, MFC2, CFC2 */
{
    return k == K_LOAD || (k == K_COP0 && ((ins >> 21) & 31u) == 0u) || (k == K_GTE && (ins >> 26) == 0x12u && !(ins & 0x02000000u) && ((ins >> 21) & 31u) < 4u);
}
static bool first_reads(const PsxMachine *m, uint32_t pc, unsigned g) { const uint8_t *p = fetch_ptr(m, pc); return !p || ((reads_of(rd32(p)) >> g) & 1u); }
static bool seen(uint32_t pc) { for (unsigned i = 0u; i < E.ntr; ++i) if (E.tr[i].pc == pc) return true; return false; }
static inline bool hle_pc(uint32_t pc);
/* Routines de jeu remplacees par du code natif (native.h). Leur code est marque comme traduit : une reecriture les fait oublier. */
#define NATIVE_MAX 8u
static PsxNative natives[NATIVE_MAX];
static unsigned native_n;
static void native_learn(const PsxMachine *m, uint32_t pc)
{
    PsxNative found;
    if (!m->lite || native_n == NATIVE_MAX) return;
    for (unsigned i = 0u; i < native_n; ++i) if (natives[i].pc == pc) return;
    if (!psx_native_find(m, pc, &found)) return;
    natives[native_n++] = found;
    for (unsigned n = 0u; n < PSX_NATIVE_SPANS && found.span[n].from != 0u; ++n) for (uint32_t a = found.span[n].from; a < found.span[n].to; a += 4u) mark_code(a);
}

/* Le bloc traverse les sauts dont la cible est connue et les branches vers l'avant (supposees non prises : sortie de cote). */
#ifndef JIT_FOLLOW
#define JIT_FOLLOW 5u
#endif
static void build_trace(PsxMachine *m, uint32_t pc0, unsigned entry_ld, uint32_t max)
{
    uint32_t pc = pc0, ra = 0u;
    unsigned pend = entry_ld, branches = 0u;
    bool ra_known = false;
    E.ntr = 0u;
    while (E.ntr < max || (pend && E.ntr < max + 3u)) {
        const uint8_t *ip = fetch_ptr(m, pc);
        Tr *t = &E.tr[E.ntr];
        if (!ip || E.ntr + 2u > MAX_TR) break;
        const uint32_t ins = rd32(ip), op = ins >> 26, rs = (ins >> 21) & 31u, rt = (ins >> 16) & 31u;
        const Kind k = kind_of(ins);
        if (k == K_UNSUP) break;
        if (k == K_UNALIGNED && op < 0x28u) {
            /* le resultat est ecrit tout de suite, sans delai : valable si l'instruction suivante ne lit pas le registre (sauf la seconde
             * moitie du couple LWL/LWR, qui lit justement la valeur en cours) */
            const uint8_t *np = fetch_ptr(m, pc + 4u);
            const uint32_t nx = np ? rd32(np) : 0u, nop = nx >> 26;
            const bool pair = (nop == 0x22u || nop == 0x26u) && ((nx >> 16) & 31u) == rt && ((nx >> 21) & 31u) != rt;
            if (!np || (pend && pend == rt) || (!pair && rt && ((reads_of(nx) >> rt) & 1u))) break;
        }
        *t = (Tr){ pc, ins, 0u, 0u, (uint8_t)k, F_NONE, false };
        if (k != K_BRANCH) {
            if (is_delayed(ins, k)) {
                t->commit = m->lite && !first_reads(m, pc + 4u, rt) && rt && pend != rt;
                pend = t->commit ? 0u : rt;
            } else pend = 0u;
            if (writes_of(ins) == 31u) ra_known = false;
            E.ntr++; pc += 4u;
            if (k == K_COP0 && !is_delayed(ins, k)) break;                  /* etat change (memoire isolee, interruptions) : rendre la main */
            continue;
        }
        /* la branche + son delai doivent tenir dans le bloc ; le delai doit etre un calcul sans piege */
        if (E.ntr + 2u > max + 4u || !(ip = fetch_ptr(m, pc + 4u))) break;
        const uint32_t dins = rd32(ip);
        const Kind dk = kind_of(dins);
        if (dk == K_UNSUP || dk == K_BRANCH || (dk == K_UNALIGNED && (dins >> 26) < 0x28u)) break;
        const bool dl = is_delayed(dins, dk);
        const unsigned dr = (dins >> 16) & 31u;
        const bool room = dk != K_COP0 && m->lite && branches < JIT_FOLLOW && E.ntr + 4u < max;
        bool always = false, reg = false;
        t->taken = pc + 4u + ((uint32_t)(int32_t)(int16_t)ins << 2); t->next = pc + 8u;
        if (op == 2u || op == 3u) { t->taken = ((pc + 4u) & 0xf0000000u) | ((ins & 0x03ffffffu) << 2); always = true; native_learn(m, t->taken); }
        else if (op == 0u) {
            if ((ins & 63u) == 8u && rs == 31u && ra_known) { t->taken = ra; always = true; } else reg = true;
        } else if (op == 4u && rs == rt) always = true;
        t->follow = F_END;
        E.tr[E.ntr + 1u] = (Tr){ pc + 4u, dins, 0u, 0u, (uint8_t)dk, F_NONE, false };
        E.ntr += 2u;
        if (always) {
            t[1].commit = m->lite && dl && dr && !first_reads(m, t->taken, dr);
            if (op == 3u) { ra_known = true; ra = pc + 8u; }
            if (writes_of(dins) == 31u) ra_known = false;
            if (!room || seen(t->taken) || !fetch_ptr(m, t->taken) || hle_pc(t->taken) || (dl && !t[1].commit)) { if (op == 0u) t->follow = F_END; return; }
            t->follow = F_JUMP; pc = t->taken;
        } else if (reg) return;                                     /* chargement dans le delai : reste en attente */
        else {
            t[1].commit = m->lite && dl && dr && !first_reads(m, t->taken, dr) && !first_reads(m, t->next, dr);
            if (writes_of(dins) == 31u || (op == 1u && rt >= 16u)) ra_known = false;
            if (!room || t->taken <= pc || hle_pc(t->next) || seen(t->next) || (dl && !t[1].commit) || !fetch_ptr(m, t->next)) return;
            t->follow = F_FALL; pc = t->next;
        }
        pend = 0u; branches++;
    }
}

/* ------------------------------------------------------------------------------------------------ */
/* Compilation d'un bloc                                                                               */

static void pend_apply(Pend *p)             /* le chargement en attente devient visible */
{
    unsigned d;
    if (!p->valid) return;
    p->valid = false;
    if (p->reg == 0u) return;
    E.locked = 0u;
    d = dst_new(p->reg);
    em(OP_LDL(d, 11, C_SLOT + p->slot));
    put(p->reg, d);
}

/* Une instruction non-branche (calcul, chargement, ecriture), avec la gestion du chargement en attente. */
static void em_plain(uint32_t ins, uint32_t pc, Kind k, uint32_t n, uint32_t *cyc, Pend *pend, uint8_t *next_slot)
{
    const uint32_t op = ins >> 26, rt = (ins >> 16) & 31u;
    const unsigned dst = dest_of(ins);
    E.locked = 0u;
    if (is_delayed(ins, k)) {
        const uint32_t sub = (ins >> 21) & 31u, rd = (ins >> 11) & 31u;
        const bool commit = E.commit && rt && !(pend->valid && pend->reg == rt);    /* l'instruction suivante ne lit pas ce registre */
        unsigned h = 1u;
        if (k == K_LOAD) { h = em_access(ins, pc, n, *cyc, pend, commit ? 0u : 1u); *cyc += PSX_LOAD_CYCLES; }
        else if (k == K_COP0) {
            if (rd == 13u) { rc_clear(); em_call((const void *)h_cause); if (commit) h = dst_new(rt); em(OP_MOV(h, 0)); }
            else { if (commit) h = dst_new(rt); em_lit32(2, (uint32_t)(uintptr_t)(rd == 12u ? &J.m->cop0_status : &J.m->cop0_epc)); em(OP_LDL_AT(h, 2)); }
        }
        else if (commit) h = em_gte_read(sub == 0u ? rd : 32u + rd, rt); else (void)em_gte_read(sub == 0u ? rd : 32u + rd, 0u);
        *cyc += 1u;
        if (commit) { put(rt, h); pend_apply(pend); return; }
        {
            Pend np_ = { false, 0u, 0u };
            if (rt) { np_.valid = true; np_.reg = (uint8_t)rt; np_.slot = *next_slot; *next_slot ^= 1u; em(OP_STL(11, 1, C_SLOT + np_.slot)); }
            pend_apply(pend);
            *pend = np_;
        }
        return;
    }
    if (k == K_UNALIGNED) {
        const int32_t simm = (int16_t)ins;
        const bool load = op < 0x28u;
        rc_clear();
        ldg(4, (ins >> 21) & 31u);
        em_addi(4, simm);
        em_lit32(5, ins);
        ldg(6, rt);
        em_call(load ? (const void *)h_unaligned_load : (const void *)h_unaligned_store);
        em(OP_TST(0, 0));
        em_guard(false, pc, n, *cyc, pend);
        if (load) { if (rt) { const unsigned d = dst_new(rt); em(OP_LDL(d, 11, C_TMP)); put(rt, d); } *cyc += PSX_LOAD_CYCLES; }
    } else if (k == K_GTE) {
        const uint32_t sub = (ins >> 21) & 31u, rd = (ins >> 11) & 31u;
        if (op == 0x12u && (sub & 0x10u)) {                                                        /* commande : appel direct de sa fonction */
            const PsxGteOperation fn_ = psx_gte_operation(ins);
            rc_clear();
            em_lit32(4, (uint32_t)(uintptr_t)&J.m->gte); em_lit32(5, ins); em_call((const void *)(uintptr_t)fn_);
            E.fp_cleared = false;
        }
        else if (op == 0x12u) em_gte_write(sub == 4u ? rd : 32u + rd, src(rt));                     /* MTC2 CTC2 */
        else if (op == 0x32u) { (void)em_access(ins, pc, n, *cyc, pend, 1u); em_gte_write(rt, 1u); *cyc += 1u; } /* LWC2 */
        else { (void)em_gte_read(rt, 0u); (void)em_access(ins, pc, n, *cyc, pend, 1u); }             /* SWC2 */
    } else if (k == K_COP0) { rc_clear(); if (ins == 0x42000010u) em_call((const void *)h_rfe); else { ldg(4, rt); em_call((const void *)h_status); } }
    else if (k == K_STORE) (void)em_access(ins, pc, n, *cyc, pend, src(rt));
    else em_alu(ins, pc, n, *cyc, pend);
    if (pend->valid) { if (pend->reg != dst) pend_apply(pend); pend->valid = false; }
    *cyc += 1u + extra_cycles(ins);
}

/* Test d'une branche. mem : relire les registres en memoire (sorties : tout y est range). Rend « prise si T = 1 ». */
static bool em_compare(uint32_t ins, bool mem)
{
    const uint32_t op = ins >> 26, rs = (ins >> 21) & 31u, rt = (ins >> 16) & 31u;
    const bool two = (op == 4u || op == 5u) && rt != 0u;
    unsigned a = 1u, b = 2u;
    if (mem) { ld_memory(1u, rs); if (two) ld_memory(2u, rt); }
    else { a = src(rs); if (two) b = src(rt); }
    if (op == 4u || op == 5u) { em(two ? OP_CMPEQ(b, a) : OP_TST(a, a)); return op == 4u; }
    if (op == 1u) { em(OP_CMPPZ(a)); return (rt & 1u) != 0u; }       /* BGEZ(AL) : pris si T ; BLTZ(AL) : pris si !T */
    em(OP_CMPPL(a));                                                 /* BGTZ : pris si T ; BLEZ : pris si !T */
    return op == 7u;
}

/* ctx->next_pc = cible de la branche (sorties : registres deja en memoire). */
static void em_next_pc(unsigned br)
{
    if (br == 0u || br == 4u) return;
    if (br == 1u) em_const(0, E.br_taken);
    else {
        bool t;
        if (br == 2u) t = em_compare(E.br_ins, true); else { em(OP_TST(13, 13)); t = !E.taken_if_set; }      /* T=1 : le test etait faux */
        em_lit32(0, E.br_next);
        em(t ? OP_BF(0) : OP_BT(0));                                    /* saute exactement une instruction */
        em_lit32(0, E.br_taken);
    }
    em(OP_STL(11, 0, C_NPC));
}

/* Saut vers un bloc : passe par un mot modifiable, relie au bloc vise des qu'il existe. last : instruction placee dans la case de delai. */
static void em_link_jump(uint32_t target, unsigned last)
{
    const unsigned k = E.nexit;
    if (k >= MAX_EXIT) { E.fail = true; return; }
    E.nexit++;
    E.exit_link[k] = J.nlinks++;
    J.links[E.exit_link[k]].target = target; J.links[E.exit_link[k]].lit = NULL; J.links[E.exit_link[k]].stub = 0u;
    em_lit32_uniq(0, k); em(OP_JMP(0)); em(last);
}

/* Place les constantes ici (jamais execute). */
static bool pool_flush(void)
{
    size_t at32[MAX_LIT], at16[MAX_LIT]; unsigned n32 = 0u, n16 = 0u;
    /* mots de 16 bits d'abord : leur portee est plus courte */
    for (unsigned i = E.lit0; i < E.nlit; i++) if (!E.lit[i].is32) {
        size_t at = 0u; bool found = false;
        for (unsigned j = 0u; j < n16 && !found; j++) if (E.buf[at16[j]] == (uint16_t)E.lit[i].val) { at = at16[j]; found = true; }
        if (!found) { if (E.n + 1u > E.cap) return false; at = E.n; E.buf[E.n++] = (uint16_t)E.lit[i].val; at16[n16++] = at; }
        { const intptr_t d = (intptr_t)at - (intptr_t)E.lit[i].at - 2;
          if (d < 0 || d > 255) { if (!E_far16) { E_far16 = true; E.relong = true; } else E.too_far = true; return false; }
          E.buf[E.lit[i].at] |= (uint16_t)d; }
    }
    if (((uintptr_t)(E.buf + E.n)) & 2u) em(OP_NOP);
    for (unsigned i = E.lit0; i < E.nlit; i++) if (E.lit[i].is32) {
        size_t at = 0u; bool found = false;
        if (!E.lit[i].uniq) for (unsigned j = 0u; j < n32 && !found; j++) {
            uint32_t v; memcpy(&v, E.buf + at32[j], 4);
            if (v == E.lit[i].val) { at = at32[j]; found = true; }
        }
        if (!found) {
            if (E.n + 2u > E.cap) return false;
            at = E.n; memcpy(E.buf + E.n, &E.lit[i].val, 4); E.n += 2u;
            if (E.lit[i].uniq) E.uniq_at[E.lit[i].uniq - 1u] = at; else at32[n32++] = at;
        }
        { const uintptr_t instr = (uintptr_t)(E.buf + E.lit[i].at);
          const intptr_t d = ((intptr_t)(uintptr_t)(E.buf + at) - (intptr_t)((instr & ~(uintptr_t)3u) + 4u)) / 4;
          if (d < 0 || d > 255) { E.too_far = true; return false; }
          E.buf[E.lit[i].at] |= (uint16_t)d; }
    }
    E.lit0 = E.nlit;
    return true;
}

static void em_goto(size_t to, unsigned slot);
_Static_assert(offsetof(Link, target) == 0u, "lu par le code emis");
static size_t epi_at, link_tail, npc_tail, bail_tail;
static void em_leave(unsigned r0) { em(OP_BRA((unsigned)(epi_at - E.n - 2u) & 0xfffu)); em(OP_MOVI(0, r0)); }
static void em_goto(size_t to, unsigned slot) { em(OP_BRA((unsigned)(to - E.n - 2u) & 0xfffu)); em(slot); }

/* Abandon : l'etat est range, l'instruction fautive ira au chemin lent. */
static void em_bail(const Stub *s, bool flushed)
{
    if (!flushed) (void)em_flush(&s->rc, s->value, false);
    if (s->info & 0x20000000u) em_next_pc(s->br);
    em_lit32(1, s->pc); em_lit32(0, s->info);
    em_goto(bail_tail, OP_NOP);
}

static void em_hit_call(uint32_t mask, unsigned how)       /* r1 = adresse */
{
    em_const(2, mask); em(OP_MOVI(0, (int)(int8_t)how)); em_lit32(3, (uint32_t)(uintptr_t)dreampsx_code_hit); em(0x430bu); em(OP_NOP);
}

static uint32_t link_of(unsigned exit) { return (uint32_t)(uintptr_t)&J.links[E.exit_link[exit]]; }

static void em_cold(Stub *s)
{
    const Rc keep = E.rc;
    E.br_ins = s->br_ins; E.br_taken = s->br_taken; E.br_next = s->br_next; E.taken_if_set = s->taken_if_set;
    switch (s->kind) {
    case S_BAIL: em_bail(s, false); break;
    case S_LOAD: case S_STORE: {
        const bool load = s->kind == S_LOAD;
        (void)em_flush(&s->rc, s->value, false);                    /* la detection d'attente compare les registres */
        em_lit32(2, s->ins); em_lit32(3, (uint32_t)(uintptr_t)access_helper(s->ins >> 26));
        em(0x430bu); em(!load && s->host != 1u ? OP_MOV(1, s->host) : OP_NOP);          /* appel ; r4-r7 preserves */
        em(OP_TST(0, 0)); em(OP_BT(1));
        em_goto(s->resume, load && s->host != 1u ? OP_MOV(s->host, 1) : OP_NOP);
        em_bail(s, true);
        break;
    }
    case S_PTR: case S_PTR_SCRATCH: {
        size_t bad;
        if (s->kind == S_PTR) {                                     /* pas en RAM : memoire rapide ? */
            em_lit32(3, PSX_SCRATCH_BASE); em(OP_XOR(3, 0));
            em_lit32(2, ~(PSX_SCRATCH_SIZE - 1u) | s->align); em(OP_TST(2, 3)); bad = E.n; em(OP_BF(0));
            em(OP_LDL(s->host, 11, 13));
            em_goto(s->resume, OP_ADD(s->host, 0));
        } else {
            em_lit32(2, guard_mask() | s->align); em(OP_TST(2, 0)); bad = E.n; em(OP_BF(0));
            em_strip();
            em(OP_MOV(s->host, 0)); em(OP_ADD(s->host, 10));
            if (s->mask) { em(OP_PUSH(1)); em(OP_MOV(1, s->host)); em_hit_call(s->mask, s->how); em(OP_POP(1)); }
            em_goto(s->resume, OP_NOP);
        }
        if (bad < E.cap) E.buf[bad] = (uint16_t)OP_BF(E.n - bad - 2u);
        em_lit32(3, E.pc0); em(OP_STL(11, 3, C_NOPTR));             /* ni l'un ni l'autre : si cela se repete, le bloc sera refait sans adresse commune */
        em_bail(s, false);
        break;
    }
    case S_HIT:
        if (s->how == 0x84u) em_const(1, s->ins);
        else if (s->how == 0x94u) { E.rc = s->rc; ldg(1, (s->ins >> 21) & 31u); em_addi(1, (int16_t)s->ins); E.rc = keep; }
        else { em(OP_PUSH(1)); em(OP_MOV(1, s->host)); }             /* r1 : valeur a ecrire (SWC2) */
        em_hit_call(s->mask, s->how);
        if (!(s->how & 0x80u)) em(OP_POP(1));
        em_goto(s->resume, OP_NOP);
        break;
    case S_EXIT: {
        size_t over;
        const unsigned last = em_flush(&s->rc, s->value, true);
        em_lit32(2, s->acc); em(OP_ADD(14, 2));
        em(OP_LDL(2, 11, C_LIM)); em(OP_CMPHS(14, 2));
        over = E.n; em(OP_BT(0));
        em_link_jump(s->pc, last);
        if (over < E.cap) E.buf[over] = (uint16_t)OP_BT(E.n - over - 2u);
        em_lit32(0, link_of(E.nexit - 1u)); em_goto(npc_tail, last);
        break;
    }
    case S_LIMIT:
        em(s->last);
        em_next_pc(s->br);
        em_leave(0u);
        break;
    default: break;
    }
}

#ifdef JIT_DEBUG_COST
/* Mesure (qemu) : executions de chaque bloc et taille de son chemin normal. */
typedef struct { uint32_t runs, pc; uint16_t n, host; uint32_t ins[24]; } JCost;
JCost J_cost[60000]; unsigned J_ncost;
#endif

static void patch_jump(uint16_t *o, uint16_t *to)
{
    const uint32_t v = (uint32_t)(uintptr_t)to;
    if (o == to) return;
    o[0] = 0xd001u; o[1] = (uint16_t)OP_JMP(0); o[2] = o[3] = OP_NOP;           /* mov.l @(8,pc),r0 ; jmp @r0 */
    memcpy(o + 4, &v, 4u);
    sync_code(o, 12u);
}
/* Le code PS1 de ce bloc a change : quiconque y arrive (bloc relie, saut) repart vers le dispatcher, qui le traduira de nouveau. */
static void patch_stale(const Meta *t)
{
    uint16_t *const o = t->body;
    const uint32_t v = (uint32_t)(uintptr_t)dreampsx_stale;
    o[0] = 0xd002u; o[1] = (uint16_t)OP_MOVI(7, t->entld); o[2] = 0xd102u; o[3] = (uint16_t)OP_JMP(1); o[4] = (uint16_t)OP_STL(11, 0, C_NPC); o[5] = OP_NOP;
    memcpy(o + 6, &t->pc, 4u); memcpy(o + 8, &v, 4u);
    sync_code(o, 20u);
}

#define META_ROOM 1600u             /* demi-mots : fiche du bloc, rangee derriere lui */
#define CODE_ROOM 6000u             /* demi-mots : la taille la plus grande qu'un bloc puisse demander */

static inline bool has_room(void) { return J.end_hw - J.used_hw >= CODE_ROOM + META_ROOM && J.nlinks + 2u * MAX_EXIT <= J.end_links; }

/* Range la fiche du bloc qui vient d'etre emis. Les blocs perimes de la meme adresse renvoient maintenant vers lui. */
static void add_meta(PsxMachine *m, uint32_t pc0, unsigned entry_ld, uint16_t *body)
{
    Run run[MAX_RUN];
    unsigned nrun = 0u;
    const size_t limit = J.end_hw - 1200u;
    (void)m;
    for (unsigned i = 0u; i < E.ntr; ++i) {
        uint32_t at[3]; unsigned n = 0u;
        at[n++] = E.tr[i].pc;
        if (i > 0u && E.tr[i].commit && E.tr[i - 1u].kind == K_BRANCH) { at[n++] = E.tr[i - 1u].taken; if (E.tr[i - 1u].next) at[n++] = E.tr[i - 1u].next; }
        while (n--) {
            const uint32_t phys = at[n] & 0x1fffffffu, off = phys & (PSX_RAM_SIZE - 1u);
            unsigned k;
            if (phys >= PSX_RAM_MIRROR_END) continue;
            for (k = 0u; k < nrun; ++k) if (off >= run[k].low && off <= run[k].high + 1u) { if (off + 3u > run[k].high) run[k].high = off + 3u; break; }
            if (k < nrun) continue;
            if (nrun < MAX_RUN) run[nrun++] = (Run){ off, off + 3u };
            else J.flush_all = true;
        }
    }
    if (J.ndead) {
        const uint32_t phys = pc0 & 0x1fffffffu;
        if (phys < PSX_RAM_MIRROR_END) for (const Node *q = J.page[(phys & (PSX_RAM_SIZE - 1u)) >> 8u]; q; q = q->next)
            if (q->meta->dead && q->meta->pc == pc0 && q->meta->entld == entry_ld) patch_jump(q->meta->body, body);
    }
    if (nrun == 0u) return;
    if (J.used_hw >= limit) { J.flush_all = true; return; }
    {
        Meta *const t = (Meta *)(void *)(J.code + J.used_hw);
        uint32_t seen_page = 0xffffffffu;
        *t = (Meta){ .body = body, .pc = pc0, .entld = (uint8_t)entry_ld, .dead = 0u, .nrun = (uint8_t)nrun };
        memcpy(t->run, run, nrun * sizeof run[0]);
        J.used_hw += (sizeof *t + nrun * sizeof run[0]) / 2u;
        for (unsigned k = 0u; k < nrun; ++k) for (uint32_t p = run[k].low >> 8u; p <= run[k].high >> 8u; ++p) {
            Node *q;
            if (p == seen_page || J.used_hw >= limit + 1000u) { if (p != seen_page) J.flush_all = true; continue; }
            seen_page = p;
            q = (Node *)(void *)(J.code + J.used_hw);
            q->next = J.page[p]; q->meta = t; J.page[p] = q;
            J.used_hw += sizeof *q / 2u;
        }
    }
}

static bool compile_len(PsxMachine *m, uint32_t pc0, Entry *ent, unsigned entry_ld, uint32_t max_insns, bool nshare)
{
    memset(&E, 0, offsetof(__typeof__(E), tr));
    E.buf = J.code + J.used_hw;
    if (!has_room()) return false;                                  /* l'appelant change de segment avant */
    E.cap = J.end_hw - J.used_hw - META_ROOM;
    E.pc0 = pc0; E.nshare = nshare;
    build_trace(m, pc0, entry_ld, max_insns);
    if (E.ntr == 0u) return false;
    hint_init();

    uint32_t n = 0u, cyc = 0u, pc_end = pc0;
    /* entree avec un chargement en attente (registre entry_ld, valeur dans ctx->slot[0]) : il devient visible apres la 1re instruction */
    Pend pend = { entry_ld != 0u, (uint8_t)entry_ld, 0u };
    uint8_t next_slot = entry_ld ? 1u : 0u;
    unsigned end = 0u;                                                 /* 0 : le bloc s'arrete en ligne droite ; sinon mode E.br de sa branche finale */

    /* prologue */
    em(OP_PUSH(8)); em(OP_PUSH(9)); em(OP_PUSH(10)); em(OP_PUSH(11));
    em(OP_PUSH(12)); em(OP_PUSH(13)); em(OP_PUSH(14)); em(0x4f22u);
    em(OP_MOV(8, 4)); em(OP_MOV(9, 4)); em(OP_ADDI(9, 64)); em(OP_MOV(10, 5)); em(OP_MOV(11, 6));
    em_lit32(12, guard_mask() | 3u); em(OP_MOVI(14, 0));      /* gardes par tous les blocs enchaines */
    if (E.n & 1u) em(OP_NOP);
    const size_t body_start = E.n;
#ifdef JIT_DEBUG_COST
    if (J_ncost < 59999u) { em_lit32(0, (uint32_t)(uintptr_t)&J_cost[J_ncost].runs); em(OP_LDL_AT(1, 0)); em(OP_ADDI(1, 1)); em(OP_STL_AT(0, 1)); }
#endif

    for (unsigned i = 0u; i < E.ntr; ++i) {
        const Tr *const t = &E.tr[i];
        const uint32_t ins = t->ins, op = ins >> 26, rs = (ins >> 21) & 31u, rt = (ins >> 16) & 31u, rd = (ins >> 11) & 31u;
        E.cur = i;
        if (t->kind != K_BRANCH) {
            E.commit = t->commit;
            em_plain(ins, t->pc, (Kind)t->kind, n, &cyc, &pend, &next_slot);
            hint_after(ins);
            n += 1u; pc_end = t->pc + 4u;
            continue;
        }
        const Tr *const d = &E.tr[i + 1u];
        const bool by_register = op == 0u && t->follow == F_END;
        const bool always = op == 0u || op == 2u || op == 3u || (op == 4u && rs == rt);
        E.locked = 0u;
        E.br_ins = ins; E.br_taken = t->taken; E.br_next = t->next;
        if (by_register) {                                         /* JR JALR */
            ldg(0, rs);
            if (!m->lite) { em(OP_TSTI0(3)); em_guard(true, t->pc, n, cyc, &pend); }
            em(OP_STL(11, 0, C_NPC));
            E.br = 4u;
            if ((ins & 63u) == 0x09u && rd) put_const(rd, t->pc + 8u);
        } else if (always) {
            E.br = 1u;
            if (op == 3u) put_const(31, t->pc + 8u);
        } else {
            /* le test se fait apres l'instruction du delai si elle ne change pas ses registres ; sinon son resultat attend dans r13 */
            const uint32_t in = reads_of(ins) & ~1u;
            const unsigned w = writes_of(d->ins);
            const bool link = op == 1u && rt >= 16u;
            if ((pend.valid && ((in >> pend.reg) & 1u)) || ((in >> w) & 1u) || (link && rs == 31u)) {
                E.taken_if_set = em_compare(ins, false);
                slot_free(4u);
                em(OP_MOVT(13));
                E.held = 16u;
                E.br = 3u;
            } else E.br = 2u;
            if (link) put_const(31, t->pc + 8u);
        }
        cyc += 1u; n += 1u;
        /* chargement en attente : devient visible avant le delai (fin de l'instruction de branche) */
        if (pend.valid) { if (pend.reg != dest_of(ins)) pend_apply(&pend); pend.valid = false; }
        /* delai : l'abandon dans le delai laisse le coeur precis en "delai de branchement" (voir psx_jit_run_ex) */
        E.in_delay = true; E.cur = i + 1u; E.commit = d->commit;
        em_plain(d->ins, d->pc, (Kind)d->kind, n, &cyc, &pend, &next_slot);
        hint_after(d->ins);
        E.in_delay = false;
        n += 1u; i += 1u; pc_end = t->follow == F_JUMP ? t->taken : t->pc + 8u;
        E.locked = 0u;
        if (d->commit) { mark_code(t->taken); if (!always) mark_code(t->next); }        /* ces mots comptent aussi comme du code de ce bloc */
        if (t->follow == F_END) { end = E.br; break; }
        if (t->follow == F_FALL) {
            bool set;
            unsigned x;
            if (E.br == 2u) set = em_compare(ins, false); else { em(OP_TST(13, 13)); set = !E.taken_if_set; }
            x = em_stub(!set, S_EXIT);
            E.stub[x].pc = t->taken; E.stub[x].acc = (cyc << ACC_SHIFT) | n;
        }
        E.br = 0u; E.held = 0u;
    }
    if (n == 0u || E.fail) return false;
    if (n > 200u || cyc > 1000u) { E.fail = true; return false; }

    /* sortie normale */
    E.cur = E.ntr; E.locked = 0u;
    if (end == 0u) { E.br = 1u; E.br_taken = pc_end; end = 1u; }
    if (pend.valid) {                                                  /* cible avec chargement en attente */
        (void)em_flush(&E.rc, E.value, false);
        if (end != 4u) em_next_pc(end);
        em_lit32(2, (cyc << ACC_SHIFT) | n); em(OP_ADD(14, 2));
        em(OP_LDL(6, 11, C_SLOT + pend.slot)); em(OP_MOVI(7, (int)pend.reg));
        em_lit32(0, (uint32_t)(uintptr_t)dreampsx_jr_load); em(OP_JMP(0)); em(OP_NOP);
    } else if (end == 4u) {
        const unsigned last = em_flush(&E.rc, E.value, true);
        em_lit32(2, (cyc << ACC_SHIFT) | n);
        em_lit32(0, (uint32_t)(uintptr_t)dreampsx_jr); em(OP_ADD(14, 2)); em(OP_JMP(0)); em(last);
    } else {
        /* cumul (cycles << ACC_SHIFT | instructions) ; le dispatcher le relit au retour */
        unsigned last, x;
        size_t skip = 0u;
        if (end == 2u) { (void)src((E.br_ins >> 21) & 31u); if ((E.br_ins >> 26) < 6u && (E.br_ins >> 26) > 3u && ((E.br_ins >> 16) & 31u)) (void)src((E.br_ins >> 16) & 31u); }
        last = em_flush(&E.rc, E.value, true);
        em_lit32(2, (cyc << ACC_SHIFT) | n); em(OP_ADD(14, 2));
        em(OP_LDL(2, 11, C_LIM)); em(OP_CMPHS(14, 2));
        x = em_stub(false, S_LIMIT);                                   /* budget epuise : retour au dispatcher */
        E.stub[x].last = (uint16_t)last; E.stub[x].br = (uint8_t)end;
        if (end != 1u) {
            bool set;
            if (end == 2u) set = em_compare(E.br_ins, false); else { em(OP_TST(13, 13)); set = !E.taken_if_set; }
            skip = E.n; em(set ? OP_BF(0) : OP_BT(0));
        }
        em_link_jump(E.br_taken, last);
        if (end != 1u) {
            if (skip < E.cap) E.buf[skip] = (uint16_t)((E.buf[skip] & 0xff00u) | ((E.n - skip - 2u) & 0xffu));
            em_link_jump(E.br_next, last);
        }
    }
    while (E.n < body_start + 10u) em(OP_NOP);                             /* place pour un renvoi (patch_stale) */
    if (E.fail) return false;
#ifdef JIT_DEBUG_COST
    if (J_ncost < 59999u) { JCost *q = &J_cost[J_ncost]; q->pc = pc0; q->n = (uint16_t)n; q->host = (uint16_t)(E.n - body_start - 4u);
        for (unsigned i = 0u; i < n && i < 24u; i++) q->ins[i] = E.tr[i].ins; }
#endif

    /* relais vers les cas rares : les branchements conditionnels ne portent qu'a 254 octets */
    const unsigned nstub = E.nstub;
    for (unsigned i = 0u; i < nstub; i++) {
        Stub *const s = &E.stub[i];
        s->tramp = E.n;
        if (E_long[i]) continue;
        if (E.n - s->at - 2u > 127u) { E_long[i] = 1u; E.relong = true; continue; }
        E.buf[s->at] |= (uint16_t)(E.n - s->at - 2u);
        em(OP_BRA(0)); em(OP_NOP);
    }
    if (E.relong) return false;
    bail_tail = E.n;
    em(OP_STL(11, 1, C_BPC)); em(OP_STL(11, 0, C_BINFO));
    em(OP_BRA(4)); em(OP_MOVI(0, 1));
    link_tail = E.n;                                                       /* r0 = lien : cible au debut de la structure */
    em(OP_STL(11, 0, C_LINK));
    npc_tail = E.n;
    em(OP_LDL_AT(0, 0)); em(OP_STL(11, 0, C_NPC));
    em(OP_MOVI(0, 0));
    epi_at = E.n;
    em(OP_STL(11, 14, C_ACC));
    em(0x4f26u); em(OP_POP(14)); em(OP_POP(13)); em(OP_POP(12));
    em(OP_POP(11)); em(OP_POP(10)); em(OP_POP(9));
    em(OP_RTS); em(OP_POP(8));
    if (!pool_flush()) return false;
    for (unsigned i = 0u; i < nstub; i++) {
        Stub *const s = &E.stub[i];
        const size_t from = E_long[i] ? s->at : s->tramp;
        if (E.n - from - 2u > 2040u) { E.too_far = true; return false; }
        E.buf[from] = (uint16_t)OP_BRA(E.n - from - 2u);
        em_cold(s);
        if (E.nlit > E.lit0 && E.n - E.lit[E.lit0].at > 100u && !pool_flush()) return false;
    }
    /* cibles pas encore traduites : retour au dispatcher, qui fera le lien */
    for (unsigned k = 0u; k < E.nexit; k++) {
        E.exit_at[k] = E.n;
        em_lit32(0, link_of(k)); em_goto(link_tail, OP_NOP);
    }
    if (E.fail || !pool_flush() || E.fail) return false;

#ifdef JIT_DEBUG_DUMP
    { extern int printf(const char *, ...); printf("BLOC pc=%08x n=%u cyc=%u:", pc0, n, cyc); for (size_t i = 0; i < E.n; i++) printf(" %04x", E.buf[i]); printf("\n"); }
#endif
    for (unsigned k = 0; k < E.nexit; k++) {
        uint32_t *lp = (uint32_t *)(void *)(E.buf + E.uniq_at[k]);
        *lp = (uint32_t)(uintptr_t)(E.buf + E.exit_at[k]);
        J.links[E.exit_link[k]].lit = lp; J.links[E.exit_link[k]].stub = *lp;
    }
    sync_code(E.buf, E.n * 2u);
    ent->body = (uint32_t)(uintptr_t)(E.buf + body_start);
    ent->fn = (JitFn)(void *)E.buf;
    ent->cycles = (uint16_t)cyc;
    ent->ninsn = (uint8_t)n;
    ent->entld = (uint8_t)entry_ld;
    ent->ldreg = 0u;
    ent->ldslot = 0u;
    J.used_hw += (E.n + 1u) & ~(size_t)1u;                              /* garde 4 octets d'alignement */
    add_meta(m, pc0, entry_ld, E.buf + body_start);
    J.st.code_bytes += (uint32_t)((J.code + J.used_hw) - E.buf) * 2u;

    /* marquer les cases de RAM contenant ce code */
    for (unsigned i = 0u; i < E.ntr; ++i) mark_code(E.tr[i].pc);
    return true;
}

/* Boucle VSync() du kit Sony (libetc), reconnue par sa forme et non par son adresse : elle est dans la plupart des jeux.
 *   do { if (--essais == -1) erreur(); } while (compteur_vblank < a0);     essais = mot de la pile */
static uint32_t probe_wait, probe_backoff, idle_run, idle_left, probe_known[64];
static uint32_t hle_vs_pc[4];
static unsigned hle_vs_n;

static bool hle_vs_match(const PsxMachine *m, uint32_t pc, uint32_t *var, uint32_t *off)
{
    uint32_t w[26], d;
    const uint8_t *p = fetch_ptr(m, pc);
    if (!p || !fetch_ptr(m, pc + sizeof w - 4u)) return false;
    memcpy(w, p, 4u);
    if ((w[0] >> 16) != 0x8fa2u) return false;
    memcpy(w, p, sizeof w);
    if (w[1] || w[2] != 0x2442ffffu || w[3] != (0xafa20000u | (w[0] & 0xffffu)) || w[4] != w[0] || w[5] || (w[6] >> 16) != 0x1443u || w[7]) return false;
    d = (w[6] & 0xffffu) + 7u;                         /* la lecture du compteur : la branche d'erreur, entre les deux, varie selon la version du kit */
    if (d < 18u || d + 5u >= sizeof w / sizeof w[0]) return false;
    if ((w[d] >> 16) != 0x3c02u || (w[d + 1u] >> 16) != 0x8c42u || w[d + 2u] || w[d + 3u] != 0x0044102au ||
        w[d + 4u] != (0x14400000u | ((0u - (d + 5u)) & 0xffffu)) || w[d + 5u]) return false;
    *off = (uint32_t)(int32_t)(int16_t)w[0];
    *var = (w[d] << 16) + (uint32_t)(int32_t)(int16_t)w[d + 1u];
    return true;
}

static inline bool hle_pc(uint32_t pc)
{
    for (unsigned i = 0; i < hle_vs_n; i++) if (hle_vs_pc[i] == pc) return true;
    for (unsigned i = 0; i < native_n; i++) if (natives[i].pc == pc) return true;
    return pc == 0x80054160u || pc == 0x80059d54u || pc == 0x80059dc8u;
}

/* Traduit le plus long bloc possible ; un echec (constantes trop eloignees, trop de sorties) fait retenter plus court. */
static uint32_t noptr_pc[256];
static uint8_t noptr_count[256];
#define NOPTR_MAX 4u
static bool noptr(uint32_t pc) { const unsigned i = (pc >> 2) & 255u; return noptr_pc[i] == pc && noptr_count[i] >= NOPTR_MAX; }

static bool compile(PsxMachine *m, uint32_t pc0, Entry *ent, unsigned entry_ld)
{
    const unsigned links0 = J.nlinks;
    const bool nshare = noptr(pc0);
    uint32_t var, off;
    if (!J.mirror && (m->cpu.gpr[29] & 0x5f800000u) == 0u && (m->cpu.gpr[29] & 0x600000u) != 0u) { J.mirror = true; J.flush_all = true; }
    native_learn(m, pc0);
    if (m->lite && hle_vs_n < 4u && !hle_pc(pc0) && hle_vs_match(m, pc0, &var, &off)) hle_vs_pc[hle_vs_n++] = pc0;
    for (uint32_t len = JIT_MAX_INSNS; len >= 2u; len = len > 8u ? len - 8u : len / 2u) {
        memset(E_long, 0, sizeof E_long); E_far16 = false;
        for (unsigned attempt = 0u; attempt < 5u; ++attempt) {
            if (compile_len(m, pc0, ent, entry_ld, len, nshare)) {
#ifdef JIT_DEBUG_COST
                if (J_ncost < 59999u) J_ncost++;
#endif
                return true;
            }
            J.nlinks = links0;
            if (!E.relong) break;
        }
        if (!E.fail && !E.too_far && !E.relong) return false;          /* rien de traduisible ici : inutile d'insister */
    }
    return false;
}

/* Code froid : un endroit nouveau est d'abord interprete, et traduit apres JIT_WARMUP passages. Traduire coute autant que l'interpreter des
 * dizaines de fois, et ce qui ne sert presque jamais n'occupe plus le tampon (plein, il doit etre vide et tout refait d'un coup). */
#ifndef JIT_WARMUP
#define JIT_WARMUP 8u
#endif
#define HEAT_SIZE 32768u
#define COLD_RUN 32u                 /* instructions interpretees par passage, au plus */
static uint8_t heat[HEAT_SIZE];
static inline uint8_t *heat_of(uint32_t pc) { return &heat[((pc >> 2) ^ (pc >> 15)) & (HEAT_SIZE - 1u)]; }

/* Jusqu'a la premiere branche comprise, avec sa case de delai : s'arreter ailleurs ferait naitre des entrees de blocs inutiles. */
static uint32_t cold_length(const PsxMachine *m, uint32_t pc)
{
    for (uint32_t n = 0u; n < COLD_RUN; ++n) {
        const uint8_t *const p = fetch_ptr(m, pc + 4u * n);
        if (!p) return n ? n : 1u;
        const uint32_t ins = rd32(p), op = ins >> 26, fn = ins & 63u;
        if ((op >= 1u && op <= 7u) || (op == 0u && (fn == 8u || fn == 9u))) return n + 2u;
    }
    return COLD_RUN;
}

static void flush_cache(void)
{
    memset(heat, 0, sizeof heat);
    hle_vs_n = 0u; native_n = 0u;
    memset(J.tbl, 0, sizeof J.tbl);
    memset(J.map, 0, sizeof J.map);
    memset(J.near, 0, sizeof J.near);
    memset(J.jr, 0, sizeof J.jr);
    memset(J.jr_load, 0, sizeof J.jr_load);
    memset(J.links, 0, sizeof J.links);
    J.seg = 0u;
    J.used_hw = 0u; J.end_hw = J.cap_hw / J.nseg & ~(size_t)1u;
    J.nlinks = 0u; J.end_links = LINK_MAX / J.nseg;
    memset(J.page, 0, sizeof J.page);
    J.ndead = 0u; J.flush_all = false;
    J.ctx.acc = 0u; J.ctx.link = 0u; J.ctx.ldinfo = 0u;
    J.m->memory.code_dirty = 0u;
    J.st.flushes++;
}

/* Du code traduit a ete reecrit (nouveau morceau de programme charge, le plus souvent) : seuls les blocs touches sont perimes. */
/* Segment plein : passer au suivant, apres en avoir retire les blocs qui s'y trouvent, les plus anciens. Tout vider obligeait a retraduire d'un coup
 * tout ce que le jeu utilise (plus d'une demi-seconde d'arret). Aucun bloc n'est en cours d'execution ici. */
static void next_segment(void)
{
    const size_t size = J.cap_hw / J.nseg & ~(size_t)1u;
    const unsigned nl = LINK_MAX / J.nseg;
    uint32_t from, to;
    if (J.nseg == 1u) { flush_cache(); return; }
    J.seg = (J.seg + 1u) % J.nseg;
    J.used_hw = J.seg * size; J.end_hw = J.used_hw + size;
    J.nlinks = J.seg * nl; J.end_links = J.nlinks + nl;
    from = (uint32_t)(uintptr_t)(J.code + J.used_hw); to = from + (uint32_t)size * 2u;
    J.st.evictions++;
    for (unsigned i = 0u; i < TBL_SIZE; ++i) if (J.tbl[i].state == 1u && J.tbl[i].body - from < to - from) J.tbl[i].state = 0u;
    memset(&J.links[J.nlinks], 0, nl * sizeof J.links[0]);
    for (unsigned i = 0u; i < LINK_MAX; ++i) {                              /* sauts des autres segments vers celui-ci */
        Link *const l = &J.links[i];
        if (l->lit && *l->lit - from < to - from) { *l->lit = l->stub; sync_code(l->lit, 4u); }
    }
    for (unsigned p = 0u; p < sizeof J.page / sizeof J.page[0]; ++p)
        for (Node **q = &J.page[p]; *q; ) if ((uint32_t)(uintptr_t)*q - from < to - from) *q = (*q)->next; else q = &(*q)->next;
    memset(J.jr, 0, sizeof J.jr);
    memset(J.jr_load, 0, sizeof J.jr_load);
    J.ctx.link = 0u;
}
static void invalidate_code(PsxMachine *m)
{
    const uint32_t low = m->memory.code_low & ~3u, high = (m->memory.code_high | 3u) & (PSX_RAM_SIZE - 1u);
    m->memory.code_dirty = 0u;
    for (uint32_t p = low >> 8u; p <= high >> 8u; ++p) for (const Node *q = J.page[p]; q; q = q->next) {
        Meta *const t = q->meta;
        bool hit = false;
        if (t->dead) continue;
        for (unsigned k = 0u; k < t->nrun && !hit; ++k) hit = t->run[k].low <= high && t->run[k].high >= low;
        if (!hit) continue;
        patch_stale(t);
        t->dead = 1u; J.ndead++;
        {
            Entry *const e = tbl_find(t->pc, t->entld);
            if (e->pc == t->pc && e->entld == t->entld && e->state == 1u && e->body == (uint32_t)(uintptr_t)t->body) e->state = 0u;
        }
    }
    for (uint32_t w = low >> 2u; w <= high >> 2u; ++w) {
        if ((w & 3u) == 0u && w + 3u <= high >> 2u) { J.map[w >> 2u] = 0u; w += 3u; }
        else J.map[w >> 2u] &= (uint8_t)~(1u << (w & 3u));
    }
    for (unsigned i = 0u; i < hle_vs_n; ) {
        const uint32_t off = hle_vs_pc[i] & (PSX_RAM_SIZE - 1u);
        if (off <= high && off + 96u > low) hle_vs_pc[i] = hle_vs_pc[--hle_vs_n]; else ++i;
    }
    for (unsigned i = 0u; i < native_n; ) {
        bool hit = false;
        for (unsigned n = 0u; n < PSX_NATIVE_SPANS && natives[i].span[n].from != 0u; ++n) {
            const uint32_t from = natives[i].span[n].from & (PSX_RAM_SIZE - 1u);
            if (from <= high && from + (natives[i].span[n].to - natives[i].span[n].from) > low) hit = true;
        }
        if (hit) natives[i] = natives[--native_n]; else ++i;
    }
    J.st.invalidations++;
    /* du code nouveau : lui aussi doit faire ses preuves avant d'etre traduit */
    if (high - low >= 2048u) for (uint32_t a = low; a <= high; a += 4u) *heat_of(0x80000000u | a) = 0u;
}

/* Une entree « rien a traduire ici » reste valable tant que ces mots et le coprocesseur ne changent pas. */
static uint32_t dead_end_key(const PsxMachine *m, uint32_t pc)
{
    const uint8_t *const a = fetch_ptr(m, pc), *const b = fetch_ptr(m, pc + 4u);
    return (a ? rd32(a) : 0u) ^ (b ? rd32(b) * 31u : 0u) ^ (m->cop0_status & 0x40000000u);
}

/* ------------------------------------------------------------------------------------------------ */
/* Dispatcher                                                                                          */

#ifdef JIT_DEBUG_HIST
uint32_t J_hist[132];
#endif
/* Une adresse preparee pour plusieurs acces ne visait pas la memoire (peripherique) : si ce bloc insiste, il est refait avec des acces isoles,
 * et l'ancien y renvoie (d'autres blocs peuvent y etre deja relies). */
static void noptr_seen(PsxMachine *m, uint32_t pc)
{
    const unsigned i = (pc >> 2) & 255u;
    Entry *e;
    uint16_t *o;
    if (noptr_pc[i] != pc) { noptr_pc[i] = pc; noptr_count[i] = 0u; }
    if (noptr_count[i] >= NOPTR_MAX || ++noptr_count[i] < NOPTR_MAX) return;
    e = tbl_find(pc, 0u);
    if (!has_room()) { next_segment(); e = tbl_find(pc, 0u); }
    if (e->pc != pc || e->state != 1u || e->entld != 0u) return;                 /* parti entre-temps : la prochaine traduction en tiendra compte */
    o = (uint16_t *)(uintptr_t)e->body;
    if (!compile(m, pc, e, 0u)) { J.flush_all = true; return; }
    patch_jump(o, (uint16_t *)(uintptr_t)e->body);
    J.st.blocks_compiled++;
}

bool psx_jit_available(void) { return true; }

bool psx_jit_init(PsxMachine *m, void *code_buffer, size_t code_size)
{
    if (!m || !code_buffer || code_size < 65536u || ((uintptr_t)code_buffer & 3u)) return false;
    memset(&J, 0, sizeof J);
    /* un autre jeu a pu tourner avant : oublier ce qui avait ete reconnu dans son code */
    memset(&idle_io, 0, sizeof idle_io);
    memset(probe_known, 0, sizeof probe_known);
    memset(hle_vs_pc, 0, sizeof hle_vs_pc);
    memset(noptr_pc, 0, sizeof noptr_pc);
    memset(noptr_count, 0, sizeof noptr_count);
    probe_wait = probe_backoff = idle_run = idle_left = 0u;
    hle_vs_n = 0u;
    idle_wanted = flush_wanted = false;
    m->fast_timing = true;
    J.m = m;
    J.code = (uint16_t *)code_buffer;
    J.cap_hw = code_size / 2u;
    J.nseg = (unsigned)(J.cap_hw / 65536u); if (J.nseg > SEG_MAX) J.nseg = SEG_MAX; if (J.nseg == 0u) J.nseg = 1u;
    J.end_hw = J.cap_hw / J.nseg & ~(size_t)1u; J.end_links = LINK_MAX / J.nseg;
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
    for (unsigned i = 0u; i < native_n; ++i) if (natives[i].pc == pc) {
        uint32_t next, low, high;
        if (c->load_delay_pending || !psx_native_run(m, &natives[i], &next, cyc, &low, &high)) return false;
        for (uint32_t p = low >> 8u; p <= high >> 8u && p < PSX_RAM_SIZE >> 8u; ++p) if (J.near[p])       /* polygones poses la ou il y avait du code ? */
            for (uint32_t a = p << 8u; a < (p + 1u) << 8u; a += 4u) if (a >= (low & ~3u) && a < high) dreampsx_h_code_hit(a);
        c->pc = next; c->next_pc = next + 4u;
        *ins = *cyc / 2u;
        return true;
    }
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
        if (J.flush_all) flush_cache();
        if (m->memory.code_dirty) { invalidate_code(m); if (J.flush_all) flush_cache(); }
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
            uint32_t room = room64 > 0x7fffffffu ? 0x7fffffffu : (uint32_t)room64;
            Entry *e;
            bool jumped = true;
            for (;;) {
                if (fpend >= room || fsince >= batch || m->memory.code_dirty || J.flush_all || idle_wanted || flush_wanted) break;
                e = tbl_find(fpc, 0u);
                if (e->pc != fpc || e->state != 1u || e->entld != 0u || (e->hle && m->lite)) break;
                if (jumped) {
                    JrSlot *const js = &J.jr[JR_INDEX(fpc)];
                    js->pc = fpc; js->body = e->body;
                }
                uint32_t lim = batch - fsince, lim2 = room - fpend;
                if (lim2 < lim) lim = lim2;
                J.ctx.lim = lim << ACC_SHIFT;
                J.base = fpend; J.flushed = 0u;
#ifdef JIT_HOT
                { extern unsigned long hot_pc[1u << 22]; hot_pc[((fpc >> 2) & 0xfffffu) | ((fpc >> 31) << 20)]++; }
#endif
                const uint32_t frc = e->fn(c->gpr, RAM_ARG(m), &J.ctx);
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
                const uint32_t cyc_ = acc >> ACC_SHIFT, nin_ = acc & ((1u << ACC_SHIFT) - 1u);
                fpc = J.ctx.next_pc;
                fpend += cyc_ - J.flushed; room = room > J.flushed ? room - J.flushed : 0u; fsince += cyc_; fins += nin_;
                if (m->gte.busy_cycles) psx_gte_advance_cycles(&m->gte, cyc_);
                jumped = lk == 0u;
                if (lk) {
                    Link *L = (Link *)(uintptr_t)lk;
                    Entry *B = tbl_find(fpc, 0u);
                    if (L->lit && *L->lit == L->stub && L->target == fpc && !(m->lite && hle_pc(fpc)) && B->pc == fpc && B->state == 1u && B->entld == 0u) {
                        *L->lit = B->body; sync_code(L->lit, 4u); J.st.links++;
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

        if (!step_only && !bounded && m->lite && !m->defer_advance && JIT_WARMUP != 0u && (pc & 0x1fffffffu) < PSX_RAM_MIRROR_END &&
            !(ent->state != 0u && ent->pc == pc && ent->entld == entry_ld) && !hle_pc(pc)) {
            uint8_t *const h = heat_of(pc);
            if (*h < JIT_WARMUP) {
                uint32_t d = 0u;
                ++*h;
                FLUSH();
                const uint64_t at = m->elapsed_system_cycles;
                if (!psx_fast_run_ex(m, 0x7fffffffu, cold_length(m, pc), &d)) return false;
                insns += d ? d : 1u;
                since_flush += (uint32_t)(m->elapsed_system_cycles - at);
                continue;
            }
        }

        if (!step_only) {
            if (ent->state == 0u || ent->pc != pc || ent->entld != entry_ld || (ent->state == 2u && ent->body != dead_end_key(m, pc))) {
                if (!has_room()) { next_segment(); ent = tbl_find(pc, entry_ld); }
                ent->pc = pc;
                ent->entld = (uint8_t)entry_ld;
                const uint32_t t3_ = JNOW();
                if (compile(m, pc, ent, entry_ld)) { ent->state = 1u; ent->hle = hle_pc(pc); J.st.blocks_compiled++; fresh = true; }
                else { ent->state = 2u; ent->body = dead_end_key(m, pc); }
                J.st.us_compile += JNOW() - t3_;
            }
            if (ent->state != 1u) step_only = true;
            else if (entry_ld && !(pc & 0x03e00000u) && !hle_pc(pc)) {
                JrSlot *const js = &J.jr_load[JR_INDEX(pc)];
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
            J.ctx.lim = lim << ACC_SHIFT;
            J.base = pending; J.flushed = 0u;
        }
        rc = ent->fn(c->gpr, RAM_ARG(m), &J.ctx);
        const uint32_t tl3_ = JNOW();
        J.st.us_first += tl3_ - tf_;
        J.st.block_runs++;
run_done:
        {
            const uint32_t acc = J.ctx.acc;
            const uint32_t cyc_acc = acc >> ACC_SHIFT, nin_acc = acc & ((1u << ACC_SHIFT) - 1u), ldi = J.ctx.ldinfo;
            J.ctx.acc = 0u; J.ctx.link = 0u; J.ctx.ldinfo = 0u;
            pending += cyc_acc - J.flushed; since_flush += cyc_acc; insns += nin_acc;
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
                if (J.ctx.noptr) { noptr_seen(m, J.ctx.noptr); J.ctx.noptr = 0u; }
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
