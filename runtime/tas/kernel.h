#pragma once

#include "../kernel.h"
#include "cpu_state.h"
#include "scheduler.h"

typedef struct {
    uint32_t nwait, nsync;
    uint32_t wait_tls[TAS_SCHED_THREADS], sync_tls[TAS_SCHED_THREADS];
} TasWaitLists;

typedef struct {
    TasCpuCheckpoint cpu;
    TasContinuation continuation;
    uint64_t id, park_tick, blocked_ns, wait_deadline;
    uint32_t entry, tls, handle;
    int32_t refs, prio, core;
    uint32_t started, finished, signaled, cancel;
    uint32_t park_point, wait_operation, wait_saved_result;
    uint32_t wait_kind, wait_addr, wait_mutex, wait_tag, wait_result;
    uint32_t sync_handles, sync_count;
} TasThreadCheckpoint;

typedef struct {
    uint32_t primary;
    uint32_t type, refs, signaled;
    uint32_t addr, size;
} TasHandleSlot;

typedef struct { TasHandleSlot slots[KERNEL_HANDLE_SLOTS]; } TasHandleCheckpoint;

// Configure on the controller thread before starting any guest thread. A dispatch either grants one
// guest pthread the execution token or gives the controller an event to deliver and acknowledge.
TasSchedResult kernel_tas_enable(uint64_t update_uid);
bool tas_kernel_enabled(void);
TasSchedResult tas_kernel_run(void);
TasSchedResult tas_kernel_step(void);
TasSchedResult tas_kernel_observe(TasSchedObserver observer);
void tas_kernel_report_continuations(void);
TasSchedResult tas_kernel_test_restart_threads(const char *memory_image);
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
bool tas_kernel_attach_event_locked(uint64_t id, TasKernelCallback callback, void *context);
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
bool tas_kernel_resume_locked(KThread *thread);
void tas_kernel_exit_locked(KThread *thread);
void tas_kernel_wake_locked(KThread *thread);
bool tas_kernel_wait_expired_locked(KThread *thread);
bool tas_kernel_wait_locked(KThread *thread, uint64_t deadline);
void tas_kernel_sleep_locked(KThread *thread, uint64_t duration_ns, TasParkPoint point);
uint64_t tas_kernel_now_locked(void);
uint64_t tas_kernel_blocked_ns_locked(uint64_t start_tick);
bool kernel_tas_capture_wait_lists(TasWaitLists *lists);
bool kernel_tas_restore_wait_lists(const TasWaitLists *lists);
void kernel_tas_capture_thread(const KThread *thread, TasThreadCheckpoint *state);
bool kernel_tas_restore_thread(KThread *thread, const TasThreadCheckpoint *state);
void kernel_tas_capture_handles(TasHandleCheckpoint *state, KObject *objects[KERNEL_HANDLE_SLOTS]);
bool kernel_tas_restore_handles(const TasHandleCheckpoint *state, KObject *const objects[KERNEL_HANDLE_SLOTS]);
bool kernel_tas_write_checkpoint(FILE *file);
bool kernel_tas_read_checkpoint(FILE *file);
KThread *kernel_tas_find_thread(uint64_t uid);
