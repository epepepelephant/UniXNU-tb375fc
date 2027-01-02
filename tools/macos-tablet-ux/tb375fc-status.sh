#!/usr/bin/env bash
# TB375FC (8GB RAM, 12.7" 2944x1840 120Hz) macOS 27.3 Read-Only Status Snapshot
# Strictly read-only: zero writes to /System or any system directory.
# Supports --dry-run (for Linux host simulation) and text/JSON output.

set -euo pipefail

SCRIPT_NAME="$(basename "$0")"
DRY_RUN=0
OUTPUT_FORMAT="text"

usage() {
    cat <<EOF
用法: $SCRIPT_NAME [选项]

TB375FC 8GB RAM 友好只读状态快照脚本（零写系统目录）。

选项:
  --dry-run           在非 macOS/测试环境输出 TB375FC 模拟状态快照
  --json              以 JSON 格式输出（等同于 --format json）
  --format text|json  指定输出格式（默认: text）
  -h, --help          显示帮助信息
EOF
}

parse_args() {
    while [[ $# -gt 0 ]]; do
        case "$1" in
            --dry-run)
                DRY_RUN=1
                shift
                ;;
            --json)
                OUTPUT_FORMAT="json"
                shift
                ;;
            --format)
                if [[ $# -lt 2 ]]; then
                    printf '[tb375fc-status] [ERROR] --format 需要 text 或 json。\n' >&2
                    exit 2
                fi
                case "$2" in
                    text|json)
                        OUTPUT_FORMAT="$2"
                        ;;
                    *)
                        printf '[tb375fc-status] [ERROR] 不支持的输出格式: %s（仅支持 text 或 json）\n' "$2" >&2
                        exit 2
                        ;;
                esac
                shift 2
                ;;
            -h|--help)
                usage
                exit 0
                ;;
            *)
                printf '[tb375fc-status] [ERROR] 未知参数: %s\n' "$1" >&2
                usage >&2
                exit 2
                ;;
        esac
    done
}

json_escape() {
    local s="$1"
    local bs='\\'
    local q='\"'
    s="${s//\\/$bs}"
    s="${s//\"/$q}"
    s="${s//$'\n'/\\n}"
    s="${s//$'\r'/}"
    s="${s//$'\t'/\\t}"
    printf '%s' "$s"
}

# Collected fields
TIMESTAMP="$(date -u '+%Y-%m-%dT%H:%M:%SZ')"
DEVICE_NAME="TB375FC (Lenovo Xiaoxin Pad Pro 12.7 2025)"
OS_VERSION=""
CPU_SUMMARY=""
MEM_TOTAL_MB=""
MEM_COMPRESSED_MB=""
MEM_COMPRESSOR_MODE=""
MEM_FREE_MB=""
BATTERY_SUMMARY=""
DISPLAY_SUMMARY=""
NETWORK_SUMMARY=""

collect_dry_run() {
    OS_VERSION="macOS 27.3 (simulated)"
    CPU_SUMMARY="ARM64 8-core (Dimensity 8300 / Mali-G615 shared RAM)"
    MEM_TOTAL_MB="8192"
    MEM_COMPRESSED_MB="384"
    MEM_COMPRESSOR_MODE="2"
    MEM_FREE_MB="2450"
    BATTERY_SUMMARY="84% (discharging, MM8013A/MT6375 simulated)"
    DISPLAY_SUMMARY="1472x920 HiDPI (2944x1840 native @ 120Hz)"
    NETWORK_SUMMARY="en0 Wi-Fi: Connected (TB375FC-Lab-5G)"
}

collect_macos_readonly() {
    if [[ "$(uname -s)" != "Darwin" ]]; then
        printf '[tb375fc-status] [ERROR] 当前非 macOS 环境，请使用 --dry-run 运行只读模拟输出。\n' >&2
        exit 1
    fi

    local prod_ver build_ver
    prod_ver="$(sw_vers -productVersion 2>/dev/null || printf 'unknown')"
    build_ver="$(sw_vers -buildVersion 2>/dev/null || printf 'unknown')"
    OS_VERSION="macOS ${prod_ver} (${build_ver})"

    local cpu_brand cpu_ncpu
    cpu_brand="$(sysctl -n machdep.cpu.brand_string 2>/dev/null || sysctl -n hw.model 2>/dev/null || printf 'ARM64')"
    cpu_ncpu="$(sysctl -n hw.ncpu 2>/dev/null || printf '?')"
    CPU_SUMMARY="${cpu_brand} (${cpu_ncpu} cores)"

    local mem_bytes page_size
    mem_bytes="$(sysctl -n hw.memsize 2>/dev/null || printf '0')"
    MEM_TOTAL_MB="$(( mem_bytes / 1024 / 1024 ))"
    MEM_COMPRESSOR_MODE="$(sysctl -n vm.compressor_mode 2>/dev/null || printf 'unknown')"

    local vm_out pages_free pages_compressed
    vm_out="$(vm_stat 2>/dev/null || true)"
    page_size="$(printf '%s\n' "$vm_out" | head -n 1 | grep -oE '[0-9]+' | head -n 1 || printf '16384')"
    pages_free="$(printf '%s\n' "$vm_out" | awk '/Pages free:/ {gsub(/\./,"",$3); print $3; exit}' || printf '0')"
    pages_compressed="$(printf '%s\n' "$vm_out" | awk '/Pages occupied by compressor:/ {gsub(/\./,"",$5); print $5; exit}' || printf '0')"
    pages_free="${pages_free:-0}"
    pages_compressed="${pages_compressed:-0}"
    MEM_FREE_MB="$(( pages_free * page_size / 1024 / 1024 ))"
    MEM_COMPRESSED_MB="$(( pages_compressed * page_size / 1024 / 1024 ))"

    local batt_line
    batt_line="$(pmset -g batt 2>/dev/null | grep -E 'InternalBattery|%' | head -n 1 | tr '\t' ' ' | sed -E 's/[[:space:]]+/ /g' || true)"
    BATTERY_SUMMARY="${batt_line:-unavailable}"

    local disp_res
    disp_res="$(system_profiler SPDisplaysDataType 2>/dev/null | awk -F': ' '/Resolution:/ {print $2; exit}' | sed -E 's/^[[:space:]]+//' || true)"
    DISPLAY_SUMMARY="${disp_res:-unavailable}"

    local wifi_dev wifi_net
    wifi_dev="$(networksetup -listallhardwareports 2>/dev/null | awk '/Wi-Fi|AirPort/{getline; print $2; exit}' || printf 'en0')"
    wifi_dev="${wifi_dev:-en0}"
    wifi_net="$(networksetup -getairportnetwork "$wifi_dev" 2>/dev/null | head -n 1 || printf 'unavailable')"
    NETWORK_SUMMARY="${wifi_dev}: ${wifi_net}"
}

emit_text() {
    local mode_str="readonly-live"
    if [[ "$DRY_RUN" -eq 1 ]]; then
        mode_str="readonly-dry-run"
    fi
    cat <<EOF
=== TB375FC 状态快照 (${mode_str}) ===
时间:       ${TIMESTAMP}
设备:       ${DEVICE_NAME}
系统:       ${OS_VERSION}
处理器:     ${CPU_SUMMARY}
内存 (8GB): 总计 ${MEM_TOTAL_MB} MB | 空闲 ${MEM_FREE_MB} MB | 压缩占用 ${MEM_COMPRESSED_MB} MB (vm_compressor=${MEM_COMPRESSOR_MODE})
电池/供电:  ${BATTERY_SUMMARY}
显示输出:   ${DISPLAY_SUMMARY}
网络状态:   ${NETWORK_SUMMARY}
写盘策略:   只读采集（零写系统目录）
EOF
}

emit_json() {
    local dry_bool="false"
    if [[ "$DRY_RUN" -eq 1 ]]; then
        dry_bool="true"
    fi
    cat <<EOF
{
  "timestamp": "$(json_escape "$TIMESTAMP")",
  "device": "$(json_escape "$DEVICE_NAME")",
  "os": "$(json_escape "$OS_VERSION")",
  "dry_run": ${dry_bool},
  "read_only": true,
  "cpu": "$(json_escape "$CPU_SUMMARY")",
  "memory": {
    "total_mb": ${MEM_TOTAL_MB:-0},
    "free_mb": ${MEM_FREE_MB:-0},
    "compressed_mb": ${MEM_COMPRESSED_MB:-0},
    "vm_compressor_mode": "$(json_escape "$MEM_COMPRESSOR_MODE")"
  },
  "battery": "$(json_escape "$BATTERY_SUMMARY")",
  "display": "$(json_escape "$DISPLAY_SUMMARY")",
  "network": "$(json_escape "$NETWORK_SUMMARY")"
}
EOF
}

main() {
    parse_args "$@"
    if [[ "$DRY_RUN" -eq 1 ]]; then
        collect_dry_run
    else
        collect_macos_readonly
    fi

    if [[ "$OUTPUT_FORMAT" == "json" ]]; then
        emit_json
    else
        emit_text
    fi
}

main "$@"
