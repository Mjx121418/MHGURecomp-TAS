// Kernel object types shared by kernel.c and the IPC / service layer.
#pragma once
#include <setjmp.h>

#include "rt.h"
#include "tas/continuation.h"

typedef enum { KOBJ_THREAD = 1, KOBJ_EVENT, KOBJ_SESSION, KOBJ_SHMEM, KOBJ_TMEM } KType;
enum { KERNEL_HANDLE_SLOTS = 4096 };
typedef enum { WAIT_NONE = 0, WAIT_MUTEX, WAIT_CONDVAR, WAIT_ARBITER } WaitKind;
typedef enum {
    TAS_PARK_NONE, TAS_PARK_ENTRY, TAS_PARK_WAIT, TAS_PARK_SLEEP, TAS_PARK_CLOCK, TAS_PARK_DEADLINE, TAS_PARK_BOUNDARY
} TasParkPoint;
typedef enum {
    TAS_WAIT_NONE, TAS_WAIT_SYNC, TAS_WAIT_LOCK, TAS_WAIT_CONDITION, TAS_WAIT_REACQUIRE, TAS_WAIT_ADDRESS
} TasWaitOperation;
typedef struct {
    TasWaitOperation operation;
    uint64_t deadline;
    uint32_t result;  // result of the condition wait while reacquiring its mutex
} TasPendingWait;
enum { KTHREAD_EXIT = 1, KTHREAD_RESTART = 2 };

typedef struct KObject {
    KType type;
    int refs;
    bool signaled;
} KObject;

typedef KObject KEvent;

struct KThread {
    KObject obj;  // signaled when the thread exits
    Cpu cpu;
    TasContinuation *continuation;
    TasParkPoint tas_park_point;  // protected by g_klock
    uint64_t tas_park_tick, tas_blocked_ns;
    TasPendingWait tas_pending_wait;
    bool tas_restart_requested, tas_resume_pending;
    pthread_t host;
    uint32_t entry, tls;
    uint64_t id;
    uint32_t handle;
    int prio, core;
    bool cancel, in_sync_wait;
    uint32_t sync_handles, sync_count;  // (debug dump) what WaitSynchronization waits on
    // wait state (protected by g_klock)
    WaitKind wait_kind;
    uint32_t wait_addr, wait_mutex;
    uint32_t wait_tag, wait_result;
    KThread *wnext;
    KThread *snext;        // in WaitSynchronization (g_syncwaiters)
    pthread_cond_t cond;   // each thread sleeps on its own condition; wakers signal it directly
    jmp_buf unwind;        // svcExitThread: back to thread_main
    bool started, finished;
    KThread *anext;        // every thread (g_klock)
};

typedef struct KSharedMem {
    KObject obj;
    uint32_t size, guest_addr;  // guest_addr: where the guest mapped it (0 if not mapped)
    void (*on_map)(struct KSharedMem *s);  // the HLE owner fills initial contents
    void *owner;
} KSharedMem;

KSharedMem *kernel_create_shared_memory(uint32_t size, void (*on_map)(KSharedMem *), uint32_t *handle);

typedef struct {
    KObject obj;
    uint32_t addr, size;
} KTransferMem;

extern pthread_mutex_t g_klock;
extern KThread *g_waitlist;

KObject *handle_get(uint32_t h);
uint32_t kernel_new_handle(KObject *o);
void kernel_signal(KObject *o);  // caller holds g_klock
KEvent *kernel_create_event_pair(uint32_t *writable, uint32_t *readable);
KThread *kernel_current_thread(void);
uint32_t kernel_heap_size(void);
void kernel_tas_report_objects_locked(void);
size_t kernel_tas_test_rebuild_ipc_locked(void);
bool kernel_tas_can_resume(const KThread *thread);
void kernel_tas_spawn_resumed(KThread *thread);
extern __thread uint64_t g_blocked_ns;
