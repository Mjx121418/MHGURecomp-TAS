#include <string.h>

#include "scheduler.h"

TasSchedResult tas_sched_init(TasScheduler *s, uint64_t boundary_uid) {
    if (!boundary_uid) return TAS_SCHED_INVALID;
    memset(s, 0, sizeof *s);
    s->mode = TAS_SCHED_PAUSED;
    s->boundary_uid = boundary_uid;
    return TAS_SCHED_OK;
}

TasSchedResult tas_sched_capture(const TasScheduler *s, TasSchedulerCheckpoint *checkpoint) {
    if (!s || !checkpoint) return TAS_SCHED_INVALID;
    if (!tas_sched_is_paused(s) || !s->frames) return TAS_SCHED_ORDER;
    const TasSchedThread *boundary = tas_sched_thread(s, s->boundary_uid);
    if (!boundary || boundary->state != TAS_THREAD_READY) return TAS_SCHED_ORDER;
    memset(checkpoint, 0, sizeof *checkpoint);
    checkpoint->now = s->now;
    checkpoint->ready_order = s->ready_order;
    checkpoint->frames = s->frames;
    checkpoint->boundary_uid = s->boundary_uid;
    checkpoint->nthreads = s->nthreads;
    memcpy(checkpoint->threads, s->threads, s->nthreads * sizeof *s->threads);
    for (unsigned i = 0; i < TAS_SCHED_EVENTS; i++)
        if (s->events[i].id) checkpoint->events[i] = s->events[i];
    return TAS_SCHED_OK;
}

static bool valid_checkpoint(const TasSchedulerCheckpoint *checkpoint) {
    if (!checkpoint->frames || !checkpoint->boundary_uid || checkpoint->now == TAS_NEVER ||
        !checkpoint->nthreads || checkpoint->nthreads > TAS_SCHED_THREADS) return false;
    bool boundary_ready = false;
    for (unsigned i = 0; i < checkpoint->nthreads; i++) {
        const TasSchedThread *t = &checkpoint->threads[i];
        if (!t->uid || !t->ready_order || t->ready_order > checkpoint->ready_order ||
            (unsigned)t->reason > TAS_WAKE_SLEEP) return false;
        switch (t->state) {
        case TAS_THREAD_WAITING:
            if ((!t->wait_key && t->deadline == TAS_NEVER) || t->reason != TAS_WAKE_NONE) return false;
            break;
        case TAS_THREAD_READY:
        case TAS_THREAD_DONE:
            if (t->wait_key || t->deadline != TAS_NEVER) return false;
            break;
        default:
            return false;
        }
        if (t->uid == checkpoint->boundary_uid) boundary_ready = t->state == TAS_THREAD_READY;
        for (unsigned j = 0; j < i; j++)
            if (checkpoint->threads[j].uid == t->uid || checkpoint->threads[j].ready_order == t->ready_order)
                return false;
    }
    if (!boundary_ready) return false;
    for (unsigned i = 0; i < TAS_SCHED_EVENTS; i++) {
        const TasSchedEvent *e = &checkpoint->events[i];
        if (!e->id) continue;
        if (e->deadline == TAS_NEVER || e->period == TAS_NEVER) return false;
        for (unsigned j = 0; j < i; j++)
            if (checkpoint->events[j].id == e->id) return false;
    }
    return true;
}

TasSchedResult tas_sched_restore(TasScheduler *s, const TasSchedulerCheckpoint *checkpoint, TasSchedObserver observer) {
    if (!s || !checkpoint || !valid_checkpoint(checkpoint)) return TAS_SCHED_INVALID;
    tas_sched_init(s, checkpoint->boundary_uid);
    s->now = checkpoint->now;
    s->ready_order = checkpoint->ready_order;
    s->frames = checkpoint->frames;
    s->nthreads = checkpoint->nthreads;
    s->observer = observer;
    memcpy(s->threads, checkpoint->threads, s->nthreads * sizeof *s->threads);
    for (unsigned i = 0; i < TAS_SCHED_EVENTS; i++)
        if (checkpoint->events[i].id) s->events[i] = checkpoint->events[i];
    return TAS_SCHED_OK;
}

const TasSchedThread *tas_sched_thread(const TasScheduler *s, uint64_t uid) {
    for (unsigned i = 0; i < s->nthreads; i++)
        if (s->threads[i].uid == uid) return &s->threads[i];
    return NULL;
}
static TasSchedThread *thread(TasScheduler *s, uint64_t uid) {
    return (TasSchedThread *)tas_sched_thread(s, uid);
}
static TasSchedThread *owner(TasScheduler *s, uint64_t uid) {
    return uid && s->owner == uid ? thread(s, uid) : NULL;
}
static bool ticket_room(const TasScheduler *s, uint64_t count) { return count <= UINT64_MAX - s->ready_order; }
static void observe(const TasScheduler *s, TasSchedObservation kind, uint64_t id, uint64_t detail) {
    if (s->observer) s->observer(kind, s->now, id, detail);
}
static void ready(TasScheduler *s, TasSchedThread *t, TasWakeReason reason) {
    if (t->state == TAS_THREAD_WAITING) observe(s, TAS_OBSERVE_WAKE, t->uid, reason);
    t->state = TAS_THREAD_READY;
    t->ready_order = ++s->ready_order;
    t->deadline = TAS_NEVER;
    t->wait_key = 0;
    t->reason = reason;
}

TasSchedResult tas_sched_add_thread(TasScheduler *s, uint64_t uid) {
    if (s->stopped) return TAS_SCHED_ORDER;
    if (!uid || tas_sched_thread(s, uid)) return TAS_SCHED_INVALID;
    if (s->nthreads == TAS_SCHED_THREADS) return TAS_SCHED_LIMIT;
    if (!ticket_room(s, 1)) return TAS_SCHED_OVERFLOW;
    TasSchedThread *t = &s->threads[s->nthreads++];
    t->uid = uid;
    ready(s, t, TAS_WAKE_NONE);
    return TAS_SCHED_OK;
}

static TasSchedEvent *event(TasScheduler *s, uint64_t id) {
    for (unsigned i = 0; i < TAS_SCHED_EVENTS; i++)
        if (s->events[i].id == id) return &s->events[i];
    return NULL;
}
TasSchedResult tas_sched_event(TasScheduler *s, uint64_t id, uint64_t first_tick, uint64_t period) {
    if (s->stopped) return TAS_SCHED_ORDER;
    if (!id || first_tick < s->now || first_tick == TAS_NEVER || period == TAS_NEVER || event(s, id)) return TAS_SCHED_INVALID;
    TasSchedEvent *e = event(s, 0);
    if (!e) return TAS_SCHED_LIMIT;
    *e = (TasSchedEvent){id, first_tick, period};
    return TAS_SCHED_OK;
}
TasSchedResult tas_sched_cancel_event(TasScheduler *s, uint64_t id) {
    if (!id || !event(s, id)) return TAS_SCHED_INVALID;
    if (s->pending_event == id) return TAS_SCHED_ORDER;
    event(s, id)->id = 0;
    return TAS_SCHED_OK;
}

static uint64_t next_deadline(const TasScheduler *s) {
    uint64_t tick = TAS_NEVER;
    for (unsigned i = 0; i < TAS_SCHED_EVENTS; i++)
        if (s->events[i].id && s->events[i].deadline < tick) tick = s->events[i].deadline;
    for (unsigned i = 0; i < s->nthreads; i++)
        if (s->threads[i].state == TAS_THREAD_WAITING && s->threads[i].deadline < tick) tick = s->threads[i].deadline;
    return tick;
}
static TasSchedEvent *due_event(TasScheduler *s) {
    TasSchedEvent *best = NULL;
    for (unsigned i = 0; i < TAS_SCHED_EVENTS; i++) {
        TasSchedEvent *e = &s->events[i];
        if (e->id && e->deadline <= s->now && (!best || e->deadline < best->deadline ||
            (e->deadline == best->deadline && e->id < best->id))) best = e;
    }
    return best;
}
static TasSchedThread *due_thread(TasScheduler *s) {
    TasSchedThread *best = NULL;
    for (unsigned i = 0; i < s->nthreads; i++) {
        TasSchedThread *t = &s->threads[i];
        if (t->state == TAS_THREAD_WAITING && t->deadline <= s->now && (!best || t->deadline < best->deadline ||
            (t->deadline == best->deadline && t->uid < best->uid))) best = t;
    }
    return best;
}

bool tas_sched_can_redispatch(const TasScheduler *s,uint64_t uid) {
    if(!uid || s->stopped || s->owner || s->pending_event || s->mode==TAS_SCHED_PAUSED)return false;
    const TasSchedThread *self=tas_sched_thread(s,uid);
    if(!self || self->state!=TAS_THREAD_READY)return false;
    for(unsigned i=0;i<TAS_SCHED_EVENTS;i++)
        if(s->events[i].id && s->events[i].deadline<=s->now)return false;
    for(unsigned i=0;i<s->nthreads;i++) {
        const TasSchedThread *t=&s->threads[i];
        if(t->state==TAS_THREAD_WAITING && t->deadline<=s->now)return false;
        if(t!=self && t->state==TAS_THREAD_READY && t->ready_order<=self->ready_order)return false;
    }
    return true;
}

TasSchedResult tas_sched_next(TasScheduler *s, TasDispatch *dispatch) {
    if (!dispatch) return TAS_SCHED_INVALID;
    if (s->owner || s->pending_event) return TAS_SCHED_ORDER;
    *dispatch = (TasDispatch){.tick=s->now};
    if (s->stopped) { dispatch->kind = TAS_DISPATCH_FINISHED; return TAS_SCHED_OK; }
    if (s->mode == TAS_SCHED_PAUSED) { dispatch->kind = TAS_DISPATCH_PAUSED; return TAS_SCHED_OK; }
    for (;;) {
        bool active = false;
        for (unsigned i = 0; i < s->nthreads; i++) active |= s->threads[i].state != TAS_THREAD_DONE;
        if (!active) { dispatch->kind = TAS_DISPATCH_FINISHED; return TAS_SCHED_OK; }
        TasSchedEvent *e = due_event(s);
        if (e) {
            s->pending_event = e->id;
            *dispatch = (TasDispatch){TAS_DISPATCH_EVENT, e->id, s->now, TAS_WAKE_NONE};
            observe(s, TAS_OBSERVE_DEVICE, e->id, e->deadline);
            return TAS_SCHED_OK;
        }
        unsigned due = 0;
        for (unsigned i = 0; i < s->nthreads; i++)
            if (s->threads[i].state == TAS_THREAD_WAITING && s->threads[i].deadline <= s->now) due++;
        if (!ticket_room(s, due)) return TAS_SCHED_OVERFLOW;
        TasSchedThread *t;
        while ((t = due_thread(s))) ready(s, t, t->wait_key ? TAS_WAKE_TIMEOUT : TAS_WAKE_SLEEP);
        TasSchedThread *best = NULL;
        for (unsigned i = 0; i < s->nthreads; i++) {
            t = &s->threads[i];
            if (t->state == TAS_THREAD_READY && (!best || t->ready_order < best->ready_order)) best = t;
        }
        if (best) {
            s->owner = best->uid;
            best->state = TAS_THREAD_RUNNING;
            *dispatch = (TasDispatch){TAS_DISPATCH_THREAD, best->uid, s->now, best->reason};
            observe(s, TAS_OBSERVE_DISPATCH, best->uid, best->reason);
            return TAS_SCHED_OK;
        }
        uint64_t deadline = next_deadline(s);
        if (deadline == TAS_NEVER) { dispatch->kind = TAS_DISPATCH_DEADLOCK; dispatch->tick = s->now; return TAS_SCHED_OK; }
        s->now = deadline;
        dispatch->tick = s->now;
    }
}

TasSchedResult tas_sched_event_done(TasScheduler *s, uint64_t id) {
    if (!id || s->pending_event != id) return TAS_SCHED_ORDER;
    TasSchedEvent *e = event(s, id);
    if (e->period && e->period >= TAS_NEVER - e->deadline) return TAS_SCHED_OVERFLOW;
    if (e->period) e->deadline += e->period;  // absolute origin; no host-time drift
    else e->id = 0;
    s->pending_event = 0;
    return TAS_SCHED_OK;
}

TasSchedResult tas_sched_yield(TasScheduler *s, uint64_t uid) {
    TasSchedThread *t = owner(s, uid);
    if (!t) return TAS_SCHED_ORDER;
    if (!ticket_room(s, 1)) return TAS_SCHED_OVERFLOW;
    ready(s, t, TAS_WAKE_NONE);
    s->owner = 0;
    return TAS_SCHED_OK;
}

static TasSchedResult block(TasScheduler *s, uint64_t uid, uint64_t key, uint64_t deadline) {
    TasSchedThread *t = owner(s, uid);
    if (!t) return TAS_SCHED_ORDER;
    t->state = TAS_THREAD_WAITING;
    t->wait_key = key;
    t->deadline = deadline;
    t->reason = TAS_WAKE_NONE;
    s->owner = 0;
    observe(s, TAS_OBSERVE_WAIT, uid, deadline);
    return TAS_SCHED_OK;
}
TasSchedResult tas_sched_sleep(TasScheduler *s, uint64_t uid, uint64_t duration_ns) {
    uint64_t deadline;
    if (!owner(s, uid)) return TAS_SCHED_ORDER;
    if (!duration_ns) return tas_sched_yield(s, uid);
    if (!tas_tick_deadline(s->now, duration_ns, &deadline)) return TAS_SCHED_OVERFLOW;
    return block(s, uid, 0, deadline);
}
TasSchedResult tas_sched_sleep_until(TasScheduler *s, uint64_t uid, uint64_t deadline) {
    if (deadline <= s->now || deadline == TAS_NEVER) return TAS_SCHED_INVALID;
    return block(s, uid, 0, deadline);
}
TasSchedResult tas_sched_wait(TasScheduler *s, uint64_t uid, uint64_t key, int64_t timeout_ns) {
    if (!owner(s, uid)) return TAS_SCHED_ORDER;
    if (!key || timeout_ns < -1) return TAS_SCHED_INVALID;
    uint64_t deadline = TAS_NEVER;
    if (timeout_ns >= 0 && !tas_tick_deadline(s->now, (uint64_t)timeout_ns, &deadline)) return TAS_SCHED_OVERFLOW;
    return block(s, uid, key, deadline);
}
TasSchedResult tas_sched_wait_until(TasScheduler *s, uint64_t uid, uint64_t key, uint64_t deadline) {
    if (!owner(s, uid)) return TAS_SCHED_ORDER;
    if (!key) return TAS_SCHED_INVALID;
    return block(s, uid, key, deadline);
}
TasSchedResult tas_sched_signal(TasScheduler *s, uint64_t key, unsigned count) {
    if (!key) return TAS_SCHED_INVALID;
    if (!s->owner && !s->pending_event) return TAS_SCHED_ORDER;
    unsigned found = 0;
    for (unsigned i = 0; i < s->nthreads; i++)
        if (s->threads[i].state == TAS_THREAD_WAITING && s->threads[i].wait_key == key) found++;
    if (count && count < found) found = count;
    if (!ticket_room(s, found)) return TAS_SCHED_OVERFLOW;
    for (unsigned i = 0; i < found; i++) {
        TasSchedThread *best = NULL;
        for (unsigned j = 0; j < s->nthreads; j++) {
            TasSchedThread *t = &s->threads[j];
            if (t->state == TAS_THREAD_WAITING && t->wait_key == key && (!best || t->uid < best->uid)) best = t;
        }
        ready(s, best, TAS_WAKE_SIGNAL);
    }
    return TAS_SCHED_OK;
}
TasSchedResult tas_sched_exit(TasScheduler *s, uint64_t uid) {
    TasSchedThread *t = owner(s, uid);
    if (!t) return TAS_SCHED_ORDER;
    t->state = TAS_THREAD_DONE;
    s->owner = 0;
    return TAS_SCHED_OK;
}
TasSchedResult tas_sched_boundary(TasScheduler *s, uint64_t uid) {
    if (!owner(s, uid)) return TAS_SCHED_ORDER;
    if (uid != s->boundary_uid) return TAS_SCHED_INVALID;
    if (s->frames == UINT64_MAX) return TAS_SCHED_OVERFLOW;
    TasSchedResult r = tas_sched_yield(s, uid);
    if (r != TAS_SCHED_OK) return r;
    s->frames++;
    if (s->mode == TAS_SCHED_STEP) s->mode = TAS_SCHED_PAUSED;
    return TAS_SCHED_OK;
}
void tas_sched_run(TasScheduler *s) { if (!s->stopped) s->mode = TAS_SCHED_RUNNING; }
void tas_sched_pause(TasScheduler *s) { if (!s->stopped) s->mode = TAS_SCHED_PAUSED; }
bool tas_sched_is_paused(const TasScheduler *s) { return !s->stopped && s->mode == TAS_SCHED_PAUSED && !s->owner && !s->pending_event; }
TasSchedResult tas_sched_step(TasScheduler *s) {
    if (!tas_sched_is_paused(s)) return TAS_SCHED_ORDER;
    s->mode = TAS_SCHED_STEP;
    return TAS_SCHED_OK;
}
TasSchedResult tas_sched_stop(TasScheduler *s) {
    if (s->owner || s->pending_event) return TAS_SCHED_ORDER;
    s->stopped = true;
    s->mode = TAS_SCHED_PAUSED;
    for (unsigned i = 0; i < s->nthreads; i++) {
        s->threads[i].state = TAS_THREAD_DONE;
        s->threads[i].deadline = TAS_NEVER;
        s->threads[i].wait_key = 0;
    }
    memset(s->events, 0, sizeof s->events);
    return TAS_SCHED_OK;
}
