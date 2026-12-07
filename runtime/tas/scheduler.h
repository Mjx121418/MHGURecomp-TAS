// Deterministic scheduling policy, called serially by an execution adapter.
// Native gating and kernel clocks are supplied by the optional tas/kernel adapter.
#pragma once
#include "clock.h"

#define TAS_SCHED_THREADS 256
#define TAS_SCHED_EVENTS 64

typedef enum {
    TAS_SCHED_OK, TAS_SCHED_INVALID, TAS_SCHED_ORDER, TAS_SCHED_LIMIT, TAS_SCHED_OVERFLOW
} TasSchedResult;
typedef enum { TAS_THREAD_UNUSED, TAS_THREAD_READY, TAS_THREAD_RUNNING, TAS_THREAD_WAITING, TAS_THREAD_DONE } TasThreadState;
typedef enum { TAS_WAKE_NONE, TAS_WAKE_SIGNAL, TAS_WAKE_TIMEOUT, TAS_WAKE_SLEEP } TasWakeReason;
typedef enum { TAS_DISPATCH_THREAD, TAS_DISPATCH_EVENT, TAS_DISPATCH_PAUSED, TAS_DISPATCH_FINISHED, TAS_DISPATCH_DEADLOCK,
               TAS_DISPATCH_CONTROL } TasDispatchKind; // adapter-only mailbox/budget poll; never a guest event
typedef enum { TAS_SCHED_PAUSED, TAS_SCHED_RUNNING, TAS_SCHED_STEP } TasSchedMode;
typedef enum { TAS_OBSERVE_DISPATCH, TAS_OBSERVE_WAIT, TAS_OBSERVE_WAKE, TAS_OBSERVE_DEVICE } TasSchedObservation;
// Called from the serialized scheduler. The observer may record the event without reentering the scheduler.
typedef void (*TasSchedObserver)(TasSchedObservation kind, uint64_t tick, uint64_t id, uint64_t detail);

typedef struct {
    uint64_t uid, ready_order, deadline, wait_key;
    TasThreadState state;
    TasWakeReason reason;
} TasSchedThread;
typedef struct { uint64_t id, deadline, period; } TasSchedEvent;
typedef struct {
    TasDispatchKind kind;
    uint64_t id, tick;
    TasWakeReason reason;
} TasDispatch;
typedef struct {
    uint64_t now, owner, pending_event, ready_order, frames, boundary_uid;
    TasSchedMode mode;
    bool stopped;
    unsigned nthreads;
    TasSchedObserver observer;
    TasSchedThread threads[TAS_SCHED_THREADS];
    TasSchedEvent events[TAS_SCHED_EVENTS];
} TasScheduler;

// Logical state at a completed frame boundary. A fresh controller installs its
// observer and reattaches device callbacks and guest threads by ID.
typedef struct {
    uint64_t now, ready_order, frames, boundary_uid;
    uint32_t nthreads;
    TasSchedThread threads[TAS_SCHED_THREADS];
    TasSchedEvent events[TAS_SCHED_EVENTS];
} TasSchedulerCheckpoint;

TasSchedResult tas_sched_capture(const TasScheduler *s, TasSchedulerCheckpoint *checkpoint);
TasSchedResult tas_sched_restore(TasScheduler *s, const TasSchedulerCheckpoint *checkpoint, TasSchedObserver observer);

// Zero-origin, paused, empty. UIDs are nonzero and cannot be reused, including after exit.
TasSchedResult tas_sched_init(TasScheduler *s, uint64_t boundary_uid);
TasSchedResult tas_sched_add_thread(TasScheduler *s, uint64_t uid);
TasSchedResult tas_sched_event(TasScheduler *s, uint64_t id, uint64_t first_tick, uint64_t period);
TasSchedResult tas_sched_cancel_event(TasScheduler *s, uint64_t id);

// Exactly one execution token: dispatch must be returned by yield/wait/exit/boundary or event_done.
// Due external events precede wait expiration at the same tick; event IDs break ties.
// Equal thread deadlines wake in UID order, then all ready threads use FIFO order.
// Time jumps to the next deadline only with no runnable thread. Host time is never consulted.
TasSchedResult tas_sched_next(TasScheduler *s, TasDispatch *dispatch);
// Conservative, read-only eligibility check. A true result guarantees next()
// selects this ready UID at the current tick without expiring any waits/events.
// Call next() normally afterward; this predicate does not replace that decision.
bool tas_sched_can_redispatch(const TasScheduler *s,uint64_t uid);
TasSchedResult tas_sched_event_done(TasScheduler *s, uint64_t id);
TasSchedResult tas_sched_yield(TasScheduler *s, uint64_t uid);
TasSchedResult tas_sched_sleep(TasScheduler *s, uint64_t uid, uint64_t duration_ns);
TasSchedResult tas_sched_sleep_until(TasScheduler *s, uint64_t uid, uint64_t deadline);
TasSchedResult tas_sched_wait(TasScheduler *s, uint64_t uid, uint64_t key, int64_t timeout_ns);
// Absolute wait deadline, retained across unrelated/spurious notifications.
TasSchedResult tas_sched_wait_until(TasScheduler *s, uint64_t uid, uint64_t key, uint64_t deadline);
// Signal from a current guest token or an in-flight controlled event. count=0 wakes all.
TasSchedResult tas_sched_signal(TasScheduler *s, uint64_t key, unsigned count);
TasSchedResult tas_sched_exit(TasScheduler *s, uint64_t uid);

// A boundary releases the guest token and commits one update position.
// Step runs until one boundary; a worker boundary must not be reported as an update.
TasSchedResult tas_sched_boundary(TasScheduler *s, uint64_t uid);
void tas_sched_run(TasScheduler *s);
void tas_sched_pause(TasScheduler *s);
TasSchedResult tas_sched_step(TasScheduler *s);
// Terminal stop at quiescence. Discards pending work; a stopped model cannot resume.
TasSchedResult tas_sched_stop(TasScheduler *s);
bool tas_sched_is_paused(const TasScheduler *s);
const TasSchedThread *tas_sched_thread(const TasScheduler *s, uint64_t uid);
