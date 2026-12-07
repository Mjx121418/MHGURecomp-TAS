#pragma once

#include "../cpu.h"

// Install after loading the recompiled game and before starting its threads.
void tas_pacer_install(void);
// Continue at the ROM call after the TAS scheduler gate.
void tas_pacer_resume_boundary(Cpu *cpu);
void tas_pacer_resume_clock(Cpu *cpu);
