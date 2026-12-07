// Fresh-process test for generated TAS continuations. The file is a private
// fixture for this executable, independent of the eventual savestate format.
#include <assert.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>

#include "rt.h"
#include "nvn/nvn.h"
#include "nvn/state.h"
#include "tas/continuation.h"
#include "tas/cpu_state.h"
#include "tas/memory_state.h"
#include "tas/scheduler.h"

enum { UPDATE = 1, WORKER = 2, WAKE_EVENT = 3, WAIT_KEY = 4, RESULT = 55 };
#define DATA UINT32_C(0x40000000)
#define MEMORY_SIZE UINT32_C(0x4000)
#define ZERO_DATA UINT32_C(0x40200000)
#define SPARSE_DATA UINT32_C(0x40400000)

typedef struct {
    TasSchedulerCheckpoint scheduler;
    TasContinuation continuation;
    TasCpuCheckpoint cpu;
} Fixture;

static Fixture fixture;
static TasScheduler scheduler;
static Cpu guest_cpu;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static bool parked, granted, stopping, finished;
volatile int g_fnprof;
uint8_t g_fnhook[0x201000 >> 5];

void f_200000(Cpu *cpu);
void f_200040(Cpu *cpu);
GuestFn fixture_resume_lookup(uint32_t pc);

const char *rt_host_fn_name(uint64_t pc, uint64_t *offset) {
    (void)pc; (void)offset;
    return NULL;
}

void rt_fault_report(const char *what, uint64_t fault_addr, uint64_t host_pc, uint64_t host_lr) {
    fprintf(stderr, "%s (address %" PRIx64 ", pc %" PRIx64 ", lr %" PRIx64 ")\n",
            what, fault_addr, host_pc, host_lr);
    abort();
}

void rt_fatal_trace(void) { abort(); }

void fnprof_hit(uint32_t pc, uint32_t lr, uint32_t r0) {
    (void)pc; (void)lr; (void)r0;
    abort();
}

int fnhook_enter(Cpu *cpu, uint32_t addr) {
    (void)cpu; (void)addr;
    abort();
}

void rt_udf(Cpu *cpu, uint32_t pc) {
    (void)cpu;
    fprintf(stderr, "Invalid guest resume address %08" PRIx32 "\n", pc);
    abort();
}

void rt_dispatch(Cpu *cpu) {
    assert(cpu->pc == 0x200040);
    f_200040(cpu);
}

void rt_svc(Cpu *cpu, uint32_t imm, uint32_t pc) {
    assert(imm == 0x18 && pc == 0x200048);
    assert(pthread_mutex_lock(&lock) == 0);
    assert(tas_sched_wait_until(&scheduler, WORKER, WAIT_KEY, 1000) == TAS_SCHED_OK);
    parked = true;
    assert(pthread_cond_signal(&changed) == 0);
    while (!granted && !stopping) assert(pthread_cond_wait(&changed, &lock) == 0);
    assert(pthread_mutex_unlock(&lock) == 0);
    if (stopping) pthread_exit(NULL);
    cpu->r[0] = RESULT;
}

static void *worker(void *restore) {
    tas_continuation_bind(&fixture.continuation);
    if (restore) {
        // The wait completed by signal. Supply the SVC result before returning
        // to its guest callers. This process has no parked native call stack.
        guest_cpu.r[0] = RESULT;
        assert(tas_continuation_resume(&guest_cpu, fixture_resume_lookup));
    } else {
        f_200000(&guest_cpu);
    }
    assert(fixture.continuation.depth == 0);
    assert(pthread_mutex_lock(&lock) == 0);
    assert(tas_sched_exit(&scheduler, WORKER) == TAS_SCHED_OK);
    finished = true;
    assert(pthread_cond_signal(&changed) == 0);
    assert(pthread_mutex_unlock(&lock) == 0);
    return NULL;
}

static pthread_t park_worker(void) {
    TasScheduler *s = &scheduler;
    TasDispatch dispatch;
    assert(tas_sched_init(s, UPDATE) == TAS_SCHED_OK);
    assert(tas_sched_capture(s, &fixture.scheduler) == TAS_SCHED_ORDER);
    assert(tas_sched_add_thread(s, WORKER) == TAS_SCHED_OK);
    assert(tas_sched_add_thread(s, UPDATE) == TAS_SCHED_OK);
    assert(tas_sched_event(s, WAKE_EVENT, 500, 0) == TAS_SCHED_OK);
    assert(tas_sched_step(s) == TAS_SCHED_OK);
    assert(tas_sched_next(s, &dispatch) == TAS_SCHED_OK && dispatch.id == WORKER);
    assert(tas_sched_capture(s, &fixture.scheduler) == TAS_SCHED_ORDER);
    guest_cpu.thread = &scheduler;
    guest_cpu.cf = 1;
    guest_cpu.tpidruro = UINT32_C(0x100fe00);
    guest_cpu.excl_addr = DATA;
    guest_cpu.excl_val = UINT64_C(0x9abcdef012345678);
    guest_cpu.v.d[31] = UINT64_C(0x7ff8000000001979);
    guest_cpu.r[0] = 5;
    guest_cpu.r[2] = DATA;
    guest_cpu.r[4] = 0x200040;
    guest_cpu.r[13] = DATA + MEMORY_SIZE;

    pthread_t thread;
    assert(pthread_create(&thread, NULL, worker, NULL) == 0);
    assert(pthread_mutex_lock(&lock) == 0);
    while (!parked) assert(pthread_cond_wait(&changed, &lock) == 0);
    assert(tas_sched_next(s, &dispatch) == TAS_SCHED_OK && dispatch.id == UPDATE);
    assert(tas_sched_boundary(s, UPDATE) == TAS_SCHED_OK);
    assert(pthread_mutex_unlock(&lock) == 0);

    assert(tas_sched_is_paused(s));
    assert(guest_cpu.r[13] == DATA + MEMORY_SIZE - 8);
    assert(fixture.continuation.depth == 3);
    assert(fixture.continuation.returns[0] == 0x200008);
    assert(fixture.continuation.returns[1] == 0x200028);
    assert(fixture.continuation.returns[2] == 0x20004c);
    assert(LD32(DATA) == 6);
    return thread;
}

static void log_event(TasSchedObservation kind, uint64_t tick, uint64_t id, uint64_t detail) {
    printf("%u at %" PRIu64 " thread or event %" PRIu64 " detail %" PRIu64 "\n", (unsigned)kind, tick, id, detail);
}

static void finish_run(bool restore, pthread_t thread) {
    TasScheduler *s = &scheduler;
    TasDispatch dispatch;
    assert(pthread_mutex_lock(&lock) == 0);
    s->observer = log_event;
    assert(tas_sched_step(s) == TAS_SCHED_OK);
    assert(tas_sched_next(s, &dispatch) == TAS_SCHED_OK && dispatch.id == UPDATE);
    assert(tas_sched_exit(s, UPDATE) == TAS_SCHED_OK);
    assert(tas_sched_next(s, &dispatch) == TAS_SCHED_OK && dispatch.kind == TAS_DISPATCH_EVENT && dispatch.tick == 500);
    assert(tas_sched_signal(s, WAIT_KEY, 1) == TAS_SCHED_OK);
    assert(tas_sched_event_done(s, WAKE_EVENT) == TAS_SCHED_OK);
    assert(tas_sched_next(s, &dispatch) == TAS_SCHED_OK && dispatch.id == WORKER && dispatch.reason == TAS_WAKE_SIGNAL);
    if (restore) {
        assert(pthread_create(&thread, NULL, worker, &restore) == 0);
    } else {
        granted = true;
        assert(pthread_cond_signal(&changed) == 0);
    }
    while (!finished) assert(pthread_cond_wait(&changed, &lock) == 0);
    assert(tas_sched_next(s, &dispatch) == TAS_SCHED_OK && dispatch.kind == TAS_DISPATCH_FINISHED);
    assert(pthread_mutex_unlock(&lock) == 0);
    assert(pthread_join(thread, NULL) == 0);

    assert(guest_cpu.thread == &scheduler);
    assert(guest_cpu.cf == 1 && guest_cpu.tpidruro == UINT32_C(0x100fe00));
    assert(guest_cpu.excl_addr == DATA && guest_cpu.excl_val == UINT64_C(0x9abcdef012345678));
    assert(guest_cpu.v.d[31] == UINT64_C(0x7ff8000000001979));
    assert(guest_cpu.r[0] == RESULT + 7 + 5 + 3);
    assert(guest_cpu.r[13] == DATA + MEMORY_SIZE);
    assert(LD32(DATA) == 6);
    printf("r0=%u sp=%08x memory=%u\n", guest_cpu.r[0], guest_cpu.r[13], LD32(DATA));
}

static void reject_invalid_chain(void) {
    TasContinuation invalid = fixture.continuation;
    invalid.returns[0] = 0x200010;
    tas_continuation_bind(&invalid);
    assert(!tas_continuation_resume(&guest_cpu, fixture_resume_lookup));
    assert(invalid.depth == 3 && guest_cpu.r[0] == 6);
    invalid.returns[0] = 0;  // A pending return through a native helper.
    assert(!tas_continuation_resume(&guest_cpu, fixture_resume_lookup));
    invalid.depth = TAS_CONTINUATION_DEPTH + 1;
    assert(!tas_continuation_resume(&guest_cpu, fixture_resume_lookup));
    tas_continuation_bind(NULL);
}

static void reject_invalid_schedule(void) {
    TasSchedulerCheckpoint invalid = fixture.scheduler;
    invalid.threads[0].uid = invalid.threads[1].uid;
    assert(tas_sched_restore(&scheduler, &invalid, log_event) == TAS_SCHED_INVALID);
    invalid = fixture.scheduler;
    invalid.threads[0].state = TAS_THREAD_RUNNING;
    assert(tas_sched_restore(&scheduler, &invalid, log_event) == TAS_SCHED_INVALID);
    assert(!scheduler.nthreads);
}

static void save_nvn_allocations(void) {
    nvn_tas_enable();
    void *first = nvn_alloc(1, 16);
    void *second = nvn_alloc(1, 32);
    uint64_t *live = nvn_alloc(1, sizeof *live);
    *live = UINT64_C(0x800003a25719);
    ST64(SPARSE_DATA + 8, (uintptr_t)live);
    ST64(SPARSE_DATA + 16, (uintptr_t)first);
    NvnTexture *texture = nvn_alloc_typed(1, sizeof *texture, NVN_TEXTURE);
    texture->format = 0x25;
    texture->layout.fmt = nvn_format_info(texture->format);
    texture->backend = texture;
    ST64(SPARSE_DATA + 24, (uintptr_t)texture);
    NvnSamplerDesc *samplers = nvn_alloc_typed(2, sizeof *samplers, NVN_SAMPLER_ENTRIES);
    samplers[0].backend = samplers;
    samplers[1].backend = samplers;
    ST64(SPARSE_DATA + 32, (uintptr_t)samplers);
    NvnSync *sync = nvn_alloc_typed(1, sizeof *sync, NVN_SYNC);
    sync->signaled = 1;
    sync->seq = 10;
    ST64(SPARSE_DATA + 40, (uintptr_t)sync);
    nvn_state->copy_row_stride = 760;
    nvn_free(first);
    nvn_free(second);
    assert(nvn_tas_validate());
}

static void check_nvn_allocations(void) {
    assert(nvn_tas_validate());
    assert(nvn_state->copy_row_stride == 760);
    const uint64_t *live = (const uint64_t *)(uintptr_t)LD64(SPARSE_DATA + 8);
    assert(*live == UINT64_C(0x800003a25719));
    const NvnTexture *texture = (const NvnTexture *)(uintptr_t)LD64(SPARSE_DATA + 24);
    assert(nvn_allocation_is(texture, sizeof *texture, NVN_TEXTURE));
    assert(!texture->backend && texture->layout.fmt == nvn_format_info(texture->format));
    const NvnSamplerDesc *samplers = (const NvnSamplerDesc *)(uintptr_t)LD64(SPARSE_DATA + 32);
    assert(!samplers[0].backend && !samplers[1].backend);
    const NvnSync *sync = (const NvnSync *)(uintptr_t)LD64(SPARSE_DATA + 40);
    assert(sync->signaled && !sync->seq);
    uint8_t *reuse = nvn_alloc(1, 48);
    assert((uintptr_t)reuse == LD64(SPARSE_DATA + 16));
    for (unsigned i = 0; i < 48; i++) assert(!reuse[i]);
    nvn_free(reuse);
    assert(nvn_tas_validate());
}

int main(int argc, char **argv) {
    assert(argc >= 2 && argc <= 4);
    assert(plat_reserve_guest(GUEST_BASE, GUEST_SPACE));
    if (!strcmp(argv[1], "recapture-memory") || !strcmp(argv[1], "recapture-nvn")) {
        assert(argc == 4);
        FILE *file = fopen(argv[2], "rb");
        assert(file && tas_memory_restore(file) && fgetc(file) == EOF && fclose(file) == 0);
        if (!strcmp(argv[1], "recapture-nvn")) {
            assert(nvn_tas_attach());
            printf("Restored NVN state after %" PRIu64 " presents.\n", nvn_state->presents);
        }
        file = fopen(argv[3], "wbx");
        assert(file && tas_memory_capture(file) && fclose(file) == 0);
        return 0;
    }
    if (!strcmp(argv[1], "restore") || !strcmp(argv[1], "reject")) {
        assert(argc == 3);
        FILE *file = fopen(argv[2], "rb");
        assert(file && fread(&fixture, sizeof fixture, 1, file) == 1);
        bool restored = tas_memory_restore(file);
        if (!strcmp(argv[1], "reject")) {
            assert(!restored && fclose(file) == 0);
            return 0;
        }
        assert(restored && fgetc(file) == EOF && fclose(file) == 0);
        uint64_t range_end;
        assert(plat_committed(GUEST_BASE + ZERO_DATA, &range_end) && LD32(ZERO_DATA) == 0);
        assert(!plat_committed(GUEST_BASE + ZERO_DATA + 0x10000, &range_end));
        assert(LD32(SPARSE_DATA) == UINT32_C(0xfedcba98));
        assert(nvn_tas_attach());
        check_nvn_allocations();
        tas_cpu_restore(&guest_cpu, &fixture.cpu, &scheduler);
        reject_invalid_schedule();
        assert(tas_sched_restore(&scheduler, &fixture.scheduler, log_event) == TAS_SCHED_OK);
        assert(tas_sched_is_paused(&scheduler));
        assert(fixture.scheduler.nthreads == 2);
        reject_invalid_chain();
        finish_run(true, pthread_self());
        return 0;
    }

    pthread_t thread = park_worker();
    if (!strcmp(argv[1], "save")) {
        assert(argc == 3);
        plat_commit(GUEST_BASE + ZERO_DATA, MEMORY_SIZE);
        ST32(SPARSE_DATA, UINT32_C(0xfedcba98));
        save_nvn_allocations();
        scheduler.observer = log_event;
        assert(tas_sched_capture(&scheduler, &fixture.scheduler) == TAS_SCHED_OK);
        tas_cpu_capture(&guest_cpu, &fixture.cpu);
        FILE *file = fopen(argv[2], "wbx");
        assert(file && fwrite(&fixture, sizeof fixture, 1, file) == 1 && tas_memory_capture(file) && fclose(file) == 0);
        assert(pthread_mutex_lock(&lock) == 0);
        stopping = true;
        assert(pthread_cond_signal(&changed) == 0);
        assert(pthread_mutex_unlock(&lock) == 0);
        assert(pthread_join(thread, NULL) == 0);
    } else {
        assert(!strcmp(argv[1], "reference"));
        finish_run(false, thread);
    }
    return 0;
}
