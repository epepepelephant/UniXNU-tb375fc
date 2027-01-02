#!/usr/bin/env bash
# TB375FC (12.7" 2944x1840 120Hz) macOS 27.3 Internal Display HiDPI Scale Switcher
# Safety guardrail: records previous display mode before switching and runs a
# confirmation countdown (default 15s); automatically rolls back on timeout,
# rejection, EOF, or interrupt signal.

set -euo pipefail

SCRIPT_NAME="$(basename "$0")"
NATIVE_RES="2944x1840"
DEFAULT_TIMEOUT=15

# User-space state directory (never touches /System, boot_a, or UEFI)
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
DRY_RUN=0
TIMEOUT="$DEFAULT_TIMEOUT"
TARGET_PRESET=""
ROLLBACK_NEEDED=0
ROLLBACK_DONE=0
PREV_MODE_SPEC=""
PREV_LABEL=""
PREV_RES=""
PREV_HZ=""
PREV_SCALING=""

usage() {
    cat <<EOF
用法: $SCRIPT_NAME <preset|restore|status> [选项]

TB375FC 内屏 (2944x1840 120Hz) HiDPI 缩放安全切换器（含自动回退护栏）。

预设档位:
  2x       空间档     (1472x920  HiDPI, 接近 13 寸 MacBook 视野)
  2.25x    均衡档     (1308x818  HiDPI, 适合近距离触控与手写)
  2.5x     大字触控档 (1178x736  HiDPI, 纯触控操作更轻松)
  restore  回退至上次切换前记录的原显示模式
  status   查看当前记录的显示模式状态

选项:
  --timeout N         切换后确认倒计时秒数（正整数，默认: ${DEFAULT_TIMEOUT}）
  --dry-run           模拟运行，不调用真实 displayplacer/CoreGraphics，仅打印并记录模拟状态
  --state-dir DIR     指定状态记录目录（默认: ${STATE_DIR}）
  -h, --help          显示此帮助信息

安全护栏:
  切换前自动保存原模式；切换后必须在倒计时内输入 y/yes 确认保留，
  超时、取消或收到中断信号 (SIGINT/SIGTERM/SIGHUP) 将自动回退原模式。
EOF
}

log_info() {
    printf '[tb375fc-scale] %s\n' "$*"
}

log_warn() {
    printf '[tb375fc-scale] [WARN] %s\n' "$*" >&2
}

log_err() {
    printf '[tb375fc-scale] [ERROR] %s\n' "$*" >&2
}

preset_info() {
    case "$1" in
        2x)
            printf '1472x920|空间档|on\n'
            ;;
        2.25x)
            printf '1308x818|均衡档|on\n'
            ;;
        2.5x)
            printf '1178x736|大字触控档|on\n'
            ;;
        *)
            return 1
            ;;
    esac
}

ensure_state_dir() {
    mkdir -p "$STATE_DIR"
}

state_file_path() {
    printf '%s/scale-state.env\n' "$STATE_DIR"
}

prev_file_path() {
    printf '%s/scale-previous.env\n' "$STATE_DIR"
}

save_env_record() {
    local file_path="$1"
    local label="$2"
    local res="$3"
    local hz="$4"
    local scaling="$5"
    local raw_spec="$6"
    local ts
    ts="$(date -u '+%Y-%m-%dT%H:%M:%SZ')"
    ensure_state_dir
    cat > "$file_path" <<EOF
MODE_LABEL='${label}'
MODE_RES='${res}'
MODE_HZ='${hz}'
MODE_SCALING='${scaling}'
MODE_SPEC='${raw_spec}'
UPDATED_AT='${ts}'
EOF
}

load_env_record() {
    local file_path="$1"
    if [[ ! -f "$file_path" ]]; then
        return 1
    fi
    # shellcheck disable=SC1090
    source "$file_path"
    return 0
}

detect_current_mode() {
    if [[ "$DRY_RUN" -eq 1 ]]; then
        local sf
        sf="$(state_file_path)"
        if load_env_record "$sf"; then
            PREV_LABEL="${MODE_LABEL:-native}"
            PREV_RES="${MODE_RES:-$NATIVE_RES}"
            PREV_HZ="${MODE_HZ:-120}"
            PREV_SCALING="${MODE_SCALING:-off}"
            PREV_MODE_SPEC="${MODE_SPEC:-id:TB375FC-INTERNAL res:${PREV_RES} hz:${PREV_HZ} scaling:${PREV_SCALING}}"
        else
            PREV_LABEL="native"
            PREV_RES="$NATIVE_RES"
            PREV_HZ="120"
            PREV_SCALING="off"
            PREV_MODE_SPEC="id:TB375FC-INTERNAL res:${NATIVE_RES} hz:120 scaling:off"
        fi
        return 0
    fi

    if [[ "$(uname -s)" != "Darwin" ]]; then
        log_err "非 macOS 环境不支持真实显示切换；请使用 --dry-run 进行演练与自测。"
        return 1
    fi

    if ! command -v displayplacer >/dev/null 2>&1; then
        log_err "未找到 displayplacer。请先在用户环境安装 displayplacer，或使用 --dry-run 演练。"
        return 1
    fi

    local list_out current_cmd disp_id cur_res cur_hz cur_scaling
    list_out="$(displayplacer list 2>/dev/null || true)"
    current_cmd="$(printf '%s\n' "$list_out" | grep -E '^displayplacer ' | tail -n 1 || true)"
    if [[ -z "$current_cmd" ]]; then
        log_err "无法从 displayplacer list 解析当前显示配置。"
        return 1
    fi

    # Extract first quoted display spec from the displayplacer restore line
    PREV_MODE_SPEC="$(printf '%s\n' "$current_cmd" | sed -E 's/^displayplacer[[:space:]]+"([^"]+)".*/\1/')"
    disp_id="$(printf '%s\n' "$PREV_MODE_SPEC" | grep -oE 'id:[^[:space:]]+' | head -n 1 || printf 'id:unknown')"
    cur_res="$(printf '%s\n' "$PREV_MODE_SPEC" | grep -oE 'res:[0-9]+x[0-9]+' | head -n 1 | cut -d: -f2 || printf '%s' "$NATIVE_RES")"
    # Only record hz if the original displayplacer spec explicitly specifies hz:
    cur_hz="$(printf '%s\n' "$PREV_MODE_SPEC" | grep -oE '(^|[[:space:]])hz:[0-9]+' | head -n 1 | sed -E 's/^[[:space:]]*hz://' || true)"
    cur_scaling="$(printf '%s\n' "$PREV_MODE_SPEC" | grep -oE 'scaling:(on|off)' | head -n 1 | cut -d: -f2 || printf 'on')"

    PREV_LABEL="captured(${disp_id})"
    PREV_RES="$cur_res"
    PREV_HZ="$cur_hz"
    PREV_SCALING="$cur_scaling"
    return 0
}

apply_mode_spec() {
    local label="$1"
    local res="$2"
    local hz="$3"
    local scaling="$4"
    local spec="$5"
    local action_desc="$6"

    if [[ "$DRY_RUN" -eq 1 ]]; then
        log_info "[DRY-RUN] ${action_desc}: displayplacer \"${spec}\""
        save_env_record "$(state_file_path)" "$label" "$res" "$hz" "$scaling" "$spec"
        return 0
    fi

    log_info "${action_desc}: displayplacer \"${spec}\""
    displayplacer "$spec"
    save_env_record "$(state_file_path)" "$label" "$res" "$hz" "$scaling" "$spec"
}

perform_rollback() {
    local reason="$1"
    if [[ "$ROLLBACK_NEEDED" -eq 0 || "$ROLLBACK_DONE" -eq 1 ]]; then
        return 0
    fi
    ROLLBACK_DONE=1
    ROLLBACK_NEEDED=0
    log_warn "触发自动回退（原因: ${reason}），正在恢复原显示模式: ${PREV_RES} @ ${PREV_HZ}Hz (scaling:${PREV_SCALING})"
    apply_mode_spec "$PREV_LABEL" "$PREV_RES" "$PREV_HZ" "$PREV_SCALING" "$PREV_MODE_SPEC" "自动回退原模式"
    log_info "原显示模式已恢复。"
}

handle_signal() {
    local sig="$1"
    echo "" >&2
    perform_rollback "收到信号 ${sig}"
    exit 130
}

show_status() {
    local sf pf
    sf="$(state_file_path)"
    pf="$(prev_file_path)"
    log_info "状态目录: ${STATE_DIR}"
    if load_env_record "$sf"; then
        log_info "当前记录模式: label=${MODE_LABEL} res=${MODE_RES} hz=${MODE_HZ} scaling=${MODE_SCALING} (updated=${UPDATED_AT})"
    else
        log_info "当前记录模式: 尚无切换记录（默认原生 ${NATIVE_RES} @ 120Hz）"
    fi
    if load_env_record "$pf"; then
        log_info "可回退基线:   label=${MODE_LABEL} res=${MODE_RES} hz=${MODE_HZ} scaling=${MODE_SCALING} (updated=${UPDATED_AT})"
    else
        log_info "可回退基线:   无"
    fi
}

do_restore() {
    local pf
    pf="$(prev_file_path)"
    if ! load_env_record "$pf"; then
        log_err "未找到可回退的先前模式记录（${pf}）。请先执行一次缩放切换。"
        return 1
    fi
    local target_label="$MODE_LABEL"
    local target_res="$MODE_RES"
    local target_hz="$MODE_HZ"
    local target_scaling="$MODE_SCALING"
    local target_spec="$MODE_SPEC"

    log_info "正在恢复上次记录的原显示模式: ${target_label} (${target_res} @ ${target_hz}Hz, scaling:${target_scaling})"
    apply_mode_spec "$target_label" "$target_res" "$target_hz" "$target_scaling" "$target_spec" "手动恢复原模式"
    log_info "恢复完成。"
}

do_switch() {
    local preset="$1"
    local info target_res target_desc target_scaling
    if ! info="$(preset_info "$preset")"; then
        log_err "非法缩放档位: '${preset}'。仅支持: 2x (1472x920), 2.25x (1308x818), 2.5x (1178x736), restore, status"
        return 2
    fi

    IFS='|' read -r target_res target_desc target_scaling <<< "$info"

    detect_current_mode
    log_info "切换前原模式: ${PREV_LABEL} (${PREV_RES} @ ${PREV_HZ}Hz, scaling:${PREV_SCALING})"
    save_env_record "$(prev_file_path)" "$PREV_LABEL" "$PREV_RES" "$PREV_HZ" "$PREV_SCALING" "$PREV_MODE_SPEC"

    # Preserve display id; only append hz: if the original spec explicitly included hz:
    local disp_id target_spec hz_desc
    disp_id="$(printf '%s\n' "$PREV_MODE_SPEC" | grep -oE 'id:[^[:space:]]+' | head -n 1 || printf 'id:TB375FC-INTERNAL')"
    if [[ -n "$PREV_HZ" ]] && printf '%s\n' "$PREV_MODE_SPEC" | grep -qE '(^|[[:space:]])hz:[0-9]+'; then
        target_spec="${disp_id} res:${target_res} hz:${PREV_HZ} scaling:${target_scaling}"
        hz_desc="@ ${PREV_HZ}Hz"
    else
        target_spec="${disp_id} res:${target_res} scaling:${target_scaling}"
        hz_desc="(default Hz)"
    fi

    log_info "目标档位: ${preset}（${target_desc}） -> ${target_res} ${hz_desc} (HiDPI scaling:${target_scaling})"

    trap 'handle_signal SIGINT' INT
    trap 'handle_signal SIGTERM' TERM
    trap 'handle_signal SIGHUP' HUP

    ROLLBACK_NEEDED=1
    apply_mode_spec "$preset" "$target_res" "$PREV_HZ" "$target_scaling" "$target_spec" "切换到 ${preset} (${target_desc})"

    log_info "请在 ${TIMEOUT} 秒内输入 y 或 yes 并回车以确认保留新缩放；否则将自动回退原模式。"
    printf '确认保留 %s (%s %s)？[y/N] (%ds 后自动回退): ' "$preset" "$target_res" "$hz_desc" "$TIMEOUT"

    local answer=""
    if read -r -t "$TIMEOUT" answer; then
        local normalized
        normalized="$(printf '%s' "$answer" | tr '[:upper:]' '[:lower:]' | tr -d '[:space:]')"
        if [[ "$normalized" == "y" || "$normalized" == "yes" || "$normalized" == "keep" ]]; then
            ROLLBACK_NEEDED=0
            trap - INT TERM HUP
            log_info "已确认保留档位 ${preset} (${target_res} ${hz_desc})。如需还原可执行: $SCRIPT_NAME restore"
            return 0
        else
            perform_rollback "用户取消或输入非确认值 ('${answer}')"
            trap - INT TERM HUP
            return 1
        fi
    else
        local rc=$?
        echo ""
        if [[ "$rc" -gt 128 ]]; then
            perform_rollback "等待确认超时 (${TIMEOUT}s)"
        else
            perform_rollback "未收到确认输入 (EOF/超时, rc=${rc})"
        fi
        trap - INT TERM HUP
        return 1
    fi
}

parse_args() {
    while [[ $# -gt 0 ]]; do
        case "$1" in
            --dry-run)
                DRY_RUN=1
                shift
                ;;
            --timeout)
                if [[ $# -lt 2 ]]; then
                    log_err "--timeout 需要正整数参数。"
                    exit 2
                fi
                if ! [[ "$2" =~ ^[1-9][0-9]*$ ]]; then
                    log_err "非法 --timeout 值: '$2'（必须为正整数秒）。"
                    exit 2
                fi
                TIMEOUT="$2"
                shift 2
                ;;
            --state-dir)
                if [[ $# -lt 2 ]]; then
                    log_err "--state-dir 需要目录路径参数。"
                    exit 2
                fi
                STATE_DIR="$2"
                shift 2
                ;;
            -h|--help)
                usage
                exit 0
                ;;
            -*)
                log_err "未知选项: $1"
                usage >&2
                exit 2
                ;;
            *)
                if [[ -n "$TARGET_PRESET" ]]; then
                    log_err "多余的位置参数: $1"
                    exit 2
                fi
                TARGET_PRESET="$1"
                shift
                ;;
        esac
    done

    if [[ -z "$TARGET_PRESET" ]]; then
        log_err "缺少档位参数。请指定 2x / 2.25x / 2.5x / restore / status。"
        usage >&2
        exit 2
    fi
}

main() {
    parse_args "$@"
    case "$TARGET_PRESET" in
        status)
            show_status
            ;;
        restore)
            do_restore
            ;;
        *)
            do_switch "$TARGET_PRESET"
            ;;
    esac
}

main "$@"
