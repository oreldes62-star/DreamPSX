#include "dreampsx/jit.h"
#include "dreampsx/fast_cpu.h"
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
 *   r8 = &gpr[0], r9 = &gpr[16], r10 = ram, r11 = ctx (registres sauvegardes : r8-r11)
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
} JitCtx;

enum { C_NPC = 0, C_CYC = 1, C_BPC = 2, C_BINFO = 3, C_DIRTY = 4, C_SLOT = 5, C_CMAP = 7, C_LIM = 8, C_ACC = 9, C_LINK = 10, C_LDI = 11 };

typedef uint32_t (*JitFn)(uint32_t *, uint8_t *, JitCtx *);

#define JIT_MAX_INSNS 8u
#ifndef JIT_BATCH_CYCLES
#define JIT_BATCH_CYCLES PSX_FAST_BATCH_CYCLES
#endif
#define TBL_SIZE 16384u
#define MAP_SIZE (PSX_RAM_SIZE >> 8)

typedef struct { uint32_t pc; JitFn fn; uint16_t cycles; uint8_t ninsn; uint8_t state; uint8_t ldreg, ldslot; uint8_t entld; uint32_t body; } Entry;   /* state 1 = bloc, 2 = aucun */

/* Disposition memoire : les donnees ecrites en permanence (ctx, compteurs) sont isolees sur leurs propres pages de 4 Kio,
 * jamais voisines du tampon de code. Sous Flycast (et tout emulateur qui detecte le code auto-modifiable par page), une ecriture
 * sur une page contenant du code deja traduit declenche une invalidation tres couteuse. */
typedef struct { uint32_t target; uint32_t *lit; uint32_t done; } Link;
#define LINK_MAX 24576u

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
} J __attribute__((aligned(4096)));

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
typedef struct { size_t bra_at; uint32_t pc, info; } Stub;
typedef struct { bool valid; uint8_t reg, slot; } Pend;

static struct {
    uint16_t *buf;
    size_t n, cap;
    bool fail;
    Lit lit[96];  unsigned nlit;
    size_t uniq_at[4];
    size_t rbra[4]; unsigned nrbra;
    Stub stub[16]; unsigned nstub;
    bool in_delay;
} E;

static void em(unsigned op) { if (E.n >= E.cap) { E.fail = true; return; } E.buf[E.n++] = (uint16_t)op; }

static void em_lit32(unsigned reg, uint32_t v)
{
    if (E.nlit >= 96u) { E.fail = true; return; }
    E.lit[E.nlit++] = (Lit){ E.n, v, true, 0u };
    em(OP_LITL(reg));
}
static void em_lit16(unsigned reg, int32_t v)
{
    if (E.nlit >= 96u) { E.fail = true; return; }
    E.lit[E.nlit++] = (Lit){ E.n, (uint32_t)v & 0xffffu, false, 0u };
    em(OP_LITW(reg));
}

static void em_lit32_uniq(unsigned reg, unsigned id)
{
    if (E.nlit >= 96u) { E.fail = true; return; }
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
static void ldg(unsigned host, unsigned g)
{
    if (g == 0u) em(OP_MOVI(host, 0));
    else if (g < 16u) em(OP_LDL(host, 8, g));
    else em(OP_LDL(host, 9, g - 16u));
}
static void stg(unsigned g, unsigned host)
{
    if (g == 0u) return;
    if (g < 16u) em(OP_STL(8, host, g));
    else em(OP_STL(9, host, g - 16u));
}

/* Garde : apres un test positionnant T. ok_if_t : T=1 signifie "tout va bien". Sinon on saute vers un stub d'abandon. */
static void em_guard(bool ok_if_t, uint32_t pc, uint32_t ndone, uint32_t cyc, const Pend *p)
{
    if (E.nstub >= 16u) { E.fail = true; return; }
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

typedef enum { K_UNSUP, K_ALU, K_ALU_TRAP, K_LOAD, K_STORE, K_BRANCH } Kind;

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
        case 0x21: case 0x23: case 0x24: case 0x25: case 0x26: case 0x27: case 0x2a: case 0x2b: return K_ALU;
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
            ldg(1, rt);
            if (fn == 0x03u) { if (sh) { em(OP_MOVI(2, -(int)sh)); em(OP_SHAD(1, 2)); } }
            else em_shift_const(1, fn == 0x00u, sh);
            stg(rd, 1); return;
        case 0x04: case 0x06: case 0x07:                                 /* SLLV SRLV SRAV */
            if (rd == 0u) return;
            ldg(1, rt); ldg(2, rs); em(OP_MOVI(3, 31)); em(OP_AND(2, 3));
            if (fn != 0x04u) em(OP_NEG(2, 2));
            em(fn == 0x07u ? OP_SHAD(1, 2) : OP_SHLD(1, 2));
            stg(rd, 1); return;
        case 0x20: case 0x22: case 0x21: case 0x23:                      /* ADD SUB ADDU SUBU */
            ldg(1, rs); ldg(2, rt);
            if (fn == 0x20u || fn == 0x22u) { em_addsub_checked(fn == 0x22u); em_guard(true, pc, ndone, cyc, pend); }
            else em(fn == 0x21u ? OP_ADD(1, 2) : OP_SUB(1, 2));
            stg(rd, 1); return;
        case 0x24: case 0x25: case 0x26: case 0x27:
            if (rd == 0u) return;
            ldg(1, rs); ldg(2, rt);
            em(fn == 0x24u ? OP_AND(1, 2) : (fn == 0x25u || fn == 0x27u) ? OP_OR(1, 2) : OP_XOR(1, 2));
            if (fn == 0x27u) em(OP_NOT(1, 1));
            stg(rd, 1); return;
        case 0x2a: case 0x2b:                                            /* SLT SLTU : rs < rt  <=>  rt > rs */
            if (rd == 0u) return;
            ldg(1, rs); ldg(2, rt);
            em(fn == 0x2au ? OP_CMPGT(2, 1) : OP_CMPHI(2, 1)); em(OP_MOVT(1));
            stg(rd, 1); return;
        default: return;
        }
    }
    switch (op) {
    case 0x08:                                                           /* ADDI (piege au depassement) */
        ldg(1, rs); em_const(2, (uint32_t)simm); em_addsub_checked(false); em_guard(true, pc, ndone, cyc, pend);
        stg(rt, 1); return;
    case 0x09:                                                           /* ADDIU */
        if (rt == 0u) return;
        if (rs == 0u) { em_const(1, (uint32_t)simm); stg(rt, 1); return; }
        ldg(1, rs);
        if (simm >= -128 && simm <= 127) { if (simm) em(OP_ADDI(1, simm)); }
        else { em_lit16(2, simm); em(OP_ADD(1, 2)); }
        stg(rt, 1); return;
    case 0x0a: case 0x0b:                                                /* SLTI SLTIU : rs < imm <=> imm > rs */
        if (rt == 0u) return;
        ldg(1, rs); em_const(2, (uint32_t)simm);
        em(op == 0x0au ? OP_CMPGT(2, 1) : OP_CMPHI(2, 1)); em(OP_MOVT(1));
        stg(rt, 1); return;
    case 0x0c: case 0x0d: case 0x0e:                                     /* ANDI ORI XORI */
        if (rt == 0u) return;
        ldg(1, rs);
        if (uimm < 128u) em(OP_MOVI(2, (int)uimm));
        else if (uimm < 32768u) em_lit16(2, (int32_t)uimm);
        else em_lit32(2, uimm);
        em(op == 0x0cu ? OP_AND(1, 2) : op == 0x0du ? OP_OR(1, 2) : OP_XOR(1, 2));
        stg(rt, 1); return;
    case 0x0f:                                                           /* LUI */
        if (rt == 0u) return;
        em_const(1, uimm << 16); stg(rt, 1); return;
    default: return;
    }
}

/* Adresse effective dans r0 + garde d'alignement/plage (RAM seulement). Retourne apres le "bt ok". */
static void em_address(uint32_t ins, uint32_t pc, unsigned align_bits, uint32_t ndone, uint32_t cyc, const Pend *pend)
{
    const uint32_t rs = (ins >> 21) & 31u;
    const int32_t simm = (int16_t)ins;
    ldg(0, rs);
    if (simm) {
        if (simm >= -128 && simm <= 127) em(OP_ADDI(0, simm));
        else { em_lit16(2, simm); em(OP_ADD(0, 2)); }
    }
    em_lit32(2, 0x5f800000u | align_bits);        /* bit 30 : exclut 0x4... 0x6... (non decodes) et kseg2 */
    em(OP_TST(2, 0));
    em_guard(true, pc, ndone, cyc, pend);                 /* T=1 : dans la RAM (miroirs compris) et aligne */
    em_lit32(2, PSX_RAM_SIZE - 1u);
    em(OP_AND(0, 2));
}

/* ------------------------------------------------------------------------------------------------ */
/* Compilation d'un bloc                                                                               */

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
    if (k == K_LOAD) {
        const unsigned align = (op == 0x23u) ? 3u : (op == 0x21u || op == 0x25u) ? 1u : 0u;
        em_address(ins, pc, align, n, *cyc, pend);
        switch (op) {
        case 0x23: em(OP_LDL_R0(1, 10)); break;
        case 0x21: em(OP_LDW_R0(1, 10)); break;
        case 0x25: em(OP_LDW_R0(1, 10)); em(OP_EXTUW(1, 1)); break;
        case 0x20: em(OP_LDB_R0(1, 10)); break;
        default:   em(OP_LDB_R0(1, 10)); em(OP_EXTUB(1, 1)); break;
        }
        Pend np_ = { false, 0u, 0u };
        if (rt) { np_.valid = true; np_.reg = (uint8_t)rt; np_.slot = *next_slot; *next_slot ^= 1u; em(OP_STL(11, 1, C_SLOT + np_.slot)); }
        if (pend->valid && pend->reg != 0u) { em(OP_LDL(1, 11, C_SLOT + pend->slot)); stg(pend->reg, 1); }
        *pend = np_;
        *cyc += 2u;
        return;
    }
    if (k == K_STORE) {
        const unsigned align = (op == 0x2bu) ? 3u : (op == 0x29u) ? 1u : 0u;
        ldg(1, rt);                                                /* valeur (r1) preservee pendant le calcul d'adresse */
        em_address(ins, pc, align, n, *cyc, pend);
        em(op == 0x2bu ? OP_STL_R0(10, 1) : op == 0x29u ? OP_STW_R0(10, 1) : OP_STB_R0(10, 1));
        /* ce bloc de 256 octets contient-il du code traduit ? */
        em(OP_LDL(2, 11, C_CMAP));
        em(OP_SHLR8(0));
        em(OP_LDB_R0(3, 2));
        em(OP_TST(3, 3));
        em(OP_BT(3));
        em(OP_MOVI(3, 1));
        em(OP_STL(11, 3, C_DIRTY));
        em(OP_MOVI(3, 0));
        em(OP_STL(11, 3, C_LIM));          /* code modifie : le chainage s'arrete a la fin de ce bloc */
    } else {
        em_alu(ins, pc, n, *cyc, pend);
    }
    if (pend->valid) {
        if (pend->reg != dst) { em(OP_LDL(1, 11, C_SLOT + pend->slot)); stg(pend->reg, 1); }
        pend->valid = false;
    }
    *cyc += 1u;
}

/* Emet un bloc a partir de pc. Retourne false si rien de traduisible. */
static bool compile(PsxMachine *m, uint32_t pc0, Entry *ent, unsigned entry_ld)
{
    memset(&E, 0, sizeof E);
    E.buf = J.code + J.used_hw;
    E.cap = J.cap_hw - J.used_hw;
    if (E.cap < 600u) return false;                                  /* demande de vidage par l'appelant */

    uint32_t pc = pc0, n = 0u, cyc = 0u;
    /* entree avec un chargement en attente (registre entry_ld, valeur dans ctx->slot[0]) : il devient visible apres la 1re instruction */
    Pend pend = { entry_ld != 0u, (uint8_t)entry_ld, 0u };
    uint8_t next_slot = entry_ld ? 1u : 0u;
    bool ended_by_branch = false;
    uint32_t tg[2] = { 0u, 0u }; unsigned ntg = 0u;
    E.nrbra = 0u;

    /* prologue */
    em(OP_PUSH(8)); em(OP_PUSH(9)); em(OP_PUSH(10)); em(OP_PUSH(11));
    em(OP_MOV(8, 4)); em(OP_MOV(9, 4)); em(OP_ADDI(9, 64)); em(OP_MOV(10, 5)); em(OP_MOV(11, 6));
    const size_t body_start = E.n;

    while (n < JIT_MAX_INSNS) {
        const uint8_t *ip = fetch_ptr(m, pc);
        if (!ip) break;
        const uint32_t ins = rd32(ip);
        const Kind k = kind_of(ins);
        if (k == K_UNSUP) break;
        const uint32_t rs = (ins >> 21) & 31u, rt = (ins >> 16) & 31u, rd = (ins >> 11) & 31u;
        const uint32_t op = ins >> 26;
        const unsigned dst = dest_of(ins);

        if (k == K_BRANCH) {
            /* la branche + son delai doivent tenir dans le bloc ; le delai doit etre un calcul sans piege */
            if (n + 2u > JIT_MAX_INSNS) break;
            const uint8_t *dp = fetch_ptr(m, pc + 4u);
            if (!dp) break;
            const uint32_t dins = rd32(dp);
            const Kind dk = kind_of(dins);
            if (dk == K_UNSUP || dk == K_BRANCH) break;
            const uint32_t tk = pc + 4u + ((uint32_t)(int32_t)(int16_t)ins << 2);
            const uint32_t nt = pc + 8u;
            const uint32_t cyc_here = cyc, n_here = n;

            if (op == 0x02u || op == 0x03u) {                         /* J JAL */
                tg[0] = ((pc + 4u) & 0xf0000000u) | ((ins & 0x03ffffffu) << 2); ntg = 1u;
                em_const(0, ((pc + 4u) & 0xf0000000u) | ((ins & 0x03ffffffu) << 2));
                em(OP_STL(11, 0, C_NPC));
                if (op == 0x03u) { em_const(2, pc + 8u); stg(31, 2); }
            } else if (op == 0x00u) {                                  /* JR JALR */
                ldg(0, rs);
                em(OP_TSTI0(3));
                em_guard(true, pc, n_here, cyc_here, &pend);
                em(OP_STL(11, 0, C_NPC));
                if ((ins & 63u) == 0x09u && rd) { em_const(2, pc + 8u); stg(rd, 2); }
            } else {                                                   /* branches conditionnelles */
                bool taken_if_t;
                tg[0] = tk; tg[1] = nt; ntg = 2u;
                if (op == 0x04u || op == 0x05u) {
                    ldg(1, rs); ldg(2, rt); em(OP_CMPEQ(2, 1));
                    taken_if_t = (op == 0x04u);
                } else if (op == 0x01u) {
                    ldg(1, rs); em(OP_CMPPZ(1));                        /* T = rs >= 0 */
                    taken_if_t = ((rt & 1u) != 0u);                     /* BGEZ(AL) : pris si T ; BLTZ(AL) : pris si !T */
                } else {
                    ldg(1, rs); em(OP_CMPPL(1));                        /* T = rs > 0 */
                    taken_if_t = (op == 0x07u);                         /* BGTZ : pris si T ; BLEZ : pris si !T */
                }
                em_const(3, nt);
                /* si "pris si T" : on saute par-dessus le remplacement quand T=0 */
                const size_t br = E.n;
                em(taken_if_t ? OP_BF(0) : OP_BT(0));
                const size_t before = E.n;
                em_const(3, tk);
                const size_t after = E.n;
                (void)before;
                if (E.n < E.cap) E.buf[br] = (uint16_t)((taken_if_t ? OP_BF(0) : OP_BT(0)) | ((unsigned)(after - br - 2) & 0xffu));
                em(OP_STL(11, 3, C_NPC));
                if (op == 0x01u && rt >= 16u) { em_const(2, pc + 8u); stg(31, 2); }
            }
            cyc += 1u; n += 1u;
            /* chargement en attente : devient visible avant le delai (fin de l'instruction de branche) */
            if (pend.valid) {
                if (pend.reg != dst) { em(OP_LDL(1, 11, C_SLOT + pend.slot)); stg(pend.reg, 1); }
                pend.valid = false;
            }
            /* delai : l'abandon dans le delai laisse le coeur precis en "delai de branchement" (voir psx_jit_run_ex) */
            E.in_delay = true;
            em_plain(dins, pc + 4u, dk, n, &cyc, &pend, &next_slot);
            E.in_delay = false;
            n += 1u;
            pc += 8u;
            ended_by_branch = true;
            break;
        }

        em_plain(ins, pc, k, n, &cyc, &pend, &next_slot);
        n += 1u; pc += 4u;
    }
    (void)body_start;

    if (n == 0u || E.fail) return false;

    /* sortie normale */
    if (!ended_by_branch) { em_const(0, pc); em(OP_STL(11, 0, C_NPC)); tg[0] = pc; ntg = 1u; }
    /* cumul (cycles<<12 | instructions) ; le dispatcher le relit au retour */
    em(OP_LDL(1, 11, C_ACC)); em_lit32(2, (cyc << 12) | n); em(OP_ADD(1, 2)); em(OP_STL(11, 1, C_ACC));
    uint32_t lnk[2] = { 0u, 0u }; size_t lnk_stub_n = 0u;
    if (pend.valid) {
        em(OP_MOVI(0, (int)((unsigned)pend.reg | ((unsigned)pend.slot << 5))));
        em(OP_STL(11, 0, C_LDI));
        ntg = 0u;
    }
    if (ntg && J.nlinks + ntg <= LINK_MAX && E.nrbra < 4u) {
        em(OP_LDL(2, 11, C_LIM)); em(OP_CMPHS(1, 2));
        em(OP_BF(1)); E.rbra[E.nrbra++] = E.n; em(OP_BRA(0)); em(OP_MOVI(0, 0));   /* budget epuise : retour au dispatcher */
        if (ntg == 2u) {
            em(OP_LDL(1, 11, C_NPC)); em_const(2, tg[0]); em(OP_CMPEQ(2, 1)); em(OP_BF(2));
        }
        for (unsigned k = 0; k < ntg; k++) {
            lnk[k] = J.nlinks++;
            J.links[lnk[k]].target = tg[k]; J.links[lnk[k]].lit = NULL; J.links[lnk[k]].done = 0u;
            em_lit32_uniq(0, k); em(OP_JMP(0)); em(OP_NOP);
        }
        lnk_stub_n = ntg;
    }
    em(OP_MOVI(0, 0));
    const size_t epi = E.n;
    em(OP_POP(11)); em(OP_POP(10)); em(OP_POP(9)); em(OP_POP(8));
    em(OP_RTS); em(OP_NOP);
    for (unsigned i = 0; i < E.nrbra; i++) E.buf[E.rbra[i]] = (uint16_t)OP_BRA((unsigned)(epi - E.rbra[i] - 2u) & 0xfffu);
    size_t lstub_at[2] = { 0u, 0u };
    for (unsigned k = 0; k < lnk_stub_n; k++) {
        lstub_at[k] = E.n;
        em_lit32(0, (uint32_t)(uintptr_t)&J.links[lnk[k]]); em(OP_STL(11, 0, C_LINK));
        em(OP_BRA((unsigned)(epi - E.n - 2u) & 0xfffu));
        em(OP_MOVI(0, 0));
    }

    /* stubs d'abandon */
    for (unsigned i = 0; i < E.nstub; i++) {
        const size_t here = E.n;
        E.buf[E.stub[i].bra_at] = (uint16_t)OP_BRA((unsigned)(here - E.stub[i].bra_at - 2u) & 0xfffu);
        em_lit32(0, E.stub[i].pc); em(OP_STL(11, 0, C_BPC));
        em_lit32(0, E.stub[i].info); em(OP_STL(11, 0, C_BINFO));
        em(OP_BRA((unsigned)(epi - E.n - 2u) & 0xfffu));
        em(OP_MOVI(0, 1));
    }

    /* literaux : alignes sur 4 octets, apres tout le code (jamais atteints par l'execution) */
    if (((uintptr_t)(E.buf + E.n)) & 2u) em(OP_NOP);
    size_t pool32_at[64]; unsigned np32 = 0;
    for (unsigned i = 0; i < E.nlit; i++) {
        if (!E.lit[i].is32) continue;
        size_t at = 0; bool found = false;
        if (E.lit[i].uniq) {
            if (E.n + 2u > E.cap) return false;
            at = E.n; memset(E.buf + E.n, 0, 4); E.n += 2u; E.uniq_at[E.lit[i].uniq - 1u] = at;
            const uintptr_t instr_ = (uintptr_t)(E.buf + E.lit[i].at);
            const intptr_t d_ = ((intptr_t)(uintptr_t)(E.buf + at) - (intptr_t)((instr_ & ~(uintptr_t)3u) + 4u)) / 4;
            if (d_ < 0 || d_ > 255) return false;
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
        if (d < 0 || d > 255) return false;
        E.buf[E.lit[i].at] |= (uint16_t)d;
    }
    for (unsigned i = 0; i < E.nlit; i++) {
        if (E.lit[i].is32) continue;
        if (E.n + 1u > E.cap) return false;
        const size_t at = E.n; E.buf[E.n++] = (uint16_t)E.lit[i].val;
        const intptr_t d = ((intptr_t)(uintptr_t)(E.buf + at) - (intptr_t)((uintptr_t)(E.buf + E.lit[i].at) + 4u)) / 2;
        if (d < 0 || d > 255) return false;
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

    /* marquer les blocs de 256 octets de RAM contenant ce code */
    for (uint32_t a = pc0; a < pc; a += 4u) {
        const uint32_t phys = a & 0x1fffffffu;
        if (phys < PSX_RAM_MIRROR_END) J.map[(phys & (PSX_RAM_SIZE - 1u)) >> 8] = 1u;
    }
    return true;
}

static void flush_cache(void)
{
    memset(J.tbl, 0, sizeof J.tbl);
    memset(J.map, 0, sizeof J.map);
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
    m->fast_timing = true;
    J.m = m;
    J.code = (uint16_t *)code_buffer;
    J.cap_hw = code_size / 2u;
    J.ctx.codemap = (uint32_t)(uintptr_t)J.map;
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

enum { HLE_NONE = 0, HLE_DELAY = 1, HLE_POLL = 2, HLE_VSYNC = 3 };

static const uint32_t hle_sig_delay[13] = { 0x0, 0xfc080, 0x30fc023, 0xafb80000, 0x8fb90004, 0x0, 0x27280001, 0xafa80004, 0x8fa90004, 0x0, 0x292100f0, 0x1420fff4, 0x8faf0000 };
static const uint32_t hle_sig_poll[6] = { 0x8cac0000, 0x0, 0x6c6826, 0x1a27024, 0x11c0fffb, 0x0 };
static const uint32_t hle_sig_vs1[6] = { 0x8fa2001c, 0x8fb8001c, 0x0, 0x2719ffff, 0x14400008, 0xafb9001c };
static const uint32_t hle_sig_vs2[6] = { 0x3c088008, 0x8d089d9c, 0x0, 0x0105082a, 0x1420ffee, 0x0 };

static inline bool hle_pc(uint32_t pc) { return pc == 0x80054160u || pc == 0x80059d54u || pc == 0x80059dc8u; }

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
        *cyc = (uint32_t)k * 18u; *ins = (uint32_t)k * 13u;
        return true;
    }
    if (pc == 0x80059d54u) {
        if (!hle_sig(m, pc, hle_sig_poll, 6)) return false;
        const uint32_t *w = hle_ram(m, g[5]);
        if (!w) return false;
        const uint32_t mem = *w;
        if (((g[3] ^ mem) & g[2]) != 0u) return false;        /* la condition est deja remplie : la boucle sort normalement */
        const uint32_t n = budget / 8u;
        if (n < 2u) return false;
        g[12] = mem; g[13] = g[3] ^ mem; g[14] = 0u;
        *cyc = n * 8u; *ins = n * 6u;
        return true;                                           /* pc inchange : on reste en attente */
    }
    if (pc == 0x80059dc8u) {
        if (!hle_sig(m, pc, hle_sig_vs1, 6) || !hle_sig(m, 0x80059dfcu, hle_sig_vs2, 6)) return false;
        uint32_t *cp = hle_ram(m, g[29] + 28u), *vp = hle_ram(m, 0x80079d9cu);
        if (!cp || !vp) return false;
        const uint32_t cv = *cp, V = *vp;
        if (!((int32_t)V < (int32_t)g[5]) || cv < 2u) return false;
        uint32_t n = budget / 16u;
        if (n > cv - 1u) n = cv - 1u;
        if (n < 1u) return false;
        *cp = cv - n;
        g[2] = cv - n + 1u; g[24] = cv - n + 1u; g[25] = cv - n; g[8] = V; g[1] = 1u;
        *cyc = n * 16u; *ins = n * 12u;
        return true;
    }
    return false;
}

bool psx_jit_run_ex(PsxMachine *m, uint32_t cycles, uint32_t max_instructions, uint32_t *instructions_done)
{
    if (!m || !J.ready || m != J.m) return psx_fast_run_ex(m, cycles, max_instructions, instructions_done);
    PsxCpu *c = &m->cpu;
    const uint64_t target = m->elapsed_system_cycles + cycles;
    const bool bounded = max_instructions != 0xffffffffu;
    uint32_t pending = 0u, since_flush = 0u, insns = 0u;
    bool force_step = false;
    Entry *ent = NULL;
    uint32_t rc = 0u;
    if (instructions_done) *instructions_done = 0u;

#define FLUSH() do { uint32_t c_ = pending; pending = 0u; if (c_) { const uint32_t t_ = JNOW(); if (m->debug_noadv) m->elapsed_system_cycles += c_; else if (!psx_machine_advance_system_cycles(m, c_)) return false; J.st.us_adv += JNOW() - t_; } } while (0)

    while (m->elapsed_system_cycles + pending < target && (!bounded || insns < max_instructions)) {
        const uint32_t tl0_ = JNOW();
        if (m->memory.code_dirty) flush_cache();

        if (since_flush >= JIT_BATCH_CYCLES) {
            since_flush = 0u;
            FLUSH();
            const uint32_t ti_ = JNOW();
            psx_machine_refresh_interrupts(m);
            J.st.us_compile += JNOW() - ti_;
            if (!c->delay_slot_pending && psx_machine_interrupt_eligible(m)) {
                const uint32_t te_ = JNOW();
                if (!psx_machine_step(m)) return false;
                J.st.us_top += JNOW() - te_;
                insns++;
                continue;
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
            for (;;) {
                if (fpend >= room || fsince >= JIT_BATCH_CYCLES || m->memory.code_dirty) break;
                if (m->lite && hle_pc(fpc)) break;
                e = &J.tbl[(fpc >> 2) & (TBL_SIZE - 1u)];
                if (e->pc != fpc || e->state != 1u || e->entld != 0u) break;
                uint32_t lim = JIT_BATCH_CYCLES - fsince, lim2 = room - fpend;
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
                if (lk) {
                    Link *L = (Link *)(uintptr_t)lk;
                    Entry *B = &J.tbl[(fpc >> 2) & (TBL_SIZE - 1u)];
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
        ent = &J.tbl[((pc >> 2) ^ (entry_ld << 6)) & (TBL_SIZE - 1u)];
        bool step_only = force_step || c->delay_slot_pending || (c->load_delay_pending && !entry_ld) ||
                         (m->cop0_status & (SR_USER | SR_ISOLATE)) || (pc & 3u);
        const bool force_mmio_off = false;
        force_step = false;

        if (!step_only) {
            if (ent->state == 0u || ent->pc != pc || ent->entld != entry_ld) {
                if (J.cap_hw - J.used_hw < 600u) { flush_cache(); ent = &J.tbl[((pc >> 2) ^ (entry_ld << 6)) & (TBL_SIZE - 1u)]; }
                ent->pc = pc;
                ent->entld = (uint8_t)entry_ld;
                const uint32_t t3_ = JNOW();
                if (compile(m, pc, ent, entry_ld)) { ent->state = 1u; J.st.blocks_compiled++; fresh = true; }
                else ent->state = 2u;
                J.st.us_compile += JNOW() - t3_;
            }
            if (ent->state != 1u) step_only = true;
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
                        FLUSH();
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
                            continue;
                        }
                    }
                }
            }
        }

        if (step_only) {
#ifdef JIT_DEBUG_HIST
            { const uint8_t *hp = fetch_ptr(m, pc); if (hp) { uint32_t w = rd32(hp); unsigned k = (w >> 26) == 0u ? 64u + (w & 63u) : (w >> 26);
              J_hist[k]++; if (c->load_delay_pending) J_hist[128]++; if (c->delay_slot_pending) J_hist[129]++; if (force_step) J_hist[130]++; if (ent->state == 2u) J_hist[131]++; } }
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
            uint32_t lim = JIT_BATCH_CYCLES > since_flush ? JIT_BATCH_CYCLES - since_flush : 1u;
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
