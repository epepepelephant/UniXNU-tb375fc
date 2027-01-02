#!/usr/bin/env bash
# build-on-macos.sh
# Zero-Xcode native build, bundle, sign, and atomic install script for TB375FC macOS 27.3 tools.
#
# Usage:
#   ./build-on-macos.sh [--dry-run] [--install-dir <path>]
#
# Targets built into staging dir (same-volume mktemp -d) and atomically moved into
# ~/Library/Application Support/TB375FC-Desktop/apps (refuses to overwrite existing target):
#   - tb375fc-gestures-daemon.js -> TB375FC-Gestures.app      (local.tb375fc.gestures-daemon, stay-open -s)
#   - tb375fc-window-guard.js    -> TB375FC-WindowGuard.app   (local.tb375fc.window-guard, one-shot)
#   - tb375fc-layout-guard.js    -> TB375FC-LayoutGuard.app   (local.tb375fc.layout-guard, one-shot)
#   - tb375fc-display-helper.swift (optional, if swiftc is installed) -> tb375fc-display-helper

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DRY_RUN=0
INSTALL_DIR="${HOME}/Library/Application Support/TB375FC-Desktop/apps"
STAGING_DIR=""

usage() {
  cat <<'EOF'
Usage: build-on-macos.sh [--dry-run] [--install-dir <path>] [-h|--help]

Options:
  --dry-run             Validate source files and print planned build/sign/install steps
                        without requiring macOS tools (safe to run on Linux host).
  --install-dir <path>  Override install destination
                        (default: ~/Library/Application Support/TB375FC-Desktop/apps).
  -h, --help            Show this help message.
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --dry-run)
      DRY_RUN=1
      shift
      ;;
    --install-dir)
      if [[ $# -lt 2 ]]; then
        echo "[FAIL] --install-dir requires a path argument" >&2
        exit 2
      fi
      INSTALL_DIR="$2"
      shift 2
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    *)
      echo "[FAIL] Unknown argument: $1" >&2
      usage >&2
      exit 2
      ;;
  esac
done

cleanup() {
  if [[ -n "${STAGING_DIR}" && -d "${STAGING_DIR}" ]]; then
    rm -rf "${STAGING_DIR}"
  fi
}
trap cleanup EXIT INT TERM

log_info() {
  printf '[INFO] %s\n' "$*"
}

log_dry() {
  printf '[DRY-RUN] %s\n' "$*"
}

log_fail() {
  printf '[FAIL] %s\n' "$*" >&2
}

# JXA build matrix: "<source_file>:<app_name>:<bundle_id>:<stay_open>"
# Only the resident gestures daemon uses stay-open (-s); one-shot guards omit -s.
JXA_TARGETS=(
  "tb375fc-gestures-daemon.js:TB375FC-Gestures.app:local.tb375fc.gestures-daemon:1"
  "tb375fc-window-guard.js:TB375FC-WindowGuard.app:local.tb375fc.window-guard:0"
  "tb375fc-layout-guard.js:TB375FC-LayoutGuard.app:local.tb375fc.layout-guard:0"
)

SWIFT_SRC="${SCRIPT_DIR}/tb375fc-display-helper.swift"
PLIST_BUDDY="/usr/libexec/PlistBuddy"

# 1. Verify source files exist
for entry in "${JXA_TARGETS[@]}"; do
  IFS=':' read -r src_file _ _ _ <<< "${entry}"
  if [[ ! -f "${SCRIPT_DIR}/${src_file}" ]]; then
    log_fail "Missing required JXA source: ${SCRIPT_DIR}/${src_file}"
    exit 1
  fi
done
log_info "Verified all ${#JXA_TARGETS[@]} JXA source files in ${SCRIPT_DIR}"

# 2. Check target directory safety (refuse overwrite to protect existing backups or symlinks)
if [[ -e "${INSTALL_DIR}" || -L "${INSTALL_DIR}" ]]; then
  if [[ "${DRY_RUN}" -eq 1 ]]; then
    log_dry "Target already exists (${INSTALL_DIR}); real run would refuse overwrite to protect backup."
  else
    log_fail "Target directory already exists: ${INSTALL_DIR}"
    log_fail "Refusing to overwrite to protect existing backups. Move or remove it first."
    exit 1
  fi
fi

# 3. Environment and toolchain check
OS_NAME="$(uname -s)"
ARCH_NAME="$(uname -m)"

if [[ "${DRY_RUN}" -eq 0 ]]; then
  if [[ "${OS_NAME}" != "Darwin" ]]; then
    log_fail "This script must run on macOS (detected: ${OS_NAME}). Use --dry-run on Linux."
    exit 1
  fi
  if [[ "${ARCH_NAME}" != "arm64" ]]; then
    log_fail "Expected macOS arm64 (detected: ${ARCH_NAME})."
    exit 1
  fi

  for tool in osacompile plutil codesign; do
    if ! command -v "${tool}" >/dev/null 2>&1; then
      log_fail "Required macOS system tool not found: ${tool}"
      exit 1
    fi
  done
  if [[ ! -x "${PLIST_BUDDY}" ]]; then
    log_fail "Required macOS system tool not found: ${PLIST_BUDDY}"
    exit 1
  fi
  log_info "Environment verified: macOS ${ARCH_NAME} with osacompile, PlistBuddy, plutil, codesign"
else
  log_dry "Host environment: ${OS_NAME} ${ARCH_NAME} (skipping macOS arm64 & toolchain enforcement)"
fi

# 4. Create isolated staging directory under INSTALL_PARENT for same-volume atomic move
INSTALL_PARENT="$(dirname "${INSTALL_DIR}")"
if [[ "${DRY_RUN}" -eq 1 ]]; then
  STAGING_DIR="${INSTALL_PARENT}/.tb375fc-build.DRYRUN"
  log_dry "mkdir -p \"${INSTALL_PARENT}\""
  log_dry "STAGING_DIR=\$(mktemp -d \"${INSTALL_PARENT}/.tb375fc-build.XXXXXX\")"
else
  mkdir -p "${INSTALL_PARENT}"
  STAGING_DIR="$(mktemp -d "${INSTALL_PARENT}/.tb375fc-build.XXXXXX")"
  log_info "Created same-volume staging directory: ${STAGING_DIR}"
fi

build_jxa_app() {
  local src_path="$1"
  local app_name="$2"
  local bundle_id="$3"
  local stay_open="$4"
  local app_path="${STAGING_DIR}/${app_name}"
  local plist_path="${app_path}/Contents/Info.plist"
  local compile_args=(-l JavaScript)

  if [[ "${stay_open}" -eq 1 ]]; then
    compile_args+=(-s)
  fi

  if [[ "${DRY_RUN}" -eq 1 ]]; then
    log_dry "osacompile ${compile_args[*]} -o \"${app_path}\" \"${src_path}\""
    log_dry "${PLIST_BUDDY} -c \"Set :CFBundleIdentifier ${bundle_id}\" \"${plist_path}\" || Add"
    log_dry "${PLIST_BUDDY} -c \"Add :LSUIElement bool true\" \"${plist_path}\""
    log_dry "plutil -lint \"${plist_path}\""
    log_dry "codesign --force --sign - \"${app_path}\""
    log_dry "codesign --verify --deep --strict \"${app_path}\""
    return 0
  fi

  log_info "Compiling ${src_path##*/} -> ${app_name} (${bundle_id}, stay_open=${stay_open})"
  osacompile "${compile_args[@]}" -o "${app_path}" "${src_path}"

  if "${PLIST_BUDDY}" -c "Print :CFBundleIdentifier" "${plist_path}" >/dev/null 2>&1; then
    "${PLIST_BUDDY}" -c "Set :CFBundleIdentifier ${bundle_id}" "${plist_path}"
  else
    "${PLIST_BUDDY}" -c "Add :CFBundleIdentifier string ${bundle_id}" "${plist_path}"
  fi

  if "${PLIST_BUDDY}" -c "Print :LSUIElement" "${plist_path}" >/dev/null 2>&1; then
    "${PLIST_BUDDY}" -c "Set :LSUIElement true" "${plist_path}"
  else
    "${PLIST_BUDDY}" -c "Add :LSUIElement bool true" "${plist_path}"
  fi

  plutil -lint "${plist_path}"
  codesign --force --sign - "${app_path}"
  codesign --verify --deep --strict "${app_path}"
}

for entry in "${JXA_TARGETS[@]}"; do
  IFS=':' read -r src_file app_name bundle_id stay_open <<< "${entry}"
  build_jxa_app "${SCRIPT_DIR}/${src_file}" "${app_name}" "${bundle_id}" "${stay_open}"
done

# 5. Optional Swift display helper compilation (if swiftc is available)
if [[ -f "${SWIFT_SRC}" ]]; then
  if [[ "${DRY_RUN}" -eq 1 ]]; then
    log_dry "Optional swiftc check: if swiftc is present, compile ${SWIFT_SRC##*/} -> ${STAGING_DIR}/tb375fc-display-helper"
    log_dry "codesign --force --sign - \"${STAGING_DIR}/tb375fc-display-helper\" && codesign --verify --strict \"${STAGING_DIR}/tb375fc-display-helper\""
  elif command -v swiftc >/dev/null 2>&1; then
    log_info "Detected swiftc; compiling tb375fc-display-helper.swift"
    swiftc -O "${SWIFT_SRC}" -o "${STAGING_DIR}/tb375fc-display-helper"
    codesign --force --sign - "${STAGING_DIR}/tb375fc-display-helper"
    codesign --verify --strict "${STAGING_DIR}/tb375fc-display-helper"
  else
    log_info "swiftc not found; skipping optional tb375fc-display-helper.swift (JXA suite still complete)"
  fi
fi

# 6. Atomic install into target directory
if [[ "${DRY_RUN}" -eq 1 ]]; then
  log_dry "mv \"${STAGING_DIR}\" \"${INSTALL_DIR}\"  # same-volume atomic move (refuses overwrite)"
  STAGING_DIR=""
  log_info "Dry-run completed successfully."
else
  if [[ -e "${INSTALL_DIR}" || -L "${INSTALL_DIR}" ]]; then
    log_fail "Target appeared during build (${INSTALL_DIR}); aborting without overwrite."
    exit 1
  fi
  mv "${STAGING_DIR}" "${INSTALL_DIR}"
  STAGING_DIR=""
  log_info "Atomically installed TB375FC native suite to: ${INSTALL_DIR}"
fi
