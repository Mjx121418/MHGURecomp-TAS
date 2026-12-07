#include "cpu_state.h"

void tas_cpu_capture(const Cpu *cpu, TasCpuCheckpoint *checkpoint) {
    memset(checkpoint, 0, sizeof *checkpoint);
    memcpy(checkpoint->r, cpu->r, sizeof checkpoint->r);
    checkpoint->pc = cpu->pc;
    checkpoint->nf = cpu->nf;
    checkpoint->zf = cpu->zf;
    checkpoint->cf = cpu->cf;
    checkpoint->vf = cpu->vf;
    checkpoint->qf = cpu->qf;
    checkpoint->ge = cpu->ge;
    checkpoint->fpscr = cpu->fpscr;
    checkpoint->tpidruro = cpu->tpidruro;
    checkpoint->tpidrurw = cpu->tpidrurw;
    checkpoint->excl_addr = cpu->excl_addr;
    checkpoint->excl_val = cpu->excl_val;
    memcpy(checkpoint->vectors, cpu->v.d, sizeof checkpoint->vectors);
}

void tas_cpu_restore(Cpu *cpu, const TasCpuCheckpoint *checkpoint, void *thread) {
    memset(cpu, 0, sizeof *cpu);
    memcpy(cpu->r, checkpoint->r, sizeof cpu->r);
    cpu->pc = checkpoint->pc;
    cpu->nf = checkpoint->nf;
    cpu->zf = checkpoint->zf;
    cpu->cf = checkpoint->cf;
    cpu->vf = checkpoint->vf;
    cpu->qf = checkpoint->qf;
    cpu->ge = checkpoint->ge;
    cpu->fpscr = checkpoint->fpscr;
    cpu->tpidruro = checkpoint->tpidruro;
    cpu->tpidrurw = checkpoint->tpidrurw;
    cpu->excl_addr = checkpoint->excl_addr;
    cpu->excl_val = checkpoint->excl_val;
    memcpy(cpu->v.d, checkpoint->vectors, sizeof cpu->v.d);
    cpu->thread = thread;
}
