/*
 * TB375FC: definitions for the weak hooks the sheng iPadOS 27 bring-up patches reference
 * (zzzz-sheng-ipados27-bringup.patch, source-storage-runtime.patch). Sheng links its own BootLog
 * archive. TB375FC uses its own recorder and read-only source storage adapter.
 *   boot_log_rounds: only polled with boot-arg sheng-log=1, which this board never sets.
 */
#include <stdint.h>

volatile uint32_t boot_log_rounds;

/*
 * Data RAM disk (framework drivers/RamBlock/NativeRamBlock.cpp, XNU_OWNER_DATA_MOUNT):
 *   native_ufs_store_*: implemented by package/Tb375fcPersistStore.cpp (8+256 LBA layout);
 *     data-persist=0 (default) keeps the overlay off. Not stubbed here (would duplicate symbols).
 *   sheng_boot_watchdog_policy: UniXNU-sheng's launchd job policy after the Data mount; 0 = no policy.
 */
int sheng_boot_watchdog_policy(void *process, uint64_t scratch);

int sheng_boot_watchdog_policy(void *process, uint64_t scratch)
{
    (void)process; (void)scratch;
    return 0;
}

/*
 * Weak-import hooks of UniXNU main's ArmCpu / GopFramebuffer / RamBlock / macOS patches.
 * Apple ld allows an unresolved weak_import; cctools ld64-port on Linux rejects it, so
 * provide zero defaults (strong definitions, so ld64 emits no chained-fixup imports) (the components that would call them are not linked yet).
 * Values are the "provider absent" defaults: panel on, not sleeping, no store, no trace.
 */
typedef unsigned int tb_bool_t;
void (*arm64_platform_sleep_hook)(tb_bool_t);
tb_bool_t (*arm64_platform_idle_enter_hook)(const void *, tb_bool_t,
    tb_bool_t (*)(void));
void (*arm64_platform_idle_resume_hook)(const void *);
__attribute__((weak, visibility("hidden"))) volatile uint32_t native_legacy_panel_off;
volatile uint32_t native_external_display_active;
volatile uint32_t sheng_system_sleeping;
int sheng_sched_has_active_gpu_render(void) { return 0; }
void native_exit_trace(int pid, const char *name, int status)
{
    (void)pid; (void)name; (void)status;
}

/*
 * Optional desktop driver hooks (from sdljwk/tb375fc-unixnu-ci macos27 c5512c0
 * package/Tb375fcStubs.c). Hidden weak so the real provider in the macos-gop /
 * macos-services / touch-m4 / mali-m5 / aks-m2 archives wins. On a Linux local
 * build with cctools ld64-port + XnuPrelink, weak definitions can surface as
 * chained-fixup imports; the macOS CI (Apple ld) build is the supported path.
 */
#include <stdbool.h>
#define HIDDEN_WEAK __attribute__((weak, visibility("hidden")))
HIDDEN_WEAK volatile uint32_t native_ufs_dpu_state = 0;
HIDDEN_WEAK bool native_adreno_fences(uint32_t *s, uint32_t *r) { (void)s; (void)r; return false; }
HIDDEN_WEAK bool native_adreno_fences_detail(uint32_t *a, uint32_t *b, uint32_t *c) { (void)a; (void)b; (void)c; return false; }
HIDDEN_WEAK int native_gpu_trace_enabled(void) { return 0; }
HIDDEN_WEAK void native_gpu_trace_record(uint32_t e, uint32_t pid, const uint64_t *v, uint32_t n) { (void)e; (void)pid; (void)v; (void)n; }
HIDDEN_WEAK uint32_t native_ufs_dpu_map(unsigned slot, const uint64_t *pages, unsigned count) { (void)slot; (void)pages; (void)count; return 0; }
HIDDEN_WEAK void tb375fc_display_kick_vsync(void) {}
HIDDEN_WEAK void tb375fc_mali_note_ui_activity(void) {}
HIDDEN_WEAK void tb375fc_mali_note_display_power(bool on) { (void)on; }
HIDDEN_WEAK uint64_t tb375fc_mali_ws_submitted_seq(void) { return 0; }
HIDDEN_WEAK uint32_t tb375fc_mali_wait_ws_seq(uint64_t want, uint32_t us) { (void)want; (void)us; return 0; }
HIDDEN_WEAK uint32_t tb375fc_mali_wait_ws_idle(uint32_t us) { (void)us; return 0; }
HIDDEN_WEAK void native_legacy_display_late_probe(void) {}
HIDDEN_WEAK void tb375fc_aks_probe(void) {}
HIDDEN_WEAK uint32_t tb375fc_get_orient_state(void) { return 0u; }
HIDDEN_WEAK void sheng_gpu_note_display_wait(void) {}
HIDDEN_WEAK int sheng_dpu_vblank_register(void (*cb)(void *), void *ctx) { (void)cb; (void)ctx; return -1; }
HIDDEN_WEAK void sheng_dpu_vblank_arm(bool enable) { (void)enable; }
HIDDEN_WEAK uint64_t sheng_dpu_vblank_last_abs(void) { return 0; }
HIDDEN_WEAK bool native_adreno_both_rings_fences(uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d) { (void)a; (void)b; (void)c; (void)d; return false; }
HIDDEN_WEAK bool native_adreno_ring_done_lockfree(uint32_t rd[2], uint32_t *e) { (void)rd; (void)e; return false; }
HIDDEN_WEAK bool native_dpu_ubwc_ready(void) { return false; }
HIDDEN_WEAK void native_dpu_set_scanout_slot(unsigned slot, uint64_t pa) { (void)slot; (void)pa; }
HIDDEN_WEAK bool native_dpu_retain_ubwc_companion(uint64_t anchor, void **out, uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d) { (void)anchor; (void)out; (void)a; (void)b; (void)c; (void)d; return false; }
HIDDEN_WEAK bool native_dpu_ubwc_companion_matches(uint64_t anchor, const void *desc, bool cur) { (void)anchor; (void)desc; (void)cur; return false; }
HIDDEN_WEAK void sheng_display_standby_notify(bool off) { (void)off; }
HIDDEN_WEAK void sheng_display_standby_wait_awake(void) {}
HIDDEN_WEAK void native_adreno_scanout_released(void) {}
HIDDEN_WEAK volatile int gTb375fcDisplayOff = 0;
HIDDEN_WEAK volatile uint64_t native_legacy_pipe_stats[8] = {0};
HIDDEN_WEAK int tb375fc_stylus_dispatch_gesture(uint32_t kind) { (void)kind; return 0; }
HIDDEN_WEAK void *tb375fc_stylus_mgmt_hid_allocate(void) { return 0; }
HIDDEN_WEAK void tb375fc_backlight_probe(void) {}
HIDDEN_WEAK void tb375fc_buttons_probe(void) {}
HIDDEN_WEAK void tb375fc_mali_probe(void) {}
HIDDEN_WEAK void tb375fc_touch_probe(void) {}
