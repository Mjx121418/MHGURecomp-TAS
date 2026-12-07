#include "continuation.h"

#include <assert.h>

static __thread TasContinuation *current;
static __thread uint32_t resume_pc;

void tas_continuation_bind(TasContinuation *stack) {
    assert(!resume_pc);
    current = stack;
}

void tas_continuation_push(uint32_t pc) {
    if (!current) return;
    // Overflow leaves ordinary execution intact. A checkpoint taken before the
    // overflowing calls return cannot be restored.
    uint32_t depth = current->depth++;
    if (depth < TAS_CONTINUATION_DEPTH) current->returns[depth] = pc;
}

void tas_continuation_pop(void) {
    if (!current) return;
    assert(current->depth);
    current->depth--;
}

uint32_t tas_continuation_take_pc(void) {
    uint32_t pc = resume_pc;
    resume_pc = 0;
    return pc;
}

bool tas_continuation_known(const TasContinuation *stack, TasResumeLookup lookup) {
    if (!stack || !lookup || !stack->depth || stack->depth > TAS_CONTINUATION_DEPTH) return false;
    for (uint32_t i = 0; i < stack->depth; i++) {
        if (!stack->returns[i] || !lookup(stack->returns[i])) return false;
    }
    return true;
}

bool tas_continuation_resume(Cpu *cpu, TasResumeLookup lookup) {
    if (!cpu || resume_pc || !tas_continuation_known(current, lookup)) return false;

    while (current->depth) {
        uint32_t pc = current->returns[--current->depth];
        GuestFn fn = lookup(pc);
        resume_pc = pc;
        fn(cpu);
        assert(!resume_pc);
    }
    return true;
}
