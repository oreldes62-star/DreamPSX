/* Test d'equivalence : le mode rapide doit laisser le meme etat architectural que le coeur precis. */
#include "dreampsx/fast_cpu.h"
#include "dreampsx/machine.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
    if (op >= 4u && op <= 7u) imm = (imm & 0xfu) | ((rnd() & 1u) ? 0u : 0xfff0u); /* petits sauts */
    if (op == 2u || op == 3u) return (op << 26) | (0x4000u + (rnd() & 0x3ffu));
    if (op >= 0x20u) imm &= 0x3ffu;       /* offsets dans la zone de donnees */
    return (op << 26) | (rs_ << 21) | (rt << 16) | imm;
}

static void put(uint8_t *ram, uint32_t a, uint32_t v) { memcpy(ram + a, &v, 4); }

static uint64_t hash(const uint8_t *p, size_t n) { uint64_t h = 1469598103934665603ull; while (n--) h = (h ^ *p++) * 1099511628211ull; return h; }

int main(void)
{
    static uint16_t vramA[PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT], vramB[PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT];
    static uint8_t ramA[PSX_RAM_SIZE] __attribute__((aligned(32))), ramB[PSX_RAM_SIZE] __attribute__((aligned(32)));
    static uint8_t bios[PSX_BIOS_SIZE] __attribute__((aligned(32))), biosB[PSX_BIOS_SIZE] __attribute__((aligned(32)));
    static PsxMachine A, B;
    unsigned fails = 0, total_fast_ok = 0;

    for (unsigned round = 0; round < 400u; round++) {
        memset(ramA, 0, sizeof ramA);
        for (uint32_t a = 0x10000; a < 0x11000; a += 4) put(ramA, a, gen());
        for (uint32_t a = 0x20000; a < 0x20400; a += 4) put(ramA, a, rnd());
        memcpy(ramB, ramA, sizeof ramA);
        assert(psx_machine_init(&A, ramA, PSX_RAM_SIZE, bios, PSX_BIOS_SIZE, vramA, PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT));
        assert(psx_machine_init(&B, ramB, PSX_RAM_SIZE, biosB, PSX_BIOS_SIZE, vramB, PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT));
        A.cpu.pc = B.cpu.pc = 0x80010000u; A.cpu.next_pc = B.cpu.next_pc = 0x80010004u;
        for (unsigned r = 8; r < 16; r++) {
            uint32_t v = (rnd() & 1u) ? 0x80020000u + (rnd() & 0x3f0u) : rnd();
            A.cpu.gpr[r] = B.cpu.gpr[r] = v;
        }
        A.cop0_status = B.cop0_status = 0u;           /* interruptions masquees : comparaison deterministe */
        const uint32_t K = 3000u;
        uint32_t done = 0;
        if (getenv("FASTDBG")) {                       /* pas a pas : trouve la premiere divergence */
            for (uint32_t i = 0; i < K; i++) {
                uint32_t pc0 = A.cpu.pc, w; memcpy(&w, ramA + (pc0 & 0x1fffffu), 4);
                uint32_t d1 = 0; uint32_t pre[32]; memcpy(pre, A.cpu.gpr, sizeof pre);
                assert(psx_machine_step(&A));
                assert(psx_fast_run_ex(&B, 0x7fffffffu, 1u, &d1));
                if (memcmp(A.cpu.gpr, B.cpu.gpr, sizeof A.cpu.gpr) || A.cpu.pc != B.cpu.pc || A.cpu.hi != B.cpu.hi || A.cpu.lo != B.cpu.lo) {
                    printf("round %u step %u pc=%08x ins=%08x (d1=%u) pcA=%08x pcB=%08x\n", round, i, pc0, w, d1, A.cpu.pc, B.cpu.pc);
                    printf("  cause=%08x rs=%08x rt=%08x\n", A.cop0_cause, pre[(w>>21)&31], pre[(w>>16)&31]);
                    for (int r = 0; r < 32; r++) if (A.cpu.gpr[r] != B.cpu.gpr[r]) printf("  r%d %08x / %08x\n", r, A.cpu.gpr[r], B.cpu.gpr[r]);
                    return 1;
                }
            }
            done = K;
        } else {
        for (uint32_t i = 0; i < K; i++) assert(psx_machine_step(&A));
        assert(psx_fast_run_ex(&B, 0x7fffffffu, K, &done));
        }
        psx_bus_drain_write_queue(&A.bus); psx_bus_drain_write_queue(&B.bus);
        int bad = memcmp(A.cpu.gpr, B.cpu.gpr, sizeof A.cpu.gpr) || A.cpu.hi != B.cpu.hi || A.cpu.lo != B.cpu.lo
               || A.cpu.pc != B.cpu.pc || hash(ramA, 0x40000) != hash(ramB, 0x40000);
        if (bad || done < K) {
            if (fails++ < 5u) {
                printf("round %u : DIFF done=%u pc %08x/%08x hi %08x/%08x lo %08x/%08x ram %d\n", round, done, A.cpu.pc, B.cpu.pc,
                       A.cpu.hi, B.cpu.hi, A.cpu.lo, B.cpu.lo, hash(ramA,0x40000)==hash(ramB,0x40000));
                for (int r = 0; r < 32; r++) if (A.cpu.gpr[r] != B.cpu.gpr[r]) printf("  r%d %08x / %08x\n", r, A.cpu.gpr[r], B.cpu.gpr[r]);
            }
        } else total_fast_ok++;
    }
    printf("fast_cpu : %u/400 rounds identiques\n", total_fast_ok);
    return fails ? 1 : 0;
}
