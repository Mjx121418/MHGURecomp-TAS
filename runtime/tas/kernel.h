#pragma once

#include "../kernel.h"
#include "scheduler.h"

// Configure on the controller thread before starting any guest thread. A dispatch either grants one
// guest pthread the execution token or gives the controller an event to deliver and acknowledge.
TasSchedResult kernel_tas_enable(uint64_t update_uid);
bool tas_kernel_enabled(void);
TasSchedResult tas_kernel_run(void);
TasSchedResult tas_kernel_step(void);
TasSchedResult tas_kernel_observe(TasSchedObserver observer);
void tas_kernel_boundary(void);
TasSchedResult tas_kernel_next(TasDispatch *out);
TasSchedResult tas_kernel_event(uint64_t id, uint64_t first_tick, uint64_t period);
TasSchedResult tas_kernel_event_done(uint64_t id);
// A guest with the token can register a callback aligned to virtual tick zero.
// The controller completes its EVENT with deliver(), which runs the callback
// with the guest parked and g_klock released.
#define TAS_EVENT_DISPLAY UINT64_C(0x100000000)
#define TAS_EVENT_AUDIO_RENDERER UINT64_C(0x200000000)
#define TAS_EVENT_AUDIO_OUT UINT64_C(0x300000000)
typedef void (*TasKernelCallback)(void *context);
TasSchedResult tas_kernel_periodic(uint64_t id, uint64_t period, TasKernelCallback callback, void *context);
// A one-shot can rearm itself during delivery. Cancel a pending registration before freeing its context.
TasSchedResult tas_kernel_deadline(uint64_t id, uint64_t tick, TasKernelCallback callback, void *context);
TasSchedResult tas_kernel_cancel(uint64_t id);
TasSchedResult tas_kernel_deliver(uint64_t id);
uint64_t tas_kernel_ticks(void);
void tas_kernel_sleep_until(uint64_t deadline);
uint64_t tas_kernel_random_u64(void);
// The controller sets the epoch before any guest is registered. Calendar reads do not yield.
TasSchedResult tas_kernel_set_unix_epoch(int64_t epoch);
int64_t tas_kernel_unix_epoch(void);
int64_t tas_kernel_unix_now(void);

// Kernel integration. The caller holds g_klock for these operations.
TasSchedResult tas_kernel_configure_locked(uint64_t update_uid);
void tas_kernel_require_source_locked(void);
void tas_kernel_start_locked(KThread *thread);
void tas_kernel_enter_locked(KThread *thread);
void tas_kernel_exit_locked(KThread *thread);
void tas_kernel_wake_locked(KThread *thread);
bool tas_kernel_wait_expired_locked(KThread *thread);
bool tas_kernel_wait_locked(KThread *thread, uint64_t deadline);
void tas_kernel_sleep_locked(KThread *thread, uint64_t duration_ns);
uint64_t tas_kernel_now_locked(void);
uint64_t tas_kernel_blocked_ns_locked(uint64_t start_tick);
