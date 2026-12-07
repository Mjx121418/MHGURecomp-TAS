// Serial guest ownership. Native stacks stay on their pthreads, parked behind the kernel condition gates.
#include <stdlib.h>

#include "../ipc.h"
#include "../nvn/nvn.h"
#include "../nvn/state.h"
#include "kernel.h"
#include "memory_state.h"
#include "savestate.h"
#include "video.h"

extern bool ldn_net_up(void);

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
    while (scheduler.owner != id && !thread->tas_restart_requested) {
        if (state->state == TAS_THREAD_DONE) FATAL("TAS kernel: exited thread was resumed\n");
        int error = pthread_cond_wait(&thread->cond, &g_klock);
        if (error) FATAL("TAS kernel: guest gate wait failed (%d)\n", error);
    }
    if (thread->tas_restart_requested) {
        pthread_mutex_unlock(&g_klock);
        longjmp(thread->unwind, KTHREAD_RESTART);
    }
}

static void park(KThread *thread, TasParkPoint point) {
    thread->tas_park_point = point;
    thread->tas_park_tick = scheduler.now;
    thread->tas_blocked_ns = g_blocked_ns;
    await_owner(thread);
    thread->tas_park_point = TAS_PARK_NONE;
}

void tas_kernel_start_locked(KThread *thread) {
    tas_kernel_require_source_locked();
    check(tas_sched_add_thread(&scheduler, uid(thread)), "register thread");
    threads[scheduler.nthreads - 1] = thread;
}

void tas_kernel_enter_locked(KThread *thread) { park(thread, TAS_PARK_ENTRY); }

bool tas_kernel_resume_locked(KThread *thread) {
    await_owner(thread);
    thread->tas_park_point = TAS_PARK_NONE;
    return tas_sched_thread(&scheduler, uid(thread))->reason != TAS_WAKE_TIMEOUT;
}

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
    park(thread, TAS_PARK_WAIT);
    return tas_sched_thread(&scheduler, id)->reason != TAS_WAKE_TIMEOUT;
}

void tas_kernel_sleep_locked(KThread *thread, uint64_t duration_ns, TasParkPoint point) {
    tas_kernel_require_source_locked();
    check(tas_sched_sleep(&scheduler, uid(thread), duration_ns), "sleep");
    pthread_cond_signal(&changed);
    park(thread, point);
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

static const char *park_name(const KThread *thread) {
    switch (thread->tas_park_point) {
    case TAS_PARK_ENTRY: return "thread entry";
    case TAS_PARK_BOUNDARY: return "frame boundary";
    case TAS_PARK_SLEEP: return "SleepThread";
    case TAS_PARK_CLOCK: return "clock read";
    case TAS_PARK_DEADLINE: return "frame limiter deadline";
    case TAS_PARK_WAIT:
        if (thread->in_sync_wait) return "synchronization wait";
        switch (thread->wait_kind) {
        case WAIT_MUTEX: return "mutex wait";
        case WAIT_CONDVAR: return "condition wait";
        case WAIT_ARBITER: return "address wait";
        default: return "completed object wait";
        }
    default: return "no recorded park point";
    }
}

void tas_kernel_report_continuations(void) {
    if (!controller_lock()) return;
    if (tas_sched_is_paused(&scheduler)) {
        for (unsigned i = 0; i < scheduler.nthreads; i++) {
            const TasSchedThread *state = &scheduler.threads[i];
            if (state->state == TAS_THREAD_DONE) continue;
            const KThread *thread = threads[i];
            const TasContinuation *stack = thread->continuation;
            bool known = tas_continuation_known(stack, dispatch_resume_lookup);
            LOG("[tas] thread %llu parked at %s (tick %llu), %u return sites (%s) at checkpoint %llu\n",
                (unsigned long long)state->uid, park_name(thread), (unsigned long long)thread->tas_park_tick,
                stack ? (unsigned)stack->depth : 0,
                known ? "all recognized" : "incomplete chain", (unsigned long long)scheduler.frames);
        }
        kernel_tas_report_objects_locked();
    }
    pthread_mutex_unlock(&g_klock);
}

TasSchedResult tas_kernel_test_restart_threads(const char *memory_image) {
    if (!controller_lock()) return TAS_SCHED_ORDER;
    KThread *live[TAS_SCHED_THREADS];
    unsigned count = 0;
    TasSchedulerCheckpoint checkpoint;
    TasWaitLists lists;
    TasSchedObserver observer = scheduler.observer;
    if (delivering || g_rt_unwind || tas_sched_capture(&scheduler, &checkpoint) != TAS_SCHED_OK ||
        !kernel_tas_capture_wait_lists(&lists)) {
        pthread_mutex_unlock(&g_klock);
        return TAS_SCHED_ORDER;
    }
    for (unsigned i = 0; i < scheduler.nthreads; i++) {
        if (scheduler.threads[i].state == TAS_THREAD_DONE) continue;
        if (threads[i]->tas_resume_pending || !kernel_tas_can_resume(threads[i])) {
            LOG("[tas] cannot restart thread %llu parked at %s\n",
                (unsigned long long)scheduler.threads[i].uid, park_name(threads[i]));
            pthread_mutex_unlock(&g_klock);
            return TAS_SCHED_ORDER;
        }
        live[count++] = threads[i];
    }
    if (memory_image) {
        FILE *file = fopen(memory_image, "wbx");
        if (!file) FATAL("TAS kernel: cannot create memory image %s\n", memory_image);
        bool saved = tas_memory_capture(file);
        if (fclose(file) || !saved) {
            remove(memory_image);
            FATAL("TAS kernel: cannot complete memory image %s\n", memory_image);
        }
    }
    TasThreadCheckpoint *saved = calloc(count, sizeof *saved);
    if (!saved) FATAL("TAS kernel: could not allocate thread checkpoint\n");
    for (unsigned i = 0; i < count; i++) {
        kernel_tas_capture_thread(live[i], &saved[i]);
        live[i]->tas_restart_requested = true;
        pthread_cond_signal(&live[i]->cond);
    }
    pthread_mutex_unlock(&g_klock);
    for (unsigned i = 0; i < count; i++) {
        KThread *thread = live[i];
        int error = pthread_join(thread->host, NULL);
        if (error) FATAL("TAS kernel: join while replacing parked thread failed (%d)\n", error);
    }
    pthread_mutex_lock(&g_klock);
    for (unsigned i = 0; i < count; i++)
        if (!kernel_tas_restore_thread(live[i], &saved[i]))
            FATAL("TAS kernel: could not restore thread checkpoint\n");
    free(saved);
    if (!kernel_tas_restore_wait_lists(&lists)) FATAL("TAS kernel: could not rebuild object wait lists\n");
    size_t rebuilt = kernel_tas_test_rebuild_ipc_locked();
    check(tas_sched_restore(&scheduler, &checkpoint, observer), "restore scheduler checkpoint");
    pthread_mutex_unlock(&g_klock);
    for (unsigned i = 0; i < count; i++) kernel_tas_spawn_resumed(live[i]);
    LOG("[tas] replaced %u parked host threads at checkpoint %llu\n", count, (unsigned long long)scheduler.frames);
    LOG("[tas] rebuilt %zu stateless IPC services\n", rebuilt);
    return TAS_SCHED_OK;
}

void tas_kernel_boundary(void) {
    pthread_mutex_lock(&g_klock);
    KThread *thread = kernel_current_thread();
    check(tas_sched_boundary(&scheduler, uid(thread)), "frame boundary");
    pthread_cond_signal(&changed);
    park(thread, TAS_PARK_BOUNDARY);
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

bool tas_kernel_attach_event_locked(uint64_t id, TasKernelCallback callback, void *context) {
    if (!id || !callback || device_event(id)) return false;
    TasDeviceEvent *slot = device_event(0);
    if (!slot) return false;
    for (unsigned i = 0; i < TAS_SCHED_EVENTS; i++) {
        const TasSchedEvent *event = &scheduler.events[i];
        if (event->id != id) continue;
        *slot = (TasDeviceEvent){.id = id, .callback = callback, .context = context,
                                 .next_tick = TAS_NEVER, .periodic = event->period != 0};
        return true;
    }
    return false;
}

static bool checkpoint_devices(FILE *file, bool restore) {
    return audio_checkpoint_ordinals(file, restore) && vi_checkpoint_host(file, restore) &&
           am_checkpoint_host(file, restore) && time_checkpoint_host(file, restore) &&
           hid_checkpoint_host(file, restore) && movie_checkpoint_host(file, restore) && swkbd_checkpoint_host(file, restore) &&
           input_checkpoint_host(file, restore) && tas_input_checkpoint_host(file, restore);
}

const char *tas_kernel_checkpoint_restriction(void) {
    if (!nvn_tas_enabled()) return "This build has no NVN continuation heap.";
    if (tas_video_enabled()) return "Video export is active.";
    if (ldn_net_up()) return "External multiplayer is active.";
    if (!movie_can_checkpoint()) return "Wait for movie playback to finish before saving.";
    if (!swkbd_can_checkpoint()) return "Close the software keyboard before saving.";
    return NULL;
}

bool tas_kernel_write_state(FILE *file, uint64_t frame) {
    const char *restriction = tas_kernel_checkpoint_restriction();
    if (restriction) {
        LOG("[tas] native savestate unavailable: %s\n", restriction);
        return false;
    }
    if (!controller_lock()) return false;
    TasSchedulerCheckpoint checkpoint;
    bool ok = !delivering && !g_rt_unwind && frame == scheduler.frames &&
              tas_sched_capture(&scheduler, &checkpoint) == TAS_SCHED_OK;
    for (unsigned i = 0; ok && i < scheduler.nthreads; i++) {
        if (scheduler.threads[i].state == TAS_THREAD_DONE) continue;
        // A restored thread that has yet to wake still owns the original parked continuation.
        ok = kernel_tas_can_resume(threads[i]);
        if (!ok) LOG("[tas] thread %llu parked at %s cannot be saved\n",
                     (unsigned long long)scheduler.threads[i].uid, park_name(threads[i]));
    }
    if (ok && !(ok = renderer_prepare_checkpoint())) LOG("[tas] could not quiesce the renderer\n");
    ok = ok && fwrite(&checkpoint, sizeof checkpoint, 1, file) == 1 &&
         fwrite(&unix_epoch, sizeof unix_epoch, 1, file) == 1 &&
         fwrite(&entropy_state, sizeof entropy_state, 1, file) == 1 &&
         hle_write_state(file) && tas_memory_capture(file) &&
         kernel_tas_write_checkpoint(file) && checkpoint_devices(file, false);
    if (ok && !(ok = renderer_checkpoint(file, false))) LOG("[tas] could not capture renderer state\n");
    pthread_mutex_unlock(&g_klock);
    return ok;
}

bool tas_kernel_read_state(FILE *file, uint64_t *frame, uint64_t *tick, uint64_t limit) {
    if (!controller_lock()) return false;
    TasSchedulerCheckpoint checkpoint;
    int64_t epoch;
    bool ok = !scheduler.nthreads && fread(&checkpoint, sizeof checkpoint, 1, file) == 1 &&
              checkpoint.frames < limit && fread(&epoch, sizeof epoch, 1, file) == 1 && epoch == unix_epoch &&
              fread(&entropy_state, sizeof entropy_state, 1, file) == 1 &&
              tas_sched_restore(&scheduler, &checkpoint, scheduler.observer) == TAS_SCHED_OK;
    if (!ok) LOG("[tas] invalid checkpoint scheduler, epoch, or replay limit\n");
    else if (!(ok = hle_read_state(file))) LOG("[tas] could not restore HLE table\n");
    else if (!(ok = tas_memory_restore(file) && nvn_tas_attach())) LOG("[tas] could not restore the guest and NVN memory\n");
    else if (!(ok = kernel_tas_read_checkpoint(file))) LOG("[tas] could not restore kernel objects and IPC sessions\n");
    else if (!(ok = checkpoint_devices(file, true))) LOG("[tas] could not restore device state\n");
    else if (!(ok = renderer_checkpoint(file, true))) LOG("[tas] could not restore renderer state\n");
    ok = ok && fgetc(file) == EOF && !ferror(file);
    for (unsigned i = 0; ok && i < TAS_SCHED_EVENTS; i++)
        if (scheduler.events[i].id && !device_event(scheduler.events[i].id)) ok = false;
    for (unsigned i = 0; ok && i < scheduler.nthreads; i++) {
        const TasSchedThread *state = &scheduler.threads[i];
        KThread *thread = kernel_tas_find_thread(state->uid);
        ok = thread && thread->started && thread->finished == (state->state == TAS_THREAD_DONE) &&
             (thread->finished || kernel_tas_can_resume(thread));
        if (ok) threads[i] = thread;
    }
    if (ok) {
        *frame = scheduler.frames;
        *tick = scheduler.now;
        g_present_count = nvn_state->presents;
    }
    pthread_mutex_unlock(&g_klock);
    if (ok)
        for (unsigned i = 0; i < scheduler.nthreads; i++)
            if (scheduler.threads[i].state != TAS_THREAD_DONE) kernel_tas_spawn_resumed(threads[i]);
    return ok;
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
    if (thread) tas_kernel_sleep_locked(thread, 0, TAS_PARK_CLOCK);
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
        park(thread, TAS_PARK_DEADLINE);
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
