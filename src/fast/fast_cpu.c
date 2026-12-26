#include "dreampsx/fast_cpu.h"
#include <string.h>

#define COP0_SR_USER_MODE   0x00000002u   /* KUc */
#define COP0_SR_ISOLATE     0x00010000u   /* IsC : le cache est isole, les acces memoire changent de sens */

typedef struct {
    PsxMachine *m;
    uint32_t pc, npc, bpc;
    bool in_delay;
    uint32_t ld_reg, ld_val;      /* chargement en cours (delai d'un instruction) */
    bool ld_merge;                /* ce chargement est un LWL/LWR : le suivant (LWL/LWR meme registre) fusionne avec lui */
    uint32_t pending_cycles;
    uint32_t insns;
} Fast;

/* --------------------------------------------------------------------------------------------- */

/* ecriture dans une page contenant du code traduit par le compilateur dynamique : cache a vider */
static inline void fast_note_store(PsxMachine *m, const uint8_t *p)
{
    if (m->memory.code_map) {
        const size_t off = (size_t)(p - m->memory.ram);
        if (off < PSX_RAM_SIZE && psx_memory_is_code(&m->memory, off)) psx_memory_code_written(&m->memory, (uint32_t)off & ~3u, (uint32_t)off | 3u);
    }
}

static inline uint8_t *fast_ptr(const Fast *f, uint32_t addr, bool write)
{
    const PsxMachine *m = f->m;
    uint32_t seg = addr >> 29;
    (void)seg;
    if (addr & 0x40000000u) return NULL;              /* 0x40000000-0x7fffffff (hors KUSEG decode) et kseg2 : coeur precis */
    uint32_t phys = addr & 0x1fffffffu;
    if (phys < PSX_RAM_MIRROR_END) return m->memory.ram + (phys & (PSX_RAM_SIZE - 1u));
    if (phys - PSX_SCRATCH_BASE < PSX_SCRATCH_SIZE && seg != 5u)
        return (uint8_t *)m->memory.scratchpad + (phys - PSX_SCRATCH_BASE);
    if (!write && phys - PSX_BIOS_BASE < PSX_BIOS_SIZE) return (uint8_t *)m->memory.bios + (phys - PSX_BIOS_BASE);
    return NULL;
}

static inline uint32_t ld32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static inline uint16_t ld16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static inline void st32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static inline void st16(uint8_t *p, uint16_t v) { memcpy(p, &v, 2); }

/* --------------------------------------------------------------------------------------------- */
/* Synchronisation avec le coeur precis                                                          */

static bool fast_flush_cycles(Fast *f)
{
    uint32_t c = f->pending_cycles;
    f->pending_cycles = 0u;
    return c == 0u || psx_machine_advance_lazy(f->m, c);
}

static void fast_store_state(Fast *f)
{
    PsxCpu *c = &f->m->cpu;
    c->pc = f->pc; c->next_pc = f->npc; c->delay_branch_pc = f->bpc;
    c->delay_slot_pending = f->in_delay;
    c->load_delay_pending = f->ld_reg != 0u;
    c->load_delay_register = (uint8_t)f->ld_reg;
    c->load_delay_value = f->ld_val;
    c->load_delay_mergeable = f->ld_merge;
}

static void fast_load_state(Fast *f)
{
    const PsxCpu *c = &f->m->cpu;
    f->pc = c->pc; f->npc = c->next_pc; f->bpc = c->delay_branch_pc;
    f->in_delay = c->delay_slot_pending;
    f->ld_reg = c->load_delay_pending ? c->load_delay_register : 0u;
    f->ld_val = c->load_delay_value;
    f->ld_merge = c->load_delay_pending && c->load_delay_mergeable;
}

/* Une instruction (ou une prise d'interruption) par le coeur precis. */
static bool fast_slow_step_ex(Fast *f, bool sync_before)
{
    if (sync_before && !fast_flush_cycles(f)) return false;
    fast_store_state(f);
    if (!psx_machine_step(f->m)) return false;
    fast_load_state(f);
    f->insns++;
    return true;
}

static bool fast_slow_step(Fast *f) { return fast_slow_step_ex(f, true); }

/* Le coeur precis garde des etats de timing (ecritures en file, lecture en cours, HI/LO occupe) que le mode rapide
 * ignore : on les laisse se vider avant d'entrer. */
static bool fast_is_clean(const PsxMachine *m)
{
    return !m->cpu.memory_transaction.active && !m->cpu.hilo_pending &&
           m->bus.write_queue_count == 0u && !m->dma.chopping_in_progress;
}

/* --------------------------------------------------------------------------------------------- */

/* Champs qui doivent etre a zero pour chaque SPECIAL (meme regles que cpu.c). */
static inline uint32_t special_zero_mask(uint32_t fn)
{
    const uint32_t RS = 0x03e00000u, RT = 0x001f0000u, RD = 0x0000f800u, SH = 0x000007c0u;
    switch (fn) {
    case 0x00: case 0x02: case 0x03: return RS;
    case 0x04: case 0x06: case 0x07: return SH;
    case 0x08: return RT | RD | SH;
    case 0x09: return RT | SH;
    case 0x10: case 0x12: return RS | RT | SH;
    case 0x11: case 0x13: return RT | RD | SH;
    case 0x18: case 0x19: case 0x1a: case 0x1b: return RD | SH;
    case 0x21: case 0x23: case 0x24: case 0x25: case 0x26: case 0x27: case 0x2a: case 0x2b: return SH;
    default: return 0u;
    }
}

#define SIMM16(i) ((uint32_t)(int32_t)(int16_t)(i))

bool psx_fast_run_ex(PsxMachine *m, uint32_t cycles, uint32_t max_instructions, uint32_t *instructions_done)
{
    Fast F;
    Fast *f = &F;
    if (!m) return false;
    memset(f, 0, sizeof *f);
    f->m = m;
    if (instructions_done) *instructions_done = 0u;

    /* RAM / BIOS doivent etre alignes sur 4 octets pour les acces directs. */
    if ((((uintptr_t)m->memory.ram | (uintptr_t)m->memory.bios) & 3u) != 0u) {
        uint32_t n = 0;
        while (n < max_instructions && cycles) {
            if (!psx_machine_step(m)) return false;
            n++; if (cycles > 1u) cycles--; else cycles = 0;
        }
        if (instructions_done) *instructions_done = n;
        return true;
    }

    /* laisser s'achever les operations en cours du coeur precis (borne : 64 pas) */
    for (int guard = 0; !fast_is_clean(m) && guard < 64; guard++) {
        if (!psx_machine_step(m)) return false;
        f->insns++;
    }
    fast_load_state(f);

    uint32_t *gpr = m->cpu.gpr;
    const uint64_t target = m->elapsed_system_cycles + cycles;
    uint32_t since_flush = 0u;
    const bool bounded = max_instructions != 0xffffffffu;
    uint32_t cur_op = 0xffu;               /* code operation de l'instruction courante (pour decider de la synchronisation) */

    while (m->elapsed_system_cycles + f->pending_cycles < target && (!bounded || f->insns < max_instructions)) {
        /* --- frontiere de lot : avancer les peripheriques, puis prendre une interruption eventuelle --- */
        if (since_flush >= PSX_FAST_BATCH_CYCLES || !fast_is_clean(m)) {
            since_flush = 0u;
            if (!fast_flush_cycles(f)) return false;
            if (!fast_is_clean(m)) { if (!fast_slow_step(f)) return false; continue; }
            psx_machine_refresh_interrupts(m);
            if (!f->in_delay && psx_machine_interrupt_eligible(m)) {
                if (!fast_slow_step(f)) return false;
                continue;
            }
            continue;
        }
        /* mode utilisateur ou cache isole : sens des acces different, on laisse le coeur precis */
        if (m->cop0_status & (COP0_SR_USER_MODE | COP0_SR_ISOLATE)) {
            if (!fast_slow_step(f)) return false;
            since_flush = PSX_FAST_BATCH_CYCLES;
            continue;
        }

        /* --- recuperation de l'instruction --- */
        const uint8_t *ip;
        cur_op = 0xffu;
        if (f->pc & 3u || !(ip = fast_ptr(f, f->pc, false))) goto slow;
        const uint32_t ins = ld32(ip);
        cur_op = ins >> 26;
        const uint32_t op = ins >> 26, rs = (ins >> 21) & 31u, rt = (ins >> 16) & 31u, rd = (ins >> 11) & 31u;
        const uint32_t sh = (ins >> 6) & 31u, fn = ins & 63u;
        const uint32_t a = gpr[rs], b = gpr[rt];
        uint32_t cost = 1u;

        uint32_t nnpc = f->npc + 4u;       /* adresse apres l'instruction du delai */
        bool is_branch = false;
        uint32_t new_ld_reg = 0u, new_ld_val = 0u;
        bool new_ld_merge = false;
        bool ld_cancel = false;

/* ecriture d'un registre : annule le chargement en cours qui visait le meme registre */
#define WR(r, v) do { uint32_t r_ = (r); if (r_) { gpr[r_] = (v); if (r_ == f->ld_reg) ld_cancel = true; } } while (0)
/* branchement : interdit dans un delai (comportement imprevisible : coeur precis) */
#define BRANCH_BEGIN() do { if (f->in_delay) goto slow; is_branch = true; } while (0)

        switch (op) {
        case 0x00:
            if (ins & special_zero_mask(fn)) goto slow;      /* champs reserves non nuls : meme verdict que le coeur precis */
            switch (fn) {
            case 0x00: WR(rd, b << sh); break;
            case 0x02: WR(rd, b >> sh); break;
            case 0x03: WR(rd, (uint32_t)((int32_t)b >> sh)); break;
            case 0x04: WR(rd, b << (a & 31u)); break;
            case 0x06: WR(rd, b >> (a & 31u)); break;
            case 0x07: WR(rd, (uint32_t)((int32_t)b >> (a & 31u))); break;
            case 0x08: BRANCH_BEGIN(); if (a & 3u) { is_branch = false; goto slow; } nnpc = a; break;               /* JR */
            case 0x09: BRANCH_BEGIN(); if (a & 3u) { is_branch = false; goto slow; } nnpc = a; WR(rd, f->pc + 8u); break; /* JALR */
            case 0x10: WR(rd, m->cpu.hi); break;
            case 0x11: m->cpu.hi = a; break;
            case 0x12: WR(rd, m->cpu.lo); break;
            case 0x13: m->cpu.lo = a; break;
            case 0x18: { int64_t p = (int64_t)(int32_t)a * (int64_t)(int32_t)b; m->cpu.lo = (uint32_t)p; m->cpu.hi = (uint32_t)((uint64_t)p >> 32); cost += 5u; break; }
            case 0x19: { uint64_t p = (uint64_t)a * b; m->cpu.lo = (uint32_t)p; m->cpu.hi = (uint32_t)(p >> 32); cost += 5u; break; }
            case 0x1a: {
                int32_t sa = (int32_t)a, sb = (int32_t)b;
                if (sb == 0) { m->cpu.lo = sa < 0 ? 1u : 0xffffffffu; m->cpu.hi = a; }
                else if (sa == INT32_MIN && sb == -1) { m->cpu.lo = 0x80000000u; m->cpu.hi = 0u; }
                else { m->cpu.lo = (uint32_t)(sa / sb); m->cpu.hi = (uint32_t)(sa % sb); }
                cost += 35u; break; }
            case 0x1b:
                if (b == 0u) { m->cpu.lo = 0xffffffffu; m->cpu.hi = a; }
                else { m->cpu.lo = a / b; m->cpu.hi = a % b; }
                cost += 35u; break;
            case 0x20: { uint32_t r = a + b; if (((a ^ r) & (b ^ r)) >> 31) goto slow; WR(rd, r); break; }       /* ADD : depassement -> coeur precis */
            case 0x21: WR(rd, a + b); break;
            case 0x22: { uint32_t r = a - b; if (((a ^ b) & (a ^ r)) >> 31) goto slow; WR(rd, r); break; }       /* SUB */
            case 0x23: WR(rd, a - b); break;
            case 0x24: WR(rd, a & b); break;
            case 0x25: WR(rd, a | b); break;
            case 0x26: WR(rd, a ^ b); break;
            case 0x27: WR(rd, ~(a | b)); break;
            case 0x2a: WR(rd, (int32_t)a < (int32_t)b); break;
            case 0x2b: WR(rd, a < b); break;
            default: goto slow;                                  /* SYSCALL, BREAK, reserve... */
            }
            break;
        case 0x01: {
            BRANCH_BEGIN();
            bool neg = (a >> 31) != 0u, take;
            switch (rt) {
            case 0: case 16: take = neg; break;
            case 1: case 17: take = !neg; break;
            default: is_branch = false; goto slow;
            }
            if (take) nnpc = f->npc + (SIMM16(ins) << 2);
            if (rt >= 16u) WR(31u, f->pc + 8u);
            break; }
        case 0x02: BRANCH_BEGIN(); nnpc = (f->npc & 0xf0000000u) | ((ins & 0x03ffffffu) << 2); break;
        case 0x03: BRANCH_BEGIN(); nnpc = (f->npc & 0xf0000000u) | ((ins & 0x03ffffffu) << 2); WR(31u, f->pc + 8u); break;
        case 0x04: BRANCH_BEGIN(); if (a == b) nnpc = f->npc + (SIMM16(ins) << 2); break;
        case 0x05: BRANCH_BEGIN(); if (a != b) nnpc = f->npc + (SIMM16(ins) << 2); break;
        case 0x06: if (rt) goto slow; BRANCH_BEGIN(); if ((int32_t)a <= 0) nnpc = f->npc + (SIMM16(ins) << 2); break;
        case 0x07: if (rt) goto slow; BRANCH_BEGIN(); if ((int32_t)a > 0) nnpc = f->npc + (SIMM16(ins) << 2); break;
        case 0x08: { uint32_t i = SIMM16(ins), r = a + i; if (((a ^ r) & (i ^ r)) >> 31) goto slow; WR(rt, r); break; }
        case 0x09: WR(rt, a + SIMM16(ins)); break;
        case 0x0a: WR(rt, (int32_t)a < (int32_t)SIMM16(ins)); break;
        case 0x0b: WR(rt, a < SIMM16(ins)); break;
        case 0x0c: WR(rt, a & (ins & 0xffffu)); break;
        case 0x0d: WR(rt, a | (ins & 0xffffu)); break;
        case 0x0e: WR(rt, a ^ (ins & 0xffffu)); break;
        case 0x0f: WR(rt, ins << 16); break;

        /* --- chargements : le resultat arrive apres l'instruction suivante --- */
        case 0x20: case 0x24: {                                   /* LB / LBU */
            const uint8_t *p = fast_ptr(f, a + SIMM16(ins), false); if (!p) goto slow;
            new_ld_reg = rt; new_ld_val = op == 0x20 ? (uint32_t)(int32_t)(int8_t)*p : *p; cost += PSX_LOAD_CYCLES; break; }
        case 0x21: case 0x25: {                                   /* LH / LHU */
            uint32_t ad = a + SIMM16(ins); if (ad & 1u) goto slow;
            const uint8_t *p = fast_ptr(f, ad, false); if (!p) goto slow;
            uint16_t h = ld16(p); new_ld_reg = rt; new_ld_val = op == 0x21 ? (uint32_t)(int32_t)(int16_t)h : h; cost += PSX_LOAD_CYCLES; break; }
        case 0x23: {                                              /* LW */
            uint32_t ad = a + SIMM16(ins); if (ad & 3u) goto slow;
            const uint8_t *p = fast_ptr(f, ad, false); if (!p) goto slow;
            new_ld_reg = rt; new_ld_val = ld32(p); cost += PSX_LOAD_CYCLES; break; }
        case 0x22: case 0x26: {                                   /* LWL / LWR : fusionnent avec la valeur courante du registre */
            uint32_t ad = a + SIMM16(ins);
            const uint8_t *p = fast_ptr(f, ad & ~3u, false); if (!p) goto slow;
            uint32_t w = ld32(p), n = ad & 3u;
            /* le registre peut avoir un chargement en attente : c'est sa valeur "future" qui sert de base */
            uint32_t cur = (rt && rt == f->ld_reg && f->ld_merge) ? f->ld_val : gpr[rt];
            uint32_t v;
            if (op == 0x22) { static const uint32_t keep[4] = { 0x00ffffffu, 0x0000ffffu, 0x000000ffu, 0u };
                v = (cur & keep[n]) | (w << (24u - 8u * n)); }
            else { static const uint32_t keep[4] = { 0u, 0xff000000u, 0xffff0000u, 0xffffff00u };
                v = (cur & keep[n]) | (w >> (8u * n)); }
            new_ld_reg = rt; new_ld_val = v; new_ld_merge = true; cost += PSX_LOAD_CYCLES; break; }

        /* --- ecritures (RAM et scratchpad seulement) --- */
        case 0x28: { uint8_t *p = fast_ptr(f, a + SIMM16(ins), true); if (!p) goto slow; *p = (uint8_t)b; fast_note_store(m, p); break; }
        case 0x29: { uint32_t ad = a + SIMM16(ins); if (ad & 1u) goto slow; uint8_t *p = fast_ptr(f, ad, true); if (!p) goto slow; st16(p, (uint16_t)b); fast_note_store(m, p); break; }
        case 0x2b: { uint32_t ad = a + SIMM16(ins); if (ad & 3u) goto slow; uint8_t *p = fast_ptr(f, ad, true); if (!p) goto slow; st32(p, b); fast_note_store(m, p); break; }
        case 0x2a: case 0x2e: {                                   /* SWL / SWR */
            uint32_t ad = a + SIMM16(ins);
            uint8_t *p = fast_ptr(f, ad & ~3u, true); if (!p) goto slow;
            uint32_t w = ld32(p), n = ad & 3u, v;
            if (op == 0x2a) { static const uint32_t keep[4] = { 0xffffff00u, 0xffff0000u, 0xff000000u, 0u };
                v = (w & keep[n]) | (b >> (24u - 8u * n)); }
            else { static const uint32_t keep[4] = { 0u, 0x000000ffu, 0x0000ffffu, 0x00ffffffu };
                v = (w & keep[n]) | (b << (8u * n)); }
            st32(p, v); fast_note_store(m, p); break; }
        /* --- GTE (COP2) : transferts, commandes, LWC2/SWC2. Meme modele de latence que le coeur precis. --- */
        case 0x12: case 0x32: case 0x3a: {
            PsxGte *g = &m->gte;
            if (!(m->cop0_status & 0x40000000u)) goto slow;                     /* coprocesseur inutilisable -> exception */
            if (g->busy_cycles) { cost += g->busy_cycles; psx_gte_advance_cycles(g, g->busy_cycles); }  /* blocage tant que le GTE travaille */
            if (op == 0x12u) {
                uint32_t v;
                if (rs & 0x10u) { if (!psx_gte_issue(g, ins)) goto slow; }
                else if (ins & 0x7ffu) goto slow;
                else switch (rs) {
                case 0: if (!psx_gte_read_data(g, (uint8_t)rd, &v)) goto slow; new_ld_reg = rt; new_ld_val = v; break;      /* MFC2 */
                case 2: if (!psx_gte_read_control(g, (uint8_t)rd, &v)) goto slow; new_ld_reg = rt; new_ld_val = v; break;   /* CFC2 */
                case 4: if (!psx_gte_write_data(g, (uint8_t)rd, b)) goto slow; break;                                        /* MTC2 */
                case 6: if (!psx_gte_write_control(g, (uint8_t)rd, b)) goto slow; break;                                     /* CTC2 */
                default: goto slow;
                }
            } else if (op == 0x32u) {                                                                                       /* LWC2 */
                uint32_t ad = a + SIMM16(ins); if (ad & 3u) goto slow;
                const uint8_t *p = fast_ptr(f, ad, false); if (!p) goto slow;
                if (!psx_gte_write_data(g, (uint8_t)rt, ld32(p))) goto slow;
            } else {                                                                                                         /* SWC2 */
                uint32_t ad = a + SIMM16(ins), v; if (ad & 3u) goto slow;
                uint8_t *p = fast_ptr(f, ad, true); if (!p) goto slow;
                if (!psx_gte_read_data(g, (uint8_t)rt, &v)) goto slow;
                st32(p, v); fast_note_store(m, p);
            }
            break; }
        default: goto slow;                                       /* COP0, reserve */
        }

        /* --- fin d'instruction : un chargement precedent devient visible, sauf s'il a ete ecrase --- */
        if (f->ld_reg && !ld_cancel) gpr[f->ld_reg] = f->ld_val;
        gpr[0] = 0u;
        if (new_ld_reg && new_ld_reg == f->ld_reg) { /* meme cible : l'ancien est annule (deja ecrase ci-dessus par le nouveau) */ }
        f->ld_reg = new_ld_reg; f->ld_val = new_ld_val; f->ld_merge = new_ld_merge;
        if (is_branch) f->bpc = f->pc;
        f->pc = f->npc; f->npc = nnpc; f->in_delay = is_branch;
        f->pending_cycles += cost; since_flush += cost;
        if (m->gte.busy_cycles) psx_gte_advance_cycles(&m->gte, cost);
        f->insns++;
        continue;

slow:
        /* COP0 (MFC0/MTC0/RFE...) ne touche aucun peripherique : pas besoin de les faire avancer avant. */
        if (!fast_slow_step_ex(f, cur_op != 0x10u)) return false;
        since_flush += 4u;                         /* les interruptions sont reverifiees a la prochaine frontiere de lot (<= 64 cycles) */
    }

    if (!fast_flush_cycles(f)) return false;
    fast_store_state(f);
    if (instructions_done) *instructions_done = f->insns;
    return true;
}

bool psx_fast_run(PsxMachine *machine, uint32_t cycles)
{
    return psx_fast_run_ex(machine, cycles, 0xffffffffu, NULL);
}
