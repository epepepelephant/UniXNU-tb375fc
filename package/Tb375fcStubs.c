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
 *   native_ufs_store_*: the optional persistent overlay (RamBlock PersistOverlay.h). mode 0 keeps it off, so
 *     Data stays in RAM and the others are never called. A tb_ipados store window can implement them later.
 *     The kernel link cannot leave the weak imports undefined.
 *   sheng_boot_watchdog_policy: UniXNU-sheng's launchd job policy after the Data mount; 0 = no policy.
 */
unsigned native_ufs_store_mode(void);
int native_ufs_store_open(uint64_t blocks, uint64_t *first, const char **why);
unsigned native_ufs_store_gpt_check(void);
int native_ufs_store_read(uint64_t block, uint32_t count, void *data);
int native_ufs_store_write(uint64_t block, uint32_t count, const void *data);
int native_ufs_store_sync(void);
int sheng_boot_watchdog_policy(void *process, uint64_t scratch);

int native_ufs_store_read(uint64_t block, uint32_t count, void *data)
{
    (void)block; (void)count; (void)data;
    return 0;
}

int native_ufs_store_write(uint64_t block, uint32_t count, const void *data)
{
    (void)block; (void)count; (void)data;
    return 0;
}

int native_ufs_store_sync(void)
{
    return 0;
}

int sheng_boot_watchdog_policy(void *process, uint64_t scratch)
{
    (void)process; (void)scratch;
    return 0;
}

unsigned native_ufs_store_mode(void)
{
    return 0;
}

int native_ufs_store_open(uint64_t blocks, uint64_t *first, const char **why)
{
    (void)blocks; (void)first;
    if (why) *why = "TB375FC: no persistent Data store yet";
    return 0;
}

unsigned native_ufs_store_gpt_check(void)
{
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
volatile uint32_t native_legacy_panel_off;
volatile uint32_t native_external_display_active;
volatile uint32_t sheng_system_sleeping;
int sheng_sched_has_active_gpu_render(void) { return 0; }
void native_exit_trace(int pid, const char *name, int status)
{
    (void)pid; (void)name; (void)status;
}
int native_ufs_store_readv(const void *runs, uint32_t count)
{
    (void)runs; (void)count;
    return 0;
}
int native_ufs_store_write_cached(uint64_t block, uint32_t count, const void *data)
{
    (void)block; (void)count; (void)data;
    return 0;
}
