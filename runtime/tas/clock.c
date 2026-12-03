#include "clock.h"

bool tas_ticks_from_ns(uint64_t ns, uint64_t *ticks) {
    if (!ticks) return false;
    // 19.2 MHz / 1 GHz = 12/625. The quotient product fits even at UINT64_MAX ns.
    uint64_t value = ns / 625 * 12 + (ns % 625 * 12 + 624) / 625;
    if (value == TAS_NEVER) return false;
    *ticks = value;
    return true;
}

bool tas_ticks_to_ns(uint64_t ticks, uint64_t *ns) {
    if (!ns || ticks == TAS_NEVER) return false;
    uint64_t quotient = ticks / 12, remainder = ticks % 12 * 625 / 12;
    if (quotient > (UINT64_MAX - remainder) / 625) return false;
    *ns = quotient * 625 + remainder;
    return true;
}

bool tas_tick_deadline(uint64_t now, uint64_t duration_ns, uint64_t *deadline) {
    uint64_t duration;
    if (!deadline || now == TAS_NEVER || !tas_ticks_from_ns(duration_ns, &duration) ||
        duration >= TAS_NEVER - now) return false;
    *deadline = now + duration;
    return true;
}

bool tas_sample_deadline(uint64_t origin, uint64_t frames, uint32_t rate, uint64_t *deadline) {
    if (!deadline || !rate || origin == TAS_NEVER) return false;
    unsigned __int128 ticks = ((unsigned __int128)frames*TAS_TICK_HZ+rate-1)/rate;
    if (ticks >= TAS_NEVER-origin) return false;
    *deadline = origin+(uint64_t)ticks;
    return true;
}
