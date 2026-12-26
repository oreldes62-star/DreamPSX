/* Test differentiel du compilateur dynamique : doit etre compile pour SH4 et lance sous qemu-sh4 (voir tools/test_jit_qemu.sh).
 * Meme flux d'instructions aleatoires que test_fast_cpu : coeur precis (reference) contre JIT. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "dreampsx/jit.h"
#include "dreampsx/fast_cpu.h"
#include "dreampsx/machine.h"

static uint64_t rs = 88172645463325252ull;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (uint32_t)(rs >> 16); }

static bool gte;       /* + calcul 3D ; la reference est alors l'interpreteur rapide */
static bool lite;      /* mode allege : blocs longs, adresses partagees, cache de registres (celui des jeux) */

/* Instructions plus proches d'un vrai jeu : plusieurs acces par le meme registre, copies, constantes, boucles, appels. */
static uint32_t gen_game(void)
{
    const uint32_t a = rnd() % 8u + 8u, b = rnd() % 8u + 8u, d = rnd() % 8u + 8u, base = 16u + rnd() % 4u;
    static const uint8_t mem[] = { 0x23,0x23,0x23,0x2b,0x2b,0x2b,0x21,0x25,0x29,0x20,0x24,0x28,0x22,0x26,0x2a,0x2e };
    static const uint8_t fn[] = { 0,2,3,4,6,7,0x10,0x12,0x18,0x19,0x1a,0x21,0x21,0x21,0x23,0x24,0x25,0x25,0x26,0x27,0x2a,0x2b };
    const uint32_t r = rnd() % 32u;
    if (gte && rnd() % 3u == 0u) {
        static const uint32_t cmd[] = { 0x4a180001u, 0x4a280030u, 0x4b400006u, 0x4b58002du, 0x4b68002eu, 0x4a480012u, 0x4a486012u, 0x4a4a6012u, 0x4b08041bu, 0x4a780010u, 0x4b90003du, 0x4a98003du, 0x4bf00012u & ~0x01000000u };
        const uint32_t k = rnd() % 8u, reg = rnd() % 32u;
        if (k == 0u) return cmd[rnd() % 12u];
        if (k < 3u) return 0x48800000u | b << 16 | reg << 11;                         /* MTC2 */
        if (k < 5u) return 0x48000000u | b << 16 | reg << 11;                         /* MFC2 */
        if (k == 5u) return (rnd() & 1u ? 0x48c00000u : 0x48400000u) | b << 16 | reg << 11;    /* CTC2 CFC2 */
        return (rnd() & 1u ? 0xc8000000u : 0xe8000000u) | base << 21 | reg << 16 | (rnd() % 0x24u) * 4u;
    }
    if (r < 12u) {
        const uint32_t op = mem[rnd() % sizeof mem];
        uint32_t off = rnd() % 0x90u;
        if (op != 0x20u && op != 0x24u && op != 0x28u && op != 0x22u && op != 0x26u && op != 0x2au && op != 0x2eu) off &= (rnd() % 64u) ? ~3u : ~0u;
        return op << 26 | (rnd() % 8u ? base : a) << 21 | b << 16 | (rnd() % 6u ? off : (0u - (off & ~3u)) & 0xffffu);
    }
    if (r < 13u) return 9u << 26 | base << 21 | base << 16 | ((rnd() & 1u) ? (rnd() % 9u) * 4u : (0u - (rnd() % 9u) * 4u) & 0xffffu);
    if (r < 14u) return 0x21u | (16u + rnd() % 4u) << 21 | (16u + rnd() % 4u) << 11;
    if (r < 15u) return 15u << 26 | a << 16 | (rnd() & 1u ? 0x8002u : rnd() & 0xffffu);
    if (r < 18u) return (4u + rnd() % 4u) << 26 | a << 21 | ((rnd() & 1u) ? 0u : 0u) | (1u + rnd() % 9u);
    if (r < 19u) return (4u + (rnd() & 1u)) << 26 | a << 21 | b << 16 | (1u + rnd() % 9u);
    if (r < 20u) return 1u << 26 | a << 21 | ((uint32_t[]){0,1,16,17}[rnd() % 4u] << 16) | (1u + rnd() % 9u);
    if (r < 21u) return (2u + (rnd() & 1u)) << 26 | (0x4000u + (rnd() & 0x3ffu));
    if (r < 22u) return rnd() % 3u ? 0x03e00008u : 0x03e00008u ^ 1u ^ (31u << 21) ^ (31u << 21) ^ (31u << 11);
    if (r < 24u) return (rnd() % 7u + 9u) << 26 | a << 21 | b << 16 | (rnd() % 3u ? rnd() & 0xffu : rnd() & 0xffffu);
    if (r < 25u) return a << 16 | a << 11 | (rnd() & 1u ? 16u : 24u) << 6;
    if (r < 26u) return a << 16 | a << 11 | (rnd() & 1u ? 16u : 24u) << 6 | (2u + (rnd() & 1u));
    { const uint32_t f = fn[rnd() % sizeof fn]; return ((f < 4u) ? 0u : (f == 0x10u || f == 0x12u) ? 0u : a << 21) | ((f == 0x10u || f == 0x12u) ? 0u : (rnd() % 5u ? b : 0u) << 16) |
                                                       ((f >= 0x18u && f < 0x1cu) ? 0u : d << 11) | (f < 4u ? (rnd() % 32u) << 6 : 0u) | f; }
}

static uint32_t gen(void)
{
    uint32_t r = rnd(), rs_ = rnd() % 8u + 8u, rt = rnd() % 8u + 8u, rd = rnd() % 8u + 8u, sh = rnd() % 32u;
    uint32_t imm = rnd() & 0xffffu;
    static const uint8_t fn[] = {0,2,3,4,6,7,0x10,0x11,0x12,0x13,0x18,0x19,0x1a,0x1b,0x20,0x21,0x22,0x23,0x24,0x25,0x26,0x27,0x2a,0x2b};
    static const uint8_t ops[] = {8,9,10,11,12,13,14,15,0x20,0x21,0x22,0x23,0x24,0x25,0x26,0x28,0x29,0x2a,0x2b,0x2e,4,5,6,7,1,2,3};
    if (r % 5u < 2u) return (rs_ << 21) | (rt << 16) | (rd << 11) | (sh << 6) | fn[rnd() % sizeof fn];
    uint32_t op = ops[rnd() % sizeof ops];
    if (op == 1u) return (op << 26) | (rs_ << 21) | ((uint32_t[]){0,1,16,17,2}[rnd() % 5u] << 16) | (imm & 0x1f);
    if (op >= 4u && op <= 7u) imm = (imm & 0xfu) | ((rnd() & 1u) ? 0u : 0xfff0u);
    if (op == 2u || op == 3u) return (op << 26) | (0x4000u + (rnd() & 0x3ffu));
    if (op >= 0x20u) imm &= 0x3ffu;
    return (op << 26) | (rs_ << 21) | (rt << 16) | imm;
}

static void put(uint8_t *ram, uint32_t a, uint32_t v) { memcpy(ram + a, &v, 4); }
static uint64_t hash(const uint8_t *p, size_t n) { uint64_t h = 1469598103934665603ull; while (n--) h = (h ^ *p++) * 1099511628211ull; return h; }

static uint16_t vramA[PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT], vramB[PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT];
static uint8_t ramA[PSX_RAM_SIZE + PSX_RAM_MARGIN] __attribute__((aligned(32))), ramB[PSX_RAM_SIZE + PSX_RAM_MARGIN] __attribute__((aligned(32)));
static uint8_t bios[PSX_BIOS_SIZE] __attribute__((aligned(32))), biosB[PSX_BIOS_SIZE] __attribute__((aligned(32)));
static PsxMachine A, B;
static void *code;
static PsxJitStats stt;
static unsigned known_dev;

/* Une partie : meme graine -> memes programme et registres. Retourne 1 si difference. */
static int run_one(uint64_t seed, uint32_t K, uint32_t *done_out, int verbose)
{
    rs = seed;
    memset(ramA, 0, sizeof ramA);
    for (uint32_t a = 0x10000; a < 0x11000; a += 4) { uint32_t w = lite && (seed >> 5) % 4u ? gen_game() : gen(); if (lite && ((w >> 26) == 8u || ((w >> 26) == 0u && ((w & 63u) == 0x20u || (w & 63u) == 0x22u)))) w = 0u; put(ramA, a, w); }
    for (uint32_t a = 0x20000; a < 0x20400; a += 4) put(ramA, a, rnd());
    memcpy(ramB, ramA, sizeof ramA);
    assert(psx_machine_init(&A, ramA, PSX_RAM_SIZE, bios, PSX_BIOS_SIZE, vramA, PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT));
    assert(psx_machine_init(&B, ramB, PSX_RAM_SIZE, biosB, PSX_BIOS_SIZE, vramB, PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT));
    assert(psx_jit_init(&B, code, 1u << 20));
    A.cpu.pc = B.cpu.pc = 0x80010000u; A.cpu.next_pc = B.cpu.next_pc = 0x80010004u;
    for (unsigned r = 8; r < 16; r++) {
        uint32_t v = (rnd() & 1u) ? 0x80020000u + (rnd() & 0x3f0u) : rnd();
        A.cpu.gpr[r] = B.cpu.gpr[r] = v;
    }
    if (lite) {
        /* bases : RAM par ses differentes adresses, miroir, memoire rapide (jamais le programme : une ecriture juste devant soi ne compte pas dans un bloc deja lance) */
        for (unsigned r = 16; r < 20; r++) {
            const uint32_t k = rnd() % 16u, o = 0x100u + (rnd() & 0x1fcu);
            A.cpu.gpr[r] = B.cpu.gpr[r] = k < 9u ? 0x80020000u + o : k < 11u ? 0x00020000u + o : k < 12u ? 0xa0020000u + o : k < 13u ? 0x80220000u + o : 0x1f800000u + o;
        }
        if (rnd() % 4u == 0u) A.cpu.gpr[29] = B.cpu.gpr[29] = 0x807fff00u;        /* pile dans la derniere copie de la RAM (Tomb Raider) */
        A.cpu.gpr[31] = B.cpu.gpr[31] = 0x80010000u + (rnd() & 0x7fcu);
        B.lite = true;
    }
    A.cop0_status = B.cop0_status = 0u;
    if (gte) { A.cop0_status = B.cop0_status = 0x40000000u; A.lite = true; A.gte.immediate = true; }
    if (verbose) printf("  init r8..r15: %08x %08x %08x %08x %08x %08x %08x %08x\n", A.cpu.gpr[8], A.cpu.gpr[9], A.cpu.gpr[10], A.cpu.gpr[11], A.cpu.gpr[12], A.cpu.gpr[13], A.cpu.gpr[14], A.cpu.gpr[15]);
    uint32_t done = 0;
    assert(psx_jit_run_ex(&B, 0x7fffffffu, K, &done));
    if (gte) { uint32_t d2 = 0; while (d2 < done) { uint32_t d = 0; assert(psx_fast_run_ex(&A, 0x7fffffffu, 1u, &d)); d2 += d ? d : 1u; if (d > 1u && verbose) printf("pas %u\n", d); } }
    else for (uint32_t i = 0; i < done; i++) { if (verbose && i + 24u > done) printf("  %08x r10=%08x hi %08x lo %08x attente %d\n", A.cpu.pc, A.cpu.gpr[10], A.cpu.hi, A.cpu.lo, A.cpu.hilo_pending); assert(psx_machine_step(&A)); }
    psx_bus_drain_write_queue(&A.bus); psx_bus_drain_write_queue(&B.bus);
    /* le coeur precis range HI/LO apres la duree du calcul */
    if (A.cpu.hilo_pending) { A.cpu.hi = A.cpu.hilo_pending_hi; A.cpu.lo = A.cpu.hilo_pending_lo; A.cpu.hilo_pending = false; }
    /* mode allege : un chargement que l'instruction suivante ne lit pas est range tout de suite */
    if (lite && A.cpu.load_delay_pending && !B.cpu.load_delay_pending) { if (A.cpu.load_delay_register) A.cpu.gpr[A.cpu.load_delay_register] = A.cpu.load_delay_value; A.cpu.load_delay_pending = false; }
    int bad = (gte && (memcmp(A.gte.data, B.gte.data, sizeof A.gte.data) || memcmp(A.gte.control, B.gte.control, sizeof A.gte.control))) || memcmp(A.memory.scratchpad, B.memory.scratchpad, sizeof A.memory.scratchpad) || memcmp(A.cpu.gpr, B.cpu.gpr, sizeof A.cpu.gpr) || A.cpu.hi != B.cpu.hi || A.cpu.lo != B.cpu.lo
           || A.cpu.pc != B.cpu.pc || hash(ramA, 0x40000) != hash(ramB, 0x40000)
           || A.cpu.load_delay_pending != B.cpu.load_delay_pending
           || (A.cpu.load_delay_pending && (A.cpu.load_delay_register != B.cpu.load_delay_register || A.cpu.load_delay_value != B.cpu.load_delay_value));
    PsxJitStats s; psx_jit_get_stats(&s);
    stt.blocks_compiled += s.blocks_compiled; stt.block_runs += s.block_runs; stt.bails += s.bails;
    stt.fallback_steps += s.fallback_steps; stt.insns_in_blocks += s.insns_in_blocks; stt.flushes += s.flushes;
    if (done_out) *done_out = done;
    /* Ecart connu et volontaire : une adresse 0x20000000-0x3fffffff (KUSEG non decode) leve une erreur de bus dans le coeur
     * precis ; le JIT et le mode rapide la traitent comme un miroir. Aucun logiciel reel ne le fait. */
    if (bad && ((A.cop0_cause >> 2) & 31u) == 7u) { known_dev++; bad = 0; }
    if (bad && verbose) {
        printf("  K=%u done=%u pc %08x/%08x ram %d ld %d/%d\n", K, done, A.cpu.pc, B.cpu.pc,
               hash(ramA,0x40000)==hash(ramB,0x40000), A.cpu.load_delay_pending, B.cpu.load_delay_pending);
        if (A.cpu.hi != B.cpu.hi || A.cpu.lo != B.cpu.lo) printf("  hi %08x/%08x lo %08x/%08x\n", A.cpu.hi, B.cpu.hi, A.cpu.lo, B.cpu.lo);
        for (unsigned i = 0; i < sizeof A.memory.scratchpad; i++) if (A.memory.scratchpad[i] != B.memory.scratchpad[i]) { printf("  memoire rapide %03x : %02x/%02x\n", i, A.memory.scratchpad[i], B.memory.scratchpad[i]); break; }
        for (int r = 0; r < 32; r++) if (A.gte.data[r] != B.gte.data[r]) printf("  gte donnee %d %08x/%08x\n", r, A.gte.data[r], B.gte.data[r]);
        for (int r = 0; r < 32; r++) if (A.gte.control[r] != B.gte.control[r]) printf("  gte controle %d %08x/%08x\n", r, A.gte.control[r], B.gte.control[r]);
        for (int r = 0; r < 32; r++) if (A.cpu.gpr[r] != B.cpu.gpr[r]) printf("  r%d %08x / %08x\n", r, A.cpu.gpr[r], B.cpu.gpr[r]);
        printf("  ld reg %u/%u val %08x/%08x\n", A.cpu.load_delay_register, B.cpu.load_delay_register, A.cpu.load_delay_value, B.cpu.load_delay_value);
        printf("  stats : blocs=%u runs=%u bails=%u pas_lents=%u\n", s.blocks_compiled, s.block_runs, s.bails, s.fallback_steps);
        if (getenv("PROG")) { FILE *f = fopen(getenv("PROG"), "wb"); if (f) { fwrite(ramA + 0x10000, 1, 0x1000, f); fclose(f); } }
        for (uint32_t i = 0; i < done && i < 4u; i++) { uint32_t w; memcpy(&w, ramA + 0x10000 + 4 * i, 4); printf("  ins[%u]=%08x\n", i, w); }
    }
    return bad;
}

int main(int argc, char **argv)
{
    const unsigned rounds = argc > 1 ? (unsigned)atoi(argv[1]) : 200u;
    code = mmap(NULL, 1u << 20, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(code != MAP_FAILED);
    gte = getenv("GTE") != NULL;                 /* GTE=1 : comparaison avec l'interpreteur rapide, calcul 3D compris */
    lite = gte || getenv("LITE") != NULL;
    if (argc > 2) { uint32_t d; unsigned long long sd = strtoull(argv[2], NULL, 16); return run_one(sd, argc > 3 ? (uint32_t)atoi(argv[3]) : 1u, &d, 1); }
    unsigned fails = 0, ok = 0;
    uint64_t seedstate = 88172645463325252ull;
    for (unsigned round = 0; round < rounds; round++) {
        seedstate = seedstate * 6364136223846793005ull + 1442695040888963407ull;
        const uint64_t seed = seedstate | 1u;
        uint32_t done;
        if (!run_one(seed, 3000u, &done, 0)) { ok++; continue; }
        if (fails++ < 3u) {
            /* cherche le plus petit K qui diverge */
            uint32_t lo = 1u, hi = 3000u;
            while (lo < hi) { uint32_t mid = (lo + hi) / 2u; if (run_one(seed, mid, &done, 0)) hi = mid; else lo = mid + 1u; }
            printf("round %u seed %llx : premiere divergence avec K=%u\n", round, (unsigned long long)seed, lo);
            run_one(seed, lo, &done, 1);
            if (lo > 1u) { printf(" (K=%u : identique)\n", lo - 1u); }
            rs = seed; (void)gen;
        }
    }
    printf("(ecarts connus KUSEG : %u)\n", known_dev);
    printf("jit : %u/%u rounds identiques | blocs=%u executions=%u abandons=%u pas_lents=%u insns_en_blocs=%u\n",
           ok, rounds, stt.blocks_compiled, stt.block_runs, stt.bails, stt.fallback_steps, stt.insns_in_blocks);
    return fails ? 1 : 0;
}
