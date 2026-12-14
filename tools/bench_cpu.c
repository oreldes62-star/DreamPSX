#include "dreampsx/fast_cpu.h"
#include "dreampsx/machine.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
static void put(uint8_t *ram, unsigned a, uint32_t v){ ram[a]=v; ram[a+1]=v>>8; ram[a+2]=v>>16; ram[a+3]=v>>24; }
#define I(op,rs,rt,imm) (((uint32_t)(op)<<26)|((rs)<<21)|((rt)<<16)|((imm)&0xffff))
#define R(rs,rt,rd,sh,fn) (((rs)<<21)|((rt)<<16)|((rd)<<11)|((sh)<<6)|(fn))
int main(int argc,char**argv){
    unsigned long n = argc>1 ? strtoul(argv[1],0,10) : 20000000ul;
    static PsxMachine m; static uint16_t vram[PSX_GPU_VRAM_WIDTH*PSX_GPU_VRAM_HEIGHT];
    uint8_t *ram = calloc(1, PSX_RAM_SIZE), *bios = calloc(1, PSX_BIOS_SIZE);
    if(!psx_machine_init(&m, ram, PSX_RAM_SIZE, bios, PSX_BIOS_SIZE, vram, sizeof vram/sizeof vram[0])) { puts("init"); return 1; }
    unsigned a = 0x400;
    put(ram,a,I(0x23,3,8,0)); a+=4;              /* lw t0,0(v1) */
    put(ram,a,R(8,10,9,0,0x21)); a+=4;           /* addu t1,t0,t2 */
    put(ram,a,I(0x2b,3,9,4)); a+=4;              /* sw t1,4(v1) */
    put(ram,a,R(0,9,11,2,0x00)); a+=4;           /* sll t3,t1,2 */
    put(ram,a,R(10,11,10,0,0x26)); a+=4;         /* xor t2,t2,t3 */
    put(ram,a,I(0x09,4,4,8)); a+=4;              /* addiu a0,a0,8 */
    put(ram,a,I(0x0c,4,4,0xff8)); a+=4;          /* andi a0,a0,0xff8 */
    put(ram,a,R(4,2,3,0,0x25)); a+=4;            /* or v1,a0,v0 */
    put(ram,a,R(10,8,12,0,0x2a)); a+=4;          /* slt t4,t2,t0 */
    put(ram,a,I(0x04,0,0,(uint32_t)-10)); a+=4;  /* beq zero,zero,loop (a=0x428 -> 0x400) */
    put(ram,a,0); a+=4;                          /* nop (delay slot) */
    psx_cpu_write_gpr(&m.cpu,2,0x10000); psx_cpu_write_gpr(&m.cpu,3,0x10000);
    m.cpu.pc = 0x400; m.cpu.next_pc = 0x404; m.cpu.delay_slot_pending = false;
    clock_t t0 = clock();
    if (argc > 2 && argv[2][0] == 'f') {      /* mode rapide */
        uint32_t done = 0;
        if (!psx_fast_run_ex(&m, 0x7fffffffu, (uint32_t)n, &done)) { printf("echec\n"); return 1; }
        double s2 = (double)(clock()-t0)/CLOCKS_PER_SEC;
        printf("rapide : %u instr en %.3f s = %.1f M instr/s (pc=%08x)\n", done, s2, done/s2/1e6, m.cpu.pc);
        return 0;
    }
    for (unsigned long i=0;i<n;i++) if(!psx_machine_step(&m)) { printf("stop at %lu pc=%08x\n", i, m.cpu.pc); return 1; }
    double s = (double)(clock()-t0)/CLOCKS_PER_SEC;
    printf("%lu pas en %.3f s = %.1f M instr/s (pc=%08x)\n", n, s, n/s/1e6, m.cpu.pc);
    return 0;
}
