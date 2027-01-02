# TB375FC Stage 0 双系统开机菜单离线状态机与单测套件

本目录提供一套**纯 C99、零动态内存分配、裸机（`-ffreestanding -fno-builtin`）与 Linux 主机双兼容**的 Stage 0 双系统开机菜单状态机与无堆图形 RLE 解码原语及其离线单元测试套件，用于在不上真机的情况下回归验证 TB375FC Stage 0 菜单核心决策、按键去抖/防连发、热重启触控重初始化与回退、触控防误触（粘滞屏蔽 + 按下抬起确认）、无堆 RLE 瓦片安全解码、TOPRGU 看门狗喂狗与故障安全回退逻辑。

详见设计拆解文档：[docs/stage0-picker-deepdive.md](../../docs/stage0-picker-deepdive.md)。

## 目录结构

- `stage0_picker.h`：核心状态机数据结构、事件/动作定义、热重启触控重初始化状态、回调接口、只读视图模型契约及 `STAGE0_RLE_V1` 零堆瓦片解码原语。
- `stage0_picker.c`：核心状态机与 RLE 解码实现（仅依赖 `<stdint.h>`、`<stdbool.h>`、`<stddef.h>`，无任何 libc 动态分配或宿主 I/O）。
- `test_stage0_picker.c`：主机侧单元测试套件（覆盖 **27 个**核心与边界场景）。
- `Makefile`：使用 `-Wall -Wextra -Werror -std=c99 -pedantic` 构建测试，同时执行 `-ffreestanding -fno-builtin` 裸机编译检查。

## 编译与运行

```sh
cd /home/ep/code/unixnu-tb375fc/scripts/stage0-sim
make CC=gcc test
make CC=clang test
```

清理构建产物：

```sh
make clean
```

## 后续合入 `stage0/` 裸机代码的接口契约

`stage0_picker.{h,c}` 与硬件寄存器完全解耦，裸机 `stage0/stage0_main.c` 只需实现薄适配层即可直接复用：

1. **配置装配**：
   - 调用 `stage0_picker_default_config(&cfg)`，按 `STAGE0-META-V1` 元数据覆盖 `timeout_ms`（如默认 `5000` 或 `timeout15s` 的 `15000`）、`watchdog_interval_ms`（推荐 `1000`，确保远小于 TOPRGU ~30s 超时）、`debounce_ms`（如 `50`，配合 25ms 轮询即连续两次一致）。
   - 若启用触控且需兼容热重启后 I2C 慢就绪，设置 `cfg.touch.available = true`、`cfg.touch.require_reinit = true`（默认 `reinit_max_retries = 4`、`reinit_interval_ms = 150`、`reinit_timeout_ms = 1000`）与 `cfg.touch.ignore_initial_held_touch = true`。重试或超时耗尽后会自动降级为 `STAGE0_TOUCH_INIT_FALLBACK_KEYS` 并无缝退回实体按键。
   - 若 `stage0_picker_init()` 返回 `false`（配置非法/损坏），状态机已自动进入 `STAGE0_ACTION_BOOT_ANDROID` 且不触发菜单重绘，裸机侧应直接链回原厂 Android。

2. **回调绑定（`stage0_picker_callbacks_t`）**：
   - `pet_watchdog(user_ctx, now_ms)`：映射至 `stage0_plat.c` 的 TOPRGU 喂狗（只写 `0x1C00A008 = 0x1971`，**绝不写 MODE**）。
   - `redraw(user_ctx, view)`：映射至 `stage0_fb.c`，仅在初始化、选项变化、倒计时整秒跳变、触控就绪/降级或进入故障回退提示时触发，按 `stage0_view_model_t` 渲染当前条目、剩余秒数或错误码。
   - `probe_touch(user_ctx, attempt_index)`：可选单次非阻塞触控 IC 探测回调（仅在 `require_reinit = true` 时按固定间隔调用）。

3. **主循环事件喂入**：
   - 轮询 PMIF SWINF2（VolUp / Power）与 KPD（VolDown），转换为 active-high 逻辑位掩码（`STAGE0_KEY_VOL_UP` / `STAGE0_KEY_VOL_DOWN` / `STAGE0_KEY_POWER`），调用 `stage0_picker_set_key_state()`。
   - 若触控已就绪，按轮询帧喂入 `stage0_picker_set_touch_state(picker, pressed, raw_x, raw_y)`，由状态机统一执行开机粘滞屏蔽、原点偏移、越界裁剪与按下-抬起完整点击确认（亦可直接调用 `stage0_picker_touch_tap()`）。
   - 通过 `CNTPCT_EL0` 计算经过的毫秒数 `delta_ms`，调用 `stage0_picker_tick(picker, delta_ms)`。

4. **无堆图形渲染（`stage0_rle_decode_tile` / `stage0_rle_blit_tile`）**：
   - `stage0_fb.c` 可将编译期内嵌的 `STAGE0_RLE_V1` 调色板索引图标/确认对勾直接通过 `stage0_rle_blit_tile(..., fb_width, fb_height, fb_stride_pixels, dst_x, dst_y, transparent_index0 = true)` 流式绘制到线性帧缓冲（支持独立行步长 `fb_stride_pixels >= fb_width`），零 `malloc`、零整图中间缓冲，并通过零内存预扫描确保任何截断、溢出、越界或非法调色板流都不会污染目标帧缓冲。

5. **动作分发与失败回退**：
   - 当返回非 `STAGE0_ACTION_NONE` 时退出等待循环并分发：
     - `STAGE0_ACTION_BOOT_ANDROID`：拷贝内嵌原厂 Image 回 `0x40000000` + 清尾 + 刷 cache + 恢复 LK 现场并跳转。
     - `STAGE0_ACTION_BOOT_MACOS`：设置 `x1 = FD_BASE + 0x150` 并跳转 `FD_BASE + 0x40`（BootShim `_Start`）。若加载校验失败返回，调用 `stage0_picker_report_load_failure(picker, err)` 重新进入主循环，状态机会在喂狗保护下展示回退倒计时并自动返回 `STAGE0_ACTION_BOOT_ANDROID`。
     - `STAGE0_ACTION_BOOT_BOOTLOADER` / `STAGE0_ACTION_BOOT_RECOVERY`：写 TOPRGU `reboot-mode`（`3` / `2`）+ PSCI `SYSTEM_RESET`，若返回失败同样走 `stage0_picker_report_load_failure()` 安全回退 Android。
