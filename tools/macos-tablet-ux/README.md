# TB375FC macOS 27.3 平板日常体验轻量工具包

面向联想小新 Pad Pro 12.7 2025（TB375FC，12.7 寸 2944×1840 120Hz，8GB RAM）运行 macOS 27.3 的用户态辅助脚本骨架，依据 `docs/desktop-tablet-ux.md` 独立编写。

> **安全原则**：所有工具均仅在用户目录运行与记录状态（默认 `~/Library/Application Support/TB375FC-Desktop`），**绝不修改 `/System`、`boot_a` 或 UEFI 引导**。

---

## 工具清单

| 文件 | 用途 | 关键护栏 |
| --- | --- | --- |
| `tb375fc-scale.sh` | 内屏 HiDPI 缩放安全切换器（`2x` / `2.25x` / `2.5x` / `restore` / `status`） | 切换前保存原模式；切换后 **15 秒确认倒计时**（`--timeout N`），超时/取消/中断信号自动回退 |
| `tb375fc-firstboot-check.sh` | 首次进桌面 6 步防锁死验收向导 | 锁屏触控解锁未确认通过前强制提醒「**禁止关闭备用无障碍屏幕键盘**」 |
| `tb375fc-status.sh` | 8GB RAM 友好只读状态快照脚本（文本 / `--json`） | 纯只读采集（`sysctl` / `vm_stat` / `pmset` / `system_profiler` / `networksetup`），零写系统目录 |
| `tb375fc-display-helper.swift` | 原生 CoreGraphics / SkyLight 显示辅助工具源码 | 动态绑定 212 字节 CGS 描述符、15s 自动回退、两阶段防 `1001` 内屏恢复 |
| `tb375fc-gestures-daemon.js` | 原生 JXA 底部 9 手势守护进程源码 | 无 `CGEventTap` 的 `NSPanel(alpha=0.02)` 捕获、8pt 死区跨 1/3 屏重计时、锁屏仅放行唤键盘 |
| `tb375fc-window-guard.js` | 原生 JXA 窗口关闭安全守卫源码 | 全屏退出+二次校验防误关、Steam 留后台、QQ 7.0.6 改最小化、瞬态 `-25204/-25202` 不误报权限 |
| `tb375fc-layout-guard.js` | 原生 JXA 15s 外屏切换独立回滚守护 | 轮询 `keep-<token>`/`cancel-<token>`，超时按两阶段恢复内屏防 `1001` |
| `build-on-macos.sh` | 零 Xcode 一键构建与本地签名安装器 | `osacompile` + `PlistBuddy` + `codesign --sign -` + 原子安装至用户目录（支持 `--dry-run`） |
| `tb375fc_ux_engine.py` | 手势与窗口守卫纯逻辑仿真引擎 | 零第三方依赖，作为 macOS 原生守护进程的黄金规则参考 |
| `test_*.py` | Linux 主机自动化语法与逻辑自测套件 | 覆盖 `test_tablet_ux.py`(8) + `test_ux_engine.py`(19) + `test_display_spec.py`(4) |

---

## 在平板 macOS 27.3 上的使用方法

### 1. 首次进桌面防锁死验收（必做第一步）

```bash
./tb375fc-firstboot-check.sh
```

按提示依次验证：
1. 触控指针（点击、拖拽、右键映射、方向与坐标）
2. 软键盘弹出
3. 中文输入
4. **实际锁屏并触控解锁**（未确认通过前，**禁止关闭备用无障碍屏幕键盘**）
5. Wi-Fi 与 SSH 连通性
6. 默认显示与登录项基线记录

### 2. 内屏 HiDPI 缩放切换与回退

预设档位（保持当前刷新率，优先 120Hz）：
- `2x`：`1472x920`（空间档）
- `2.25x`：`1308x818`（均衡档）
- `2.5x`：`1178x736`（大字触控档）

切换示例（需用户环境已安装 `displayplacer`）：

```bash
# 先演练确认命令与状态记录
./tb375fc-scale.sh 2x --dry-run

# 实机切换（15 秒内输入 y 回车确认；超时或 Ctrl+C 自动恢复原模式）
./tb375fc-scale.sh 2x

# 自定义倒计时（例如 20 秒）
./tb375fc-scale.sh 2.25x --timeout 20
```

随时一键还原到上次切换前的模式：

```bash
./tb375fc-scale.sh restore
```

查看当前与可回退模式记录：

```bash
./tb375fc-scale.sh status
```

### 3. 只读状态快照（8GB RAM 友好）

```bash
# 简洁文本摘要
./tb375fc-status.sh

# 结构化 JSON 输出
./tb375fc-status.sh --json
```

---

## 在当前 Linux 主机上的自测命令

```bash
cd /home/ep/code/unixnu-tb375fc/tools/macos-tablet-ux

# 1. 全量 Shell 语法检查
bash -n tb375fc-scale.sh tb375fc-firstboot-check.sh tb375fc-status.sh

# 2. 运行 Python 自动化测试套件
python3 test_tablet_ux.py
```
