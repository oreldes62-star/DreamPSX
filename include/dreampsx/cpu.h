#ifndef DREAMPSX_CPU_H
#define DREAMPSX_CPU_H

#include <stdbool.h>
#include <stdint.h>
#include "dreampsx/bus.h"
#include "dreampsx/gte.h"

#define PSX_CPU_RESET_PC 0xbfc00000u

typedef enum {
    PSX_CPU_STEP_OK = 0,
    PSX_CPU_STEP_FETCH_BUS_ERROR,
    PSX_CPU_STEP_DATA_BUS_ERROR,
    PSX_CPU_STEP_ADDRESS_ERROR_LOAD,
    PSX_CPU_STEP_ADDRESS_ERROR_STORE,
    PSX_CPU_STEP_RESERVED_INSTRUCTION,
    PSX_CPU_STEP_SYSCALL,
    PSX_CPU_STEP_BREAKPOINT,
    PSX_CPU_STEP_OVERFLOW,
    PSX_CPU_STEP_COPROCESSOR_UNUSABLE,
    PSX_CPU_STEP_UNPREDICTABLE,
    PSX_CPU_STEP_TRAP,
    PSX_CPU_STEP_BUS_WAIT
} PsxCpuStepResult;

/* Outstanding bus read, kept separate from the architectural load-delay
 * latch. access_cycles includes the issue cycle; only the remaining cycles
 * are carried into following instructions. */
typedef struct {
    uint32_t remaining_cycles;
    uint8_t destination_register;
    bool active;
} PsxCpuMemoryTransaction;

typedef struct {
    uint32_t gpr[32];
    uint32_t hi;
    uint32_t lo;
    uint32_t pc;
    uint32_t next_pc;
    uint32_t delay_branch_pc;
    uint32_t fault_address;
    uint32_t load_delay_value;
    uint32_t last_step_cycles;
    PsxCpuMemoryTransaction memory_transaction;
    uint32_t hilo_pending_hi;
    uint32_t hilo_pending_lo;
    uint8_t hilo_busy_cycles;
    bool hilo_pending;
    uint8_t load_delay_register;
    bool load_delay_pending;
    bool load_delay_mergeable;
    bool delay_slot_pending;
    bool initialized;
} PsxCpu;

void psx_cpu_reset(PsxCpu *cpu);
uint32_t psx_cpu_read_gpr(const PsxCpu *cpu, unsigned index);
/* GPR source mask for the supported R3000A instruction encodings. */
uint32_t psx_cpu_instruction_gpr_sources(uint32_t instruction);
/* Destination GPR for supported instructions; zero means no GPR write. */
uint8_t psx_cpu_instruction_gpr_destination(uint32_t instruction);
/* True when consumer reads the GPR written by producer. */
bool psx_cpu_instruction_has_gpr_dependency(uint32_t producer,
                                            uint32_t consumer);
void psx_cpu_memory_transaction_begin(PsxCpuMemoryTransaction *transaction,
                                        uint32_t access_cycles);
void psx_cpu_memory_transaction_advance(PsxCpuMemoryTransaction *transaction,
                                         uint32_t elapsed_cycles);
uint32_t psx_cpu_memory_transaction_wait_cycles(
    const PsxCpuMemoryTransaction *transaction, bool dependent_read,
    bool starts_another_read);
void psx_cpu_write_gpr(PsxCpu *cpu, unsigned index, uint32_t value);
bool psx_cpu_fetch_instruction(const PsxCpu *cpu, const PsxBus *bus,
                               uint32_t *instruction);
/* Estimated cycles for the most recent instruction, including HI/LO/GTE
 * interlocks and waits for outstanding data reads. Independent instructions
 * overlap a read; I-cache timing, write queues and bus contention remain
 * outside this timing model.
 */
uint32_t psx_cpu_last_step_cycles(const PsxCpu *cpu);
/* Detailed result lets the machine translate CPU faults into COP0 exceptions. */
PsxCpuStepResult psx_cpu_step_result_with_cop0(
    PsxCpu *cpu, PsxBus *bus, uint32_t *status, uint32_t *cause,
    uint32_t *epc, uint32_t *badvaddr);
PsxCpuStepResult psx_cpu_step_result_with_cop0_gte(
    PsxCpu *cpu, PsxBus *bus, uint32_t *status, uint32_t *cause,
    uint32_t *epc, uint32_t *badvaddr, PsxGte *gte);
/* Compatibility wrappers: true only when an instruction executed. */
bool psx_cpu_step(PsxCpu *cpu, PsxBus *bus);
bool psx_cpu_step_with_cop0(PsxCpu *cpu, PsxBus *bus,
                            uint32_t *status, uint32_t *cause,
                            uint32_t *epc, uint32_t *badvaddr);

#endif
