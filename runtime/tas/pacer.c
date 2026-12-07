#include <math.h>

#include "kernel.h"
#include "pacer.h"

enum { PACER = 0x00da5824, CLOCK_WRAPPER = 0x00a3ec90, POLL_RETURN = 0x00da5d50 };

static uint64_t poll_deadline(const Cpu *cpu) {
    // The ROM adds the scaled change in adjusted ticks (r8) to its
    // accumulated clock (r4), then measures the step from r9.
    uint64_t excluded = LD64(cpu->r[11] + 0x38238);
    uint64_t previous = LD64(cpu->r[8]);
    int64_t elapsed = (int64_t)(LD64(cpu->r[4]) - LD64(cpu->r[9]));
    double scale = LDF(cpu->r[11] + 0x38);
    double frequency = cpu->v.df[9];
    float target = cpu->v.f[20];
    if (!isfinite(frequency) || frequency <= 0 || !isfinite(scale) || scale <= 0 ||
        !isfinite(target) || target <= 0 || previous >= TAS_NEVER - excluded)
        FATAL("TAS frame clock: invalid limiter state\n");
    if ((float)((double)INT64_MAX / frequency) < target)
        FATAL("TAS frame clock: limiter deadline overflow\n");

    // Find the first elapsed game tick that passes the ROM's float comparison.
    uint64_t first = 0, last = INT64_MAX;
    while (first < last) {
        uint64_t mid = first + (last - first) / 2;
        if ((float)((double)mid / frequency) >= target) last = mid;
        else first = mid + 1;
    }

    uint64_t origin = previous + excluded;
    if (elapsed >= (int64_t)first) return origin;
    uint64_t remaining = first - (uint64_t)elapsed;
    if (remaining > INT64_MAX) FATAL("TAS frame clock: limiter deadline overflow\n");

    // Find the first raw tick whose scaled, truncated increment covers the gap.
    first = 0;
    last = TAS_NEVER - 1 - origin;
    if (last > INT64_MAX) last = INT64_MAX;
    while (first < last) {
        uint64_t mid = first + (last - first) / 2;
        double scaled = (double)mid * scale;
        if (scaled >= 0x1p63 || (uint64_t)scaled >= remaining) last = mid;
        else first = mid + 1;
    }
    double scaled = (double)first * scale;
    if (scaled >= 0x1p63 || (uint64_t)scaled < remaining)
        FATAL("TAS frame clock: limiter deadline overflow\n");
    return origin + first;
}

void tas_pacer_resume_clock(Cpu *cpu) {
    fnhook_call_original(cpu, CLOCK_WRAPPER);
}

void tas_pacer_resume_boundary(Cpu *cpu) {
    fnhook_call_original(cpu, PACER);
}

static void read_clock(Cpu *cpu) {
    if (cpu->r[14] == POLL_RETURN) tas_kernel_sleep_until(poll_deadline(cpu));
    tas_pacer_resume_clock(cpu);
}

static void enter_pacer(Cpu *cpu) {
    tas_kernel_boundary();
    tas_pacer_resume_boundary(cpu);
}

void tas_pacer_install(void) {
    if (fnhook_get(CLOCK_WRAPPER) || fnhook_get(PACER) ||
        !fnhook_set(CLOCK_WRAPPER, hle_register("<tas_frame_clock>", read_clock)) ||
        !fnhook_set(PACER, hle_register("<tas_frame_boundary>", enter_pacer)))
        FATAL("TAS frame clock: could not install limiter hooks\n");
}
