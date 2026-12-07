// Null renderer: accepts NVN work and draws nothing (MHGU_NULL_GPU=1, and the build without the Vulkan backend).
// Fences are satisfied at once; presents only count frames.
#include "nvn.h"
#include "state.h"

#ifdef MHGU_NULL_BACKEND
void backend_init(void) { LOG("[nvn] null renderer\n"); }
void backend_quit(void) {}
void backend_execute(uint64_t handle) { (void)handle; }
void backend_present(NvnTexture *tex) {
    (void)tex;
    uint64_t frames = ++nvn_state->presents;
    g_present_count = frames;
    if ((frames & 63) == 0) LOG("[nvn] %llu frames presented\n", (unsigned long long)frames);
    plat_sleep_until_ns(plat_now_ns() + 16666667);
}
void backend_texture_destroyed(NvnTexture *tex) { (void)tex; }
void backend_pool_written(uint64_t addr, uint64_t size) { (void)addr; (void)size; }
bool renderer_sync(void) { return true; }
uint64_t renderer_fence_seq(void) { return 0; }
void renderer_wait_seq(uint64_t seq) { (void)seq; }
void renderer_flush(void) {}
bool renderer_prepare_checkpoint(void) { return true; }
bool renderer_checkpoint(FILE *file, bool restore) { (void)file; (void)restore; return true; }
void renderer_audit_configure(const char *checkpoints) {
    if (checkpoints && *checkpoints) FATAL("MHGU_TAS_GPU_AUDIT requires the Vulkan renderer\n");
}
void renderer_audit_checkpoint(uint64_t checkpoint) { (void)checkpoint; }
// Vulkan backend debug hooks that host_input.c reaches (keys, MHGU_CONTROL): nothing to do without it.
volatile int g_gpuprof_request, g_shadow_scissor_mode, g_clear_draw = -1;
#endif
