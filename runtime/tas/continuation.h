#pragma once

#include <stdbool.h>

#include "../cpu.h"

enum { TAS_CONTINUATION_DEPTH = 1024 };

// Ordered from the outermost guest call to the innermost. The checkpoint owns
// the wait's result separately and must supply it before resuming the caller.
typedef struct {
    uint32_t depth;
    uint32_t returns[TAS_CONTINUATION_DEPTH];
} TasContinuation;

typedef GuestFn (*TasResumeLookup)(uint32_t pc);

void tas_continuation_bind(TasContinuation *stack);
void tas_continuation_push(uint32_t pc);
void tas_continuation_pop(void);
uint32_t tas_continuation_take_pc(void);
bool tas_continuation_known(const TasContinuation *stack, TasResumeLookup lookup);

// The lookup resolves a saved guest address to the generated function that
// owns it. Validate the entire chain before running any guest instructions.
bool tas_continuation_resume(Cpu *cpu, TasResumeLookup lookup);
