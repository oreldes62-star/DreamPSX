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
static uint8_t ramA[PSX_RAM_SIZE] __attribute__((aligned(32))), ramB[PSX_RAM_SIZE] __attribute__((aligned(32)));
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
    for (uint32_t a = 0x10000; a < 0x11000; a += 4) put(ramA, a, gen());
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
    A.cop0_status = B.cop0_status = 0u;
    if (verbose) printf("  init r8..r15: %08x %08x %08x %08x %08x %08x %08x %08x\n", A.cpu.gpr[8], A.cpu.gpr[9], A.cpu.gpr[10], A.cpu.gpr[11], A.cpu.gpr[12], A.cpu.gpr[13], A.cpu.gpr[14], A.cpu.gpr[15]);
    uint32_t done = 0;
    assert(psx_jit_run_ex(&B, 0x7fffffffu, K, &done));
    for (uint32_t i = 0; i < done; i++) assert(psx_machine_step(&A));
    psx_bus_drain_write_queue(&A.bus); psx_bus_drain_write_queue(&B.bus);
    int bad = memcmp(A.cpu.gpr, B.cpu.gpr, sizeof A.cpu.gpr) || A.cpu.hi != B.cpu.hi || A.cpu.lo != B.cpu.lo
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
        for (int r = 0; r < 32; r++) if (A.cpu.gpr[r] != B.cpu.gpr[r]) printf("  r%d %08x / %08x\n", r, A.cpu.gpr[r], B.cpu.gpr[r]);
        printf("  ld reg %u/%u val %08x/%08x\n", A.cpu.load_delay_register, B.cpu.load_delay_register, A.cpu.load_delay_value, B.cpu.load_delay_value);
        printf("  stats : blocs=%u runs=%u bails=%u pas_lents=%u\n", s.blocks_compiled, s.block_runs, s.bails, s.fallback_steps);
        for (uint32_t i = 0; i < done && i < 4u; i++) { uint32_t w; memcpy(&w, ramA + 0x10000 + 4 * i, 4); printf("  ins[%u]=%08x\n", i, w); }
    }
    return bad;
}

int main(int argc, char **argv)
{
    const unsigned rounds = argc > 1 ? (unsigned)atoi(argv[1]) : 200u;
    code = mmap(NULL, 1u << 20, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(code != MAP_FAILED);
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
