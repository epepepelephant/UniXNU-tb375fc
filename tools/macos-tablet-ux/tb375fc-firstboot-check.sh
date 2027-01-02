#!/usr/bin/env bash
# TB375FC macOS 27.3 First-Boot Anti-Lockout Verification Wizard
# Walks through the 6 mandatory first-boot checks in order and enforces the
# rule: DO NOT disable the backup accessibility on-screen keyboard until
# lockscreen touch unlock is verified.

set -euo pipefail

SCRIPT_NAME="$(basename "$0")"
DRY_RUN=0
NON_INTERACTIVE=0

default_state_dir() {
    if [[ -n "${TB375FC_UX_STATE_DIR:-}" ]]; then
        printf '%s\n' "$TB375FC_UX_STATE_DIR"
    elif [[ "$(uname -s)" == "Darwin" ]]; then
        printf '%s\n' "$HOME/Library/Application Support/TB375FC-Desktop"
    else
        printf '%s\n' "${XDG_STATE_HOME:-$HOME/.local/state}/tb375fc-desktop"
    fi
}

STATE_DIR="$(default_state_dir)"

usage() {
    cat <<EOF
用法: $SCRIPT_NAME [选项]

TB375FC 首次进入 macOS 27.3 桌面防锁死验收向导。

选项:
  --non-interactive   非交互模式，输出完整 6 步验收清单与检查结果
  --dry-run           演练模式，不调用 macOS 系统命令，使用模拟基线数据
  --state-dir DIR     基线记录保存目录（默认: ${STATE_DIR}）
  -h, --help          显示帮助信息
EOF
}

parse_args() {
    while [[ $# -gt 0 ]]; do
        case "$1" in
            --non-interactive)
                NON_INTERACTIVE=1
                shift
                ;;
            --dry-run)
                DRY_RUN=1
                shift
                ;;
            --state-dir)
                if [[ $# -lt 2 ]]; then
                    printf '[firstboot-check] [ERROR] --state-dir 需要目录参数。\n' >&2
                    exit 2
                fi
                STATE_DIR="$2"
                shift 2
                ;;
            -h|--help)
                usage
                exit 0
                ;;
            *)
                printf '[firstboot-check] [ERROR] 未知参数: %s\n' "$1" >&2
                usage >&2
                exit 2
                ;;
        esac
    done
}

print_banner() {
    cat <<'EOF'
====================================================================
  TB375FC macOS 27.3 首次进桌面防锁死验收向导
====================================================================
[严重警告] 在第 4 项「实际锁屏并触控解锁」明确确认通过之前：
  >>> 禁止关闭备用无障碍屏幕键盘 <<<
  同时请勿急于修改显示缩放、权限策略或清理恢复入口。
--------------------------------------------------------------------
EOF
}

capture_baseline() {
    local out_file="${STATE_DIR}/firstboot-baseline.txt"
    local ts
    ts="$(date -u '+%Y-%m-%dT%H:%M:%SZ')"

    if [[ "$DRY_RUN" -eq 1 ]]; then
        printf '  [DRY-RUN] 模拟基线快照 -> %s\n' "$out_file"
        printf '    timestamp: %s\n' "$ts"
        printf '    display:   2944x1840 @ 120Hz (HiDPI: 1x native / pending 2x)\n'
        printf '    login_items: (none / clean baseline)\n'
        return 0
    fi

    mkdir -p "$STATE_DIR"
    {
        printf 'TB375FC First-Boot Baseline (%s)\n' "$ts"
        printf '=== Displays ===\n'
        if command -v system_profiler >/dev/null 2>&1; then
            system_profiler SPDisplaysDataType 2>/dev/null || true
        else
            printf '(system_profiler unavailable)\n'
        fi
        printf '\n=== Login Items (User LaunchAgents) ===\n'
        ls -la "$HOME/Library/LaunchAgents" 2>/dev/null || printf '(none)\n'
        if command -v osascript >/dev/null 2>&1; then
            printf '\n=== System Events Login Items ===\n'
            osascript -e 'tell application "System Events" to get the name of every login item' 2>/dev/null || printf '(permission needed or none)\n'
        fi
    } > "$out_file"

    printf '  已将默认显示与登录项基线记录至: %s\n' "$out_file"
}

STEPS_TITLE=(
    "触控指针"
    "软键盘弹出"
    "中文输入"
    "实际锁屏并触控解锁"
    "Wi-Fi 与 SSH 连通性"
    "默认显示与登录项基线记录"
)

STEPS_DETAIL=(
    "确认 NT36532 触控点击、拖拽、右键映射（长按/双指）工作正常，屏幕方向与坐标无偏移/反转。"
    "确认系统辅助/悬浮软键盘可稳定弹出与收起，不遮挡关键系统控件。"
    "确认中文输入法可正常切换、候选词上屏无卡死。"
    "实际执行一次锁屏，并仅使用触控与软键盘输入密码成功解锁。（未确认通过前：禁止关闭备用无障碍屏幕键盘）"
    "确认 Wi-Fi 连接稳定、Terminal 与 SSH 远程登录可用，确保主机侧可随时远程回滚。"
    "记录当前默认显示分辨率、刷新率（120Hz/60Hz）、HiDPI 倍率与登录项基线至用户目录。"
)

run_non_interactive() {
    print_banner
    local mode_label="LIVE"
    if [[ "$DRY_RUN" -eq 1 ]]; then
        mode_label="DRY-RUN"
    fi
    printf '运行模式: NON-INTERACTIVE (%s)\n\n' "$mode_label"

    local i idx
    for i in "${!STEPS_TITLE[@]}"; do
        idx=$((i + 1))
        printf '[ ] 步骤 %d/6: %s\n' "$idx" "${STEPS_TITLE[$i]}"
        printf '    检查项: %s\n' "${STEPS_DETAIL[$i]}"
        if [[ "$idx" -eq 4 ]]; then
            printf '    [强制护栏] 锁屏触控解锁未确认通过前：禁止关闭备用无障碍屏幕键盘！\n'
        fi
        if [[ "$idx" -eq 6 ]]; then
            capture_baseline
        fi
    done

    cat <<'EOF'

--------------------------------------------------------------------
汇总: 已输出全部 6 项防锁死验收清单。
提醒: 在实机逐项确认第 4 项（实际锁屏并触控解锁）通过前，禁止关闭备用无障碍屏幕键盘。
EOF
    return 0
}

run_interactive() {
    print_banner
    local failed_count=0
    local lockscreen_passed=0
    local i idx ans

    for i in "${!STEPS_TITLE[@]}"; do
        idx=$((i + 1))
        printf '\n[步骤 %d/6] %s\n' "$idx" "${STEPS_TITLE[$i]}"
        printf '说明: %s\n' "${STEPS_DETAIL[$i]}"

        if [[ "$idx" -eq 4 ]]; then
            printf '[警告] 若本项未确认通过，禁止关闭备用无障碍屏幕键盘！\n'
        fi

        if [[ "$idx" -eq 6 ]]; then
            capture_baseline
        fi

        printf '请确认该项是否已验证通过？[y/N]: '
        ans=""
        if ! read -r ans; then
            ans="n"
        fi
        ans="$(printf '%s' "$ans" | tr '[:upper:]' '[:lower:]' | tr -d '[:space:]')"
        if [[ "$ans" == "y" || "$ans" == "yes" ]]; then
            printf '  -> [PASS] 步骤 %d: %s\n' "$idx" "${STEPS_TITLE[$i]}"
            if [[ "$idx" -eq 4 ]]; then
                lockscreen_passed=1
            fi
        else
            printf '  -> [FAIL] 步骤 %d: %s 未通过\n' "$idx" "${STEPS_TITLE[$i]}"
            failed_count=$((failed_count + 1))
        fi
    done

    printf '\n====================================================================\n'
    if [[ "$lockscreen_passed" -ne 1 ]]; then
        printf '[高危提醒] 第 4 项（实际锁屏并触控解锁）尚未确认通过：\n'
        printf '  >>> 禁止关闭备用无障碍屏幕键盘 <<<\n'
    fi

    if [[ "$failed_count" -eq 0 ]]; then
        printf '验收结果: 全部 6 项通过！现在可以安全进入缩放与日常体验调优。\n'
        return 0
    else
        printf '验收结果: 有 %d 项未通过，请逐项修复后再继续桌面调优。\n' "$failed_count"
        return 1
    fi
}

main() {
    parse_args "$@"
    if [[ "$NON_INTERACTIVE" -eq 1 ]]; then
        run_non_interactive
    else
        run_interactive
    fi
}

main "$@"
