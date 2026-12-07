// IPC message parsing / serialization and session management.
#include <stdlib.h>
#include <string.h>

#include "hle.h"
#include "ipc.h"

#if defined(__linux__)
extern const ServiceDef __start_services[], __stop_services[];
#elif defined(__APPLE__)
extern const ServiceDef __start_services[] __asm("section$start$__DATA$services");
extern const ServiceDef __stop_services[] __asm("section$end$__DATA$services");
#else
// PE/COFF: .svc$a < .svc$m (entries, ipc.h) < .svc$z (the linker sorts by the text after '$')
__attribute__((section(".svc$a"), used)) static const ServiceDef __start_services[1];
__attribute__((section(".svc$z"), used)) static const ServiceDef __stop_services[1];
#endif

static void stub_handler(Service *s, IpcReq *req, IpcResp *resp) {
    LOG("[ipc] STUB %s cmd %u (in %u bytes, x%d a%d b%d c%d) -> ok\n", s->name, req->cmd, req->data_size, req->nx,
        req->na, req->nb, req->nc);
    resp->result = 0;
    resp_size(resp, 0x40);  // zeroed outputs
}

Service *service_new(const char *name, ServiceHandler h, void *state) {
    Service *s = calloc(1, sizeof *s);
    s->name = strdup(name);
    s->handler = h;
    s->state = state;
    return s;
}

static ServiceHandler lookup_handler(const char *name, bool named_port) {
    const ServiceDef *start = __start_services, *stop = __stop_services;
    __asm__("" : "+r"(start), "+r"(stop));
    for (const ServiceDef *d = start; d < stop; d++)
        if ((!named_port || d->named_port) && d->name && !strcmp(d->name, name)) return d->handler;
    return NULL;
}

Service *service_lookup(const char *name) {
    ServiceHandler handler = lookup_handler(name, true);
    if (handler) return service_new(name, handler, NULL);
    LOG("[ipc] no HLE implementation for service '%s', using logging stub\n", name);
    return service_new(name, stub_handler, NULL);
}

bool ipc_capture_stateless(const Service *service, TasIpcServiceState *out) {
    if (!service || service->state || service->on_close || strlen(service->name) >= sizeof out->name)
        return false;
    bool stub = service->handler == stub_handler;
    if (!stub && (!service->handler || lookup_handler(service->name, false) != service->handler)) return false;
    memset(out, 0, sizeof *out);
    memcpy(out->name, service->name, strlen(service->name));
    out->refs = service->refs;
    out->stub = stub;
    return true;
}

Service *ipc_restore_stateless(const TasIpcServiceState *state) {
    if (!memchr(state->name, '\0', sizeof state->name) || state->stub > 1) return NULL;
    ServiceHandler handler = state->stub ? stub_handler : lookup_handler(state->name, false);
    if (!handler) return NULL;
    Service *service = service_new(state->name, handler, NULL);
    service->refs = state->refs;
    return service;
}

typedef struct { Service *old, *restored; } RebuiltService;

static void rebuild_service(Service **link, RebuiltService *rebuilt, size_t *count) {
    Service *service = *link;
    if (!service || service->state || service->on_close) return;
    for (size_t i = 0; i < *count; i++) {
        if (service == rebuilt[i].restored) return;
        if (service == rebuilt[i].old) { *link = rebuilt[i].restored; return; }
    }
    TasIpcServiceState state;
    if (!ipc_capture_stateless(service, &state)) FATAL("TAS IPC: no handler registered for %s\n", service->name);
    Service *restored = ipc_restore_stateless(&state);
    if (!restored) FATAL("TAS IPC: could not rebuild %s\n", service->name);
    rebuilt[(*count)++] = (RebuiltService){service, restored};
    *link = restored;
}

size_t ipc_test_rebuild_stateless(KSession *const *sessions, size_t count) {
    if (!count) return 0;
    RebuiltService *rebuilt = calloc(count * (1 + sizeof(((Domain *)0)->objs) / sizeof(Service *)), sizeof *rebuilt);
    if (!rebuilt) FATAL("TAS IPC: could not allocate service table\n");
    size_t used = 0;
    for (size_t i = 0; i < count; i++) {
        KSession *session = sessions[i];
        rebuild_service(&session->svc, rebuilt, &used);
        if (!session->domain) continue;
        for (size_t j = 0; j < sizeof session->domain->objs / sizeof *session->domain->objs; j++)
            rebuild_service(&session->domain->objs[j], rebuilt, &used);
    }
    for (size_t i = 0; i < used; i++) {
        free((void *)rebuilt[i].old->name);
        free(rebuilt[i].old);
    }
    free(rebuilt);
    return used;
}

enum { DOMAIN_SLOTS = sizeof(((Domain *)0)->objs) / sizeof(Service *) };
typedef struct { uint32_t service, domain; } SessionRef;
typedef struct { TasIpcServiceState descriptor; uint32_t audio_address; } ServiceRecord;
typedef struct { uint32_t sessions, domains, services; } IpcCounts;

static uint32_t session_count(KObject *const objects[KERNEL_HANDLE_SLOTS]) {
    uint32_t count = 0;
    for (unsigned i = 1; i < KERNEL_HANDLE_SLOTS; i++)
        if (objects[i] && objects[i]->type == KOBJ_SESSION) count++;
    return count;
}

static uint32_t object_id(const void *object, const void **table, uint32_t *count) {
    if (!object) return 0;
    for (uint32_t i = 1; i <= *count; i++) if (table[i] == object) return i;
    table[++*count] = object;
    return *count;
}

static bool write_ipc_service(FILE *file, const Service *service) {
    ServiceRecord record = {0};
    if (!ipc_capture_stateless(service, &record.descriptor)) {
        if (strlen(service->name) >= sizeof record.descriptor.name ||
            !audio_checkpoint_service(service, &record.audio_address)) {
            LOG("[tas] service cannot be saved at this checkpoint: %s\n", service->name);
            return false;
        }
        memcpy(record.descriptor.name, service->name, strlen(service->name));
        record.descriptor.refs = service->refs;
    }
    return fwrite(&record, sizeof record, 1, file) == 1;
}

bool ipc_write_checkpoint(FILE *file, KObject *const objects[KERNEL_HANDLE_SLOTS]) {
    IpcCounts count = {.sessions = session_count(objects)};
    if (!count.sessions) return fwrite(&count, sizeof count, 1, file) == 1;
    SessionRef *refs = calloc(count.sessions, sizeof *refs);
    const void **domains = calloc(count.sessions + 1, sizeof *domains);
    const void **services = calloc((size_t)count.sessions * (1 + DOMAIN_SLOTS) + 1, sizeof *services);
    uint32_t (*domain_slots)[DOMAIN_SLOTS] = calloc(count.sessions, sizeof *domain_slots);
    bool ok = refs && domains && services && domain_slots;
    if (!ok) goto done;
    unsigned index = 0;
    for (unsigned i = 1; i < KERNEL_HANDLE_SLOTS; i++) {
        if (!objects[i] || objects[i]->type != KOBJ_SESSION) continue;
        const KSession *session = (const KSession *)objects[i];
        refs[index++] = (SessionRef){object_id(session->svc, services, &count.services),
                                     object_id(session->domain, domains, &count.domains)};
    }
    for (uint32_t i = 0; i < count.domains; i++) {
        const Domain *domain = domains[i + 1];
        for (unsigned j = 0; j < DOMAIN_SLOTS; j++)
            domain_slots[i][j] = object_id(domain->objs[j], services, &count.services);
    }
    ok = fwrite(&count, sizeof count, 1, file) == 1;
    for (uint32_t i = 1; ok && i <= count.services; i++) ok = write_ipc_service(file, services[i]);
    ok = ok && fwrite(domain_slots, sizeof *domain_slots, count.domains, file) == count.domains &&
         fwrite(refs, sizeof *refs, count.sessions, file) == count.sessions;
done:
    free(domain_slots);
    free(services);
    free(domains);
    free(refs);
    return ok;
}

bool ipc_read_checkpoint(FILE *file, KObject *const objects[KERNEL_HANDLE_SLOTS]) {
    IpcCounts count;
    if (fread(&count, sizeof count, 1, file) != 1 || count.sessions != session_count(objects) ||
        count.domains > count.sessions || count.services > count.sessions + count.domains * DOMAIN_SLOTS) return false;
    if (!count.sessions) return true;
    Service **services = calloc(count.services + 1, sizeof *services);
    Domain **domains = calloc(count.domains + 1, sizeof *domains);
    bool ok = services && domains;
    for (uint32_t i = 1; ok && i <= count.services; i++) {
        ServiceRecord record;
        ok = fread(&record, sizeof record, 1, file) == 1;
        if (ok) services[i] = record.audio_address ? audio_restore_service(&record.descriptor, record.audio_address) :
                                                    ipc_restore_stateless(&record.descriptor);
        if (ok && !services[i]) LOG("[tas] could not restore IPC service %.64s\n", record.descriptor.name);
        ok = ok && services[i];
    }
    for (uint32_t i = 1; ok && i <= count.domains; i++) {
        uint32_t slots[DOMAIN_SLOTS];
        Domain *domain = calloc(1, sizeof *domain);
        domains[i] = domain;
        ok = domain && fread(slots, sizeof slots, 1, file) == 1;
        for (unsigned j = 0; ok && j < DOMAIN_SLOTS; j++) {
            ok = slots[j] <= count.services;
            if (ok) domain->objs[j] = services[slots[j]];
        }
    }
    for (unsigned i = 1; ok && i < KERNEL_HANDLE_SLOTS; i++) {
        if (!objects[i] || objects[i]->type != KOBJ_SESSION) continue;
        SessionRef ref;
        ok = fread(&ref, sizeof ref, 1, file) == 1 && ref.service && ref.service <= count.services && ref.domain <= count.domains;
        if (ok) {
            KSession *session = (KSession *)objects[i];
            session->svc = services[ref.service];
            session->domain = domains[ref.domain];
        }
    }
    free(domains);
    free(services);
    return ok;
}

void ipc_return_object(IpcResp *resp, Service *s) { resp->objects[resp->nobjects++] = s; }

static uint32_t session_new(Service *s) {
    KSession *k = calloc(1, sizeof *k);
    k->obj.type = KOBJ_SESSION;
    k->svc = s;
    s->refs++;
    return kernel_new_handle(&k->obj);
}

static void service_release(Service *s) {
    if (s && --s->refs == 0 && s->on_close) s->on_close(s);
}

uint32_t ipc_connect_named_port(const char *name) {
    if (!strcmp(name, "sm:")) return session_new(service_lookup("sm:"));
    LOG("[ipc] ConnectToNamedPort('%s') unsupported\n", name);
    return 0;
}

// ------------------------------------------------------------------ sm:
SERVICE("sm:", sm_handler) {
    (void)s;
    switch (req->cmd) {
    case 0: break;  // RegisterClient
    case 1: {  // GetServiceHandle(name)
        char name[9] = {0};
        memcpy(name, req->data, 8);
        LOG("[sm] GetService %s\n", name);
        ipc_return_object(resp, service_lookup(name));
        break;
    }
    default:
        LOG("[sm] unknown cmd %u\n", req->cmd);
    }
}

// ------------------------------------------------------------------ message codec
static uint64_t buf_addr(const uint32_t *w) {
    return w[1] | ((uint64_t)(w[2] >> 28) << 32) | ((uint64_t)((w[2] >> 2) & 7) << 36);
}

int ipc_handle_request(Cpu *c, uint32_t handle) {
    KObject *o = handle_get(handle);
    if (!o || o->type != KOBJ_SESSION) {
        LOG("[ipc] SendSyncRequest on bad handle %x\n", handle);
        return 0xE401;
    }
    KSession *sess = (KSession *)o;
    uint32_t *msg = (uint32_t *)G2H(c->tpidruro);
    IpcReq req = {0};
    IpcResp resp = {0};
    req.type = msg[0] & 0xFFFF;
    int nx = (msg[0] >> 16) & 0xF, na = (msg[0] >> 20) & 0xF, nb = (msg[0] >> 24) & 0xF;
    uint32_t raw_words = msg[1] & 0x3FF;
    uint32_t cflags = (msg[1] >> 10) & 0xF;
    uint32_t *p = msg + 2;
    if (msg[1] & 0x80000000u) {
        uint32_t hd = *p++;
        if (hd & 1) { req.pid = p[0] | ((uint64_t)p[1] << 32); p += 2; }
        req.ncopy = (hd >> 1) & 0xF;
        req.nmove = (hd >> 5) & 0xF;
        for (int i = 0; i < req.ncopy; i++) req.copy_handles[i] = *p++;
        for (int i = 0; i < req.nmove; i++) req.move_handles[i] = *p++;
    }
    for (int i = 0; i < nx; i++, p += 2) {
        req.x[i].addr = p[1] | ((uint64_t)((p[0] >> 12) & 0xF) << 32) | ((uint64_t)((p[0] >> 6) & 0x7) << 36);
        req.x[i].size = p[0] >> 16;
    }
    req.nx = nx;
    for (int i = 0; i < na; i++, p += 3) {
        req.a[i].size = p[0] | ((uint64_t)((p[2] >> 24) & 0xF) << 32);
        req.a[i].addr = buf_addr(p);
    }
    req.na = na;
    for (int i = 0; i < nb; i++, p += 3) {
        req.b[i].size = p[0] | ((uint64_t)((p[2] >> 24) & 0xF) << 32);
        req.b[i].addr = buf_addr(p);
    }
    req.nb = nb;
    uint32_t *raw = p;
    // raw data is aligned to 16 bytes relative to the message start
    uint32_t *aligned = (uint32_t *)(((uintptr_t)raw + 15) & ~(uintptr_t)15);
    if (cflags >= 2) {
        uint32_t *cdesc = raw + raw_words;
        int ncd = cflags == 2 ? 1 : (int)cflags - 2;
        for (int i = 0; i < ncd; i++) {
            req.c[i].addr = cdesc[2 * i] | ((uint64_t)(cdesc[2 * i + 1] & 0xFFFF) << 32);
            req.c[i].size = cdesc[2 * i + 1] >> 16;
        }
        req.nc = ncd;
    }
    // (buffers the guest hands us are written by host code: make sure they are backed)
    for (int i = 0; i < req.nb; i++) if (req.b[i].size) plat_commit(GUEST_BASE + req.b[i].addr, req.b[i].size);
    for (int i = 0; i < req.nc; i++) if (req.c[i].size) plat_commit(GUEST_BASE + req.c[i].addr, req.c[i].size);

    if (req.type == 2) {  // close
        LOG("[ipc] close session %s (handle %x)\n", sess->svc->name, handle);
        if (!sess->domain) service_release(sess->svc);
        return 0;
    }
    uint8_t *payload = (uint8_t *)aligned;
    bool dom = false;
    if (req.type == 4 || req.type == 6) {
        if (sess->domain) {
            dom = true;
            uint8_t dcmd = payload[0];
            uint8_t nin = payload[1];
            uint16_t dsize = *(uint16_t *)(payload + 2);
            req.domain_obj = *(uint32_t *)(payload + 4);
            if (dcmd == 2) {  // close object
                if (req.domain_obj < 256) {
                    Service *so = sess->domain->objs[req.domain_obj];
                    sess->domain->objs[req.domain_obj] = NULL;
                    service_release(so);
                }
                goto write_response;
            }
            req.ndomain_in = nin;
            for (int i = 0; i < nin; i++) req.domain_in_objs[i] = *(uint32_t *)(payload + 16 + dsize + 4 * i);
            payload += 16;
        }
        if (memcmp(payload, "SFCI", 4)) {
            LOG("[ipc] bad SFCI magic on %s (domain=%d):", sess->svc->name, sess->domain != NULL);
            for (int i = 0; i < 24; i++) LOG(" %08x", msg[i]);
            LOG("\n");
        }
        req.cmd = *(uint32_t *)(payload + 8);
        req.data = payload + 16;
        req.data_size = raw_words * 4 > 32 ? raw_words * 4 - 32 : 0;
        Service *target = sess->svc;
        if (sess->domain) {
            target = req.domain_obj < 256 ? sess->domain->objs[req.domain_obj] : NULL;
            if (!target) { LOG("[ipc] domain object %u missing\n", req.domain_obj); return 0xE401; }
        }
        if (ENV("MHGU_TRACE_IPC")) LOG("[ipc] %s cmd %u\n", target->name, req.cmd);
        target->handler(target, &req, &resp);
    } else if (req.type == 5 || req.type == 7) {  // control
        req.cmd = *(uint32_t *)(payload + 8);
        switch (req.cmd) {
        case 0:  // ConvertCurrentObjectToDomain
            sess->domain = calloc(1, sizeof(Domain));
            sess->domain->objs[1] = sess->svc;
            resp_size(&resp, 4);
            *(uint32_t *)resp.data = 1;
            break;
        case 2: case 4: {  // CloneCurrentObject(Ex)
            uint32_t h = session_new(sess->svc);
            ((KSession *)handle_get(h))->domain = sess->domain;
            resp.move_handles[resp.nmove++] = h;
            break;
        }
        case 3:  // QueryPointerBufferSize
            *(uint16_t *)resp.data = 0x8000;
            resp_size(&resp, 4);
            break;
        default:
            LOG("[ipc] control cmd %u\n", req.cmd);
        }
    } else {
        LOG("[ipc] message type %u\n", req.type);
    }

write_response:;
    if (ENV("MHGU_TRACE_IPC"))
        for (int i = 0; i < resp.ncopy; i++) LOG("[ipc]   %s cmd %u -> copy handle %x\n", sess->svc->name, req.cmd, resp.copy_handles[i]);
    uint32_t domain_out[8];
    int ndomain_out = 0;
    for (int i = 0; i < resp.nobjects; i++) {
        if (dom) {
            int id = 1;
            while (id < 256 && sess->domain->objs[id]) id++;
            sess->domain->objs[id] = resp.objects[i];
            resp.objects[i]->refs++;
            domain_out[ndomain_out++] = id;
        } else {
            resp.move_handles[resp.nmove++] = session_new(resp.objects[i]);
        }
    }
    memset(msg, 0, 0x100);
    uint32_t *w = msg;
    int has_handles = resp.ncopy || resp.nmove;
    uint32_t payload_words = 4 + (resp.data_size + 3) / 4;
    if (dom) payload_words += 4 + ndomain_out;
    uint32_t raw_size = payload_words + 4;
    w[0] = 0;
    w[1] = raw_size | (has_handles ? 0x80000000u : 0);
    uint32_t *q = w + 2;
    if (has_handles) {
        *q++ = (resp.ncopy << 1) | (resp.nmove << 5);
        for (int i = 0; i < resp.ncopy; i++) *q++ = resp.copy_handles[i];
        for (int i = 0; i < resp.nmove; i++) *q++ = resp.move_handles[i];
    }
    uint32_t *out = (uint32_t *)(((uintptr_t)q + 15) & ~(uintptr_t)15);
    if (dom) {
        out[0] = ndomain_out;
        out += 4;
    }
    memcpy(out, "SFCO", 4);
    out[1] = 0;
    out[2] = resp.result;
    out[3] = 0;
    memcpy(out + 4, resp.data, resp.data_size);
    if (dom)
        for (int i = 0; i < ndomain_out; i++) out[4 + (resp.data_size + 3) / 4 + i] = domain_out[i];
    return 0;
}
