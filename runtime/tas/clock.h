// Integer virtual-time arithmetic. No host-clock reads or global runtime state.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define TAS_TICK_HZ UINT64_C(19200000)
#define TAS_FRAME_TICKS UINT64_C(640000)   // 30 Hz
#define TAS_DISPLAY_TICKS UINT64_C(320000) // 60 Hz
#define TAS_SOUND_TICKS UINT64_C(96000)    // 5 ms
#define TAS_NEVER UINT64_MAX              // reserved; never a finite timestamp
#define TAS_DEFAULT_UNIX_EPOCH INT64_C(946684800) // 2000-01-01 00:00:00 UTC
#define TAS_MAX_UNIX_EPOCH (INT64_MAX - (int64_t)((TAS_NEVER - 1) / TAS_TICK_HZ))

// Durations round up so a guest wait cannot finish early. Elapsed time rounds down.
bool tas_ticks_from_ns(uint64_t ns, uint64_t *ticks);
bool tas_ticks_to_ns(uint64_t ticks, uint64_t *ns);
bool tas_tick_deadline(uint64_t now, uint64_t duration_ns, uint64_t *deadline);
// Absolute sample timeline, rounded up once from its origin to avoid per-buffer drift.
bool tas_sample_deadline(uint64_t origin, uint64_t frames, uint32_t rate, uint64_t *deadline);
