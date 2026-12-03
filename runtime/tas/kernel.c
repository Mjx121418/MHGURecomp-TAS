// Serial guest ownership. Native stacks stay on their pthreads, parked behind the kernel condition gates.
#include "kernel.h"

static TasScheduler scheduler;
static KThread *threads[TAS_SCHED_THREADS];
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static pthread_t controller;
static uint64_t entropy_state;
static int64_t unix_epoch = TAS_DEFAULT_UNIX_EPOCH;
static int enabled;

typedef struct {
    uint64_t id;
    TasKernelCallback callback;
    void *context;
    uint64_t next_tick;
    bool periodic;
} TasDeviceEvent;
static TasDeviceEvent device_events[TAS_SCHED_EVENTS];
static bool delivering;

bool tas_kernel_enabled(void) { return __atomic_load_n(&enabled, __ATOMIC_ACQUIRE) != 0; }

static uint64_t uid(const KThread *thread) {
    return thread && thread->tls >= TLS_BASE ? ((uint64_t)thread->tls - TLS_BASE) / 0x200 + 1 : 0;
}

static bool is_controller(void) {
    return !kernel_current_thread() && pthread_equal(controller, pthread_self());
}

static void check(TasSchedResult result, const char *operation) {
    if (result != TAS_SCHED_OK) FATAL("TAS kernel: %s failed (%u)\n", operation, (unsigned)result);
}

TasSchedResult tas_kernel_configure_locked(uint64_t update_uid) {
    if (tas_kernel_enabled()) return TAS_SCHED_ORDER;
    TasSchedResult result = tas_sched_init(&scheduler, update_uid);
    if (result != TAS_SCHED_OK) return result;
    controller = pthread_self();
    __atomic_store_n(&enabled, 1, __ATOMIC_RELEASE);
    return TAS_SCHED_OK;
}

static bool source_authorized_locked(KThread *thread) {
    if (thread) return scheduler.owner == uid(thread);
    return is_controller() && (!scheduler.nthreads || scheduler.pending_event);
}

void tas_kernel_require_source_locked(void) {
    if (!tas_kernel_enabled()) return;
    KThread *thread = kernel_current_thread();
    if (source_authorized_locked(thread)) return;
    FATAL("TAS kernel: operation outside the guest token or a controlled event (thread UID %llu)\n",
          (unsigned long long)uid(thread));
}

uint64_t tas_kernel_now_locked(void) { return scheduler.now; }

uint64_t tas_kernel_blocked_ns_locked(uint64_t start_tick) {
    uint64_t elapsed;
    if (!tas_ticks_to_ns(scheduler.now - start_tick, &elapsed)) FATAL("TAS kernel: blocked duration overflow\n");
    return elapsed;
}

static void await_owner(KThread *thread) {
    uint64_t id = uid(thread);
    const TasSchedThread *state = tas_sched_thread(&scheduler, id);
    if (!state) FATAL("TAS kernel: thread entered before registration\n");
    while (scheduler.owner != id) {
        if (state->state == TAS_THREAD_DONE) FATAL("TAS kernel: exited thread was resumed\n");
        int error = pthread_cond_wait(&thread->cond, &g_klock);
        if (error) FATAL("TAS kernel: guest gate wait failed (%d)\n", error);
    }
}

void tas_kernel_start_locked(KThread *thread) {
    tas_kernel_require_source_locked();
    check(tas_sched_add_thread(&scheduler, uid(thread)), "register thread");
    threads[scheduler.nthreads - 1] = thread;
}

void tas_kernel_enter_locked(KThread *thread) { await_owner(thread); }

void tas_kernel_exit_locked(KThread *thread) {
    tas_kernel_require_source_locked();
    check(tas_sched_exit(&scheduler, uid(thread)), "exit thread");
    pthread_cond_signal(&changed);
}

void tas_kernel_wake_locked(KThread *thread) {
    tas_kernel_require_source_locked();
    const TasSchedThread *state = tas_sched_thread(&scheduler, uid(thread));
    // A notification only interrupts an object wait. SleepThread has no wait key.
    if (state && state->state == TAS_THREAD_WAITING && state->wait_key)
        check(tas_sched_signal(&scheduler, uid(thread), 1), "wake waiter");
}

bool tas_kernel_wait_expired_locked(KThread *thread) {
    if (!tas_kernel_enabled()) return false;
    const TasSchedThread *state = tas_sched_thread(&scheduler, uid(thread));
    // A timed-out thread stays on the Horizon wait list until it next owns the guest token.
    return state && state->state == TAS_THREAD_READY && state->reason == TAS_WAKE_TIMEOUT;
}

bool tas_kernel_wait_locked(KThread *thread, uint64_t deadline) {
    tas_kernel_require_source_locked();
    if (deadline != TAS_NEVER && deadline <= scheduler.now) return false;
    uint64_t id = uid(thread);
    check(tas_sched_wait_until(&scheduler, id, id, deadline), "wait");
    pthread_cond_signal(&changed);
    await_owner(thread);
    return tas_sched_thread(&scheduler, id)->reason != TAS_WAKE_TIMEOUT;
}

void tas_kernel_sleep_locked(KThread *thread, uint64_t duration_ns) {
    tas_kernel_require_source_locked();
    check(tas_sched_sleep(&scheduler, uid(thread), duration_ns), "sleep");
    pthread_cond_signal(&changed);
    await_owner(thread);
}

static bool controller_lock(void) {
    pthread_mutex_lock(&g_klock);
    if (tas_kernel_enabled() && is_controller()) return true;
    pthread_mutex_unlock(&g_klock);
    return false;
}

TasSchedResult tas_kernel_run(void) {
    if (!controller_lock()) return TAS_SCHED_ORDER;
    tas_sched_run(&scheduler);
    pthread_mutex_unlock(&g_klock);
    return TAS_SCHED_OK;
}

TasSchedResult tas_kernel_step(void) {
    if (!controller_lock()) return TAS_SCHED_ORDER;
    TasSchedResult result = tas_sched_step(&scheduler);
    pthread_mutex_unlock(&g_klock);
    return result;
}

TasSchedResult tas_kernel_observe(TasSchedObserver observer) {
    if (!observer) return TAS_SCHED_INVALID;
    if (!controller_lock()) return TAS_SCHED_ORDER;
    TasSchedResult result = TAS_SCHED_OK;
    if (scheduler.nthreads || scheduler.observer) result = TAS_SCHED_ORDER;
    else scheduler.observer = observer;
    pthread_mutex_unlock(&g_klock);
    return result;
}

void tas_kernel_boundary(void) {
    pthread_mutex_lock(&g_klock);
    KThread *thread = kernel_current_thread();
    check(tas_sched_boundary(&scheduler, uid(thread)), "frame boundary");
    pthread_cond_signal(&changed);
    await_owner(thread);
    pthread_mutex_unlock(&g_klock);
}

TasSchedResult tas_kernel_next(TasDispatch *out) {
    if (!out) return TAS_SCHED_INVALID;
    if (!controller_lock()) return TAS_SCHED_ORDER;
    while (scheduler.owner) {
        int error = pthread_cond_wait(&changed, &g_klock);
        if (error) FATAL("TAS kernel: controller gate wait failed (%d)\n", error);
    }
    TasSchedResult result = tas_sched_next(&scheduler, out);
    if (result == TAS_SCHED_OK && out->kind == TAS_DISPATCH_THREAD) {
        const TasSchedThread *thread = tas_sched_thread(&scheduler, out->id);
        pthread_cond_signal(&threads[thread - scheduler.threads]->cond);
    }
    pthread_mutex_unlock(&g_klock);
    return result;
}

TasSchedResult tas_kernel_event(uint64_t id, uint64_t first_tick, uint64_t period) {
    if (!controller_lock()) return TAS_SCHED_ORDER;
    TasSchedResult result = scheduler.owner ? TAS_SCHED_ORDER : tas_sched_event(&scheduler, id, first_tick, period);
    pthread_mutex_unlock(&g_klock);
    return result;
}

static TasDeviceEvent *device_event(uint64_t id) {
    for (unsigned i = 0; i < TAS_SCHED_EVENTS; i++)
        if (device_events[i].id == id) return &device_events[i];
    return NULL;
}

TasSchedResult tas_kernel_event_done(uint64_t id) {
    if (!controller_lock()) return TAS_SCHED_ORDER;
    TasSchedResult result = id && device_event(id) ? TAS_SCHED_ORDER : tas_sched_event_done(&scheduler, id);
    pthread_mutex_unlock(&g_klock);
    return result;
}

TasSchedResult tas_kernel_periodic(uint64_t id, uint64_t period, TasKernelCallback callback, void *context) {
    pthread_mutex_lock(&g_klock);
    TasDeviceEvent *slot = device_event(0);
    TasSchedResult result;
    if (!tas_kernel_enabled() || !source_authorized_locked(kernel_current_thread())) result = TAS_SCHED_ORDER;
    else if (!id || !period || period == TAS_NEVER || !callback || device_event(id)) result = TAS_SCHED_INVALID;
    else if (!slot) result = TAS_SCHED_LIMIT;
    else {
        uint64_t delay = period - scheduler.now % period;
        if (delay >= TAS_NEVER - scheduler.now) result = TAS_SCHED_OVERFLOW;
        else {
            result = tas_sched_event(&scheduler, id, scheduler.now + delay, period);
            if (result == TAS_SCHED_OK)
                *slot = (TasDeviceEvent){.id=id, .callback=callback, .context=context, .periodic=true};
        }
    }
    pthread_mutex_unlock(&g_klock);
    return result;
}

TasSchedResult tas_kernel_deadline(uint64_t id, uint64_t tick, TasKernelCallback callback, void *context) {
    pthread_mutex_lock(&g_klock);
    TasDeviceEvent *slot = id ? device_event(id) : NULL;
    TasSchedResult result;
    if (!tas_kernel_enabled() || !source_authorized_locked(kernel_current_thread())) result = TAS_SCHED_ORDER;
    else if (!id || tick < scheduler.now || tick == TAS_NEVER || !callback) result = TAS_SCHED_INVALID;
    else if (slot) {
        if (slot->periodic || slot->callback != callback || slot->context != context)
            result = TAS_SCHED_INVALID;
        else if (!delivering || scheduler.pending_event != id) result = TAS_SCHED_ORDER;
        else {
            slot->next_tick = tick;
            result = TAS_SCHED_OK;
        }
    } else {
        slot = device_event(0);
        if (!slot) result = TAS_SCHED_LIMIT;
        else {
            result = tas_sched_event(&scheduler, id, tick, 0);
            if (result == TAS_SCHED_OK)
                *slot = (TasDeviceEvent){.id=id, .callback=callback, .context=context, .next_tick=TAS_NEVER};
        }
    }
    pthread_mutex_unlock(&g_klock);
    return result;
}

TasSchedResult tas_kernel_cancel(uint64_t id) {
    pthread_mutex_lock(&g_klock);
    TasDeviceEvent *slot = id ? device_event(id) : NULL;
    TasSchedResult result;
    if (!tas_kernel_enabled() || !source_authorized_locked(kernel_current_thread())) result = TAS_SCHED_ORDER;
    else if (!slot) result = TAS_SCHED_INVALID;
    else {
        result = tas_sched_cancel_event(&scheduler, id);
        if (result == TAS_SCHED_OK) *slot = (TasDeviceEvent){0};
    }
    pthread_mutex_unlock(&g_klock);
    return result;
}

TasSchedResult tas_kernel_deliver(uint64_t id) {
    if (!controller_lock()) return TAS_SCHED_ORDER;
    TasDeviceEvent *slot = id ? device_event(id) : NULL;
    if (delivering || !slot || scheduler.pending_event != id) {
        pthread_mutex_unlock(&g_klock);
        return TAS_SCHED_ORDER;
    }
    delivering = true;
    pthread_mutex_unlock(&g_klock);
    slot->callback(slot->context);
    pthread_mutex_lock(&g_klock);
    TasSchedResult result = tas_sched_event_done(&scheduler, id);
    if (result == TAS_SCHED_OK && !slot->periodic) {
        if (slot->next_tick == TAS_NEVER) *slot = (TasDeviceEvent){0};
        else {
            result = tas_sched_event(&scheduler, id, slot->next_tick, 0);
            slot->next_tick = TAS_NEVER;
        }
    }
    delivering = false;
    pthread_mutex_unlock(&g_klock);
    return result;
}

uint64_t tas_kernel_ticks(void) {
    pthread_mutex_lock(&g_klock);
    uint64_t ticks = scheduler.now;
    KThread *thread = kernel_current_thread();
    // Sample the virtual clock before handing off. A counter read costs zero virtual ticks.
    if (thread) tas_kernel_sleep_locked(thread, 0);
    pthread_mutex_unlock(&g_klock);
    return ticks;
}

TasSchedResult tas_kernel_set_unix_epoch(int64_t epoch) {
    if (!controller_lock()) return TAS_SCHED_ORDER;
    TasSchedResult result = TAS_SCHED_OK;
    if (scheduler.nthreads) result = TAS_SCHED_ORDER;
    else if (epoch < 0 || epoch > TAS_MAX_UNIX_EPOCH) result = TAS_SCHED_INVALID;
    else unix_epoch = epoch;
    pthread_mutex_unlock(&g_klock);
    return result;
}

int64_t tas_kernel_unix_epoch(void) {
    pthread_mutex_lock(&g_klock);
    int64_t epoch = unix_epoch;
    pthread_mutex_unlock(&g_klock);
    return epoch;
}

int64_t tas_kernel_unix_now(void) {
    pthread_mutex_lock(&g_klock);
    int64_t seconds = unix_epoch + (int64_t)(scheduler.now / TAS_TICK_HZ);
    pthread_mutex_unlock(&g_klock);
    return seconds;
}

void tas_kernel_sleep_until(uint64_t deadline) {
    pthread_mutex_lock(&g_klock);
    KThread *thread = kernel_current_thread();
    if (deadline > scheduler.now) {
        check(tas_sched_sleep_until(&scheduler, uid(thread), deadline), "sleep until tick");
        pthread_cond_signal(&changed);
        await_owner(thread);
    }
    pthread_mutex_unlock(&g_klock);
}

uint64_t tas_kernel_random_u64(void) {
    // The same zero-seeded SplitMix64 stream used by the sibling controlled kernel.
    pthread_mutex_lock(&g_klock);
    tas_kernel_require_source_locked();
    uint64_t n = (entropy_state += UINT64_C(0x9e3779b97f4a7c15));
    pthread_mutex_unlock(&g_klock);
    n = (n ^ (n >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    n = (n ^ (n >> 27)) * UINT64_C(0x94d049bb133111eb);
    return n ^ (n >> 31);
}
