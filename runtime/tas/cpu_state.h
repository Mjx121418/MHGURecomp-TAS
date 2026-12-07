#pragma once

#include "../cpu.h"

// Architectural state, independent of the host thread object's address and
// the padding used by the in-process recompiler ABI.
typedef struct {
    uint32_t r[16];
    uint32_t pc, nf, zf, cf, vf, qf, ge, fpscr;
    uint32_t tpidruro, tpidrurw, excl_addr;
    uint64_t excl_val;
    uint64_t vectors[32];
} TasCpuCheckpoint;

void tas_cpu_capture(const Cpu *cpu, TasCpuCheckpoint *checkpoint);
void tas_cpu_restore(Cpu *cpu, const TasCpuCheckpoint *checkpoint, void *thread);
