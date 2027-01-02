// tb375fc-display-helper.swift
// Independent CoreGraphics / SkyLight display helper prototype for TB375FC (macOS 27.3 arm64).
// Build on macOS: swiftc -O tb375fc-display-helper.swift -o tb375fc-display-helper
//
// Features:
//   list                                  List online displays and active modes
//   set-hidpi <w> <h> [--timeout 15]      Switch internal display to same-Hz HiDPI mode with auto-rollback
//   restore-internal                      Two-stage recovery from external-only mode (avoids WindowServer 1001)

import Foundation
import Darwin
import CoreGraphics

// MARK: - Dynamic SkyLight / CGS Private Symbol Binding

private typealias CGSGetNumberOfDisplayModesFn = @convention(c) (CGDirectDisplayID, UnsafeMutablePointer<Int32>) -> Int32
private typealias CGSGetDisplayModeDescriptionOfLengthFn = @convention(c) (CGDirectDisplayID, Int32, UnsafeMutableRawPointer, Int32) -> Int32
private typealias CGSGetCurrentDisplayModeFn = @convention(c) (CGDirectDisplayID, UnsafeMutablePointer<Int32>) -> Int32
private typealias CGSConfigureDisplayModeFn = @convention(c) (CGDisplayConfigRef?, CGDirectDisplayID, Int32) -> Int32
private typealias CGSConfigureDisplayEnabledFn = @convention(c) (CGDisplayConfigRef?, CGDirectDisplayID, Bool) -> Int32

private struct CGSBridge {
    let getNumModes: CGSGetNumberOfDisplayModesFn
    let getModeDesc: CGSGetDisplayModeDescriptionOfLengthFn
    let getCurrentMode: CGSGetCurrentDisplayModeFn
    let configureMode: CGSConfigureDisplayModeFn
    let configureEnabled: CGSConfigureDisplayEnabledFn

    static func load() -> CGSBridge? {
        guard let handle = dlopen("/System/Library/PrivateFrameworks/SkyLight.framework/SkyLight", RTLD_LAZY)
            ?? dlopen("/System/Library/Frameworks/CoreGraphics.framework/CoreGraphics", RTLD_LAZY) else {
            return nil
        }
        func sym<T>(_ name: String, as type: T.Type) -> T? {
            guard let ptr = dlsym(handle, name) else { return nil }
            return unsafeBitCast(ptr, to: type)
        }
        guard let n = sym("CGSGetNumberOfDisplayModes", as: CGSGetNumberOfDisplayModesFn.self),
              let d = sym("CGSGetDisplayModeDescriptionOfLength", as: CGSGetDisplayModeDescriptionOfLengthFn.self),
              let c = sym("CGSGetCurrentDisplayMode", as: CGSGetCurrentDisplayModeFn.self),
              let m = sym("CGSConfigureDisplayMode", as: CGSConfigureDisplayModeFn.self),
              let e = sym("CGSConfigureDisplayEnabled", as: CGSConfigureDisplayEnabledFn.self) else {
            return nil
        }
        return CGSBridge(getNumModes: n, getModeDesc: d, getCurrentMode: c, configureMode: m, configureEnabled: e)
    }
}

private struct CGSModeInfo {
    let modeID: Int32
    let flags: UInt32
    let width: UInt32
    let height: UInt32
    let refreshHz: UInt32
    let scaleBits: UInt32

    var isUsable: Bool { (flags & 1) != 0 }
    var isHiDPI: Bool { scaleBits == 0x40000000 }
}

private func readUInt16LE(_ buf: [UInt8], offset: Int) -> UInt16 {
    return UInt16(buf[offset])
        | (UInt16(buf[offset + 1]) << 8)
}

private func readUInt32LE(_ buf: [UInt8], offset: Int) -> UInt32 {
    return UInt32(buf[offset])
        | (UInt32(buf[offset + 1]) << 8)
        | (UInt32(buf[offset + 2]) << 16)
        | (UInt32(buf[offset + 3]) << 24)
}

private func enumerateCGSModes(bridge: CGSBridge, displayID: CGDirectDisplayID) -> [CGSModeInfo] {
    var count: Int32 = 0
    guard bridge.getNumModes(displayID, &count) == 0, count > 0 else { return [] }
    var result: [CGSModeInfo] = []
    var raw = [UInt8](repeating: 0, count: 212)
    for idx in 0..<count {
        let rc = raw.withUnsafeMutableBytes { ptr -> Int32 in
            guard let base = ptr.baseAddress else { return -1 }
            return bridge.getModeDesc(displayID, idx, base, 212)
        }
        if rc != 0 { continue }
        // Refresh rate offset compatibility:
        // - macOS 27.3 (26C62, verified via Display.js): uint32 at offset 36
        // - Legacy macOS: uint16 at offset 190 (used as fallback when offset 36 is 0)
        let primaryHz = readUInt32LE(raw, offset: 36)
        let refreshHz = primaryHz != 0 ? primaryHz : UInt32(readUInt16LE(raw, offset: 190))
        let info = CGSModeInfo(
            modeID: Int32(bitPattern: readUInt32LE(raw, offset: 0)),
            flags: readUInt32LE(raw, offset: 4),
            width: readUInt32LE(raw, offset: 8),
            height: readUInt32LE(raw, offset: 12),
            refreshHz: refreshHz,
            scaleBits: readUInt32LE(raw, offset: 208)
        )
        result.append(info)
    }
    return result
}

// MARK: - Display Queries & Transactions

private func getOnlineDisplays() -> [CGDirectDisplayID] {
    var count: UInt32 = 0
    guard CGGetOnlineDisplayList(0, nil, &count) == .success, count > 0 else { return [] }
    var ids = [CGDirectDisplayID](repeating: 0, count: Int(count))
    guard CGGetOnlineDisplayList(count, &ids, &count) == .success else { return [] }
    return Array(ids.prefix(Int(count)))
}

private func findBuiltinDisplay() -> CGDirectDisplayID? {
    return getOnlineDisplays().first(where: { CGDisplayIsBuiltin($0) != 0 })
}

private func applyModeTransaction(bridge: CGSBridge, displayID: CGDirectDisplayID, modeID: Int32, scope: CGConfigureOption) -> Bool {
    var cfg: CGDisplayConfigRef?
    guard CGBeginDisplayConfiguration(&cfg) == .success, let config = cfg else { return false }
    if bridge.configureMode(config, displayID, modeID) != 0 {
        CGCancelDisplayConfiguration(config)
        return false
    }
    return CGCompleteDisplayConfiguration(config, scope) == .success
}

// MARK: - Signal Guardrail for Confirmation Countdown

private var gInterruptedSignal: Int32 = 0

private func handleInterruptSignal(_ sig: Int32) {
    gInterruptedSignal = sig
}

private func installRollbackSignalHandlers() {
    gInterruptedSignal = 0
    var sa = sigaction()
    sa.__sigaction_u.__sa_handler = handleInterruptSignal
    sigemptyset(&sa.sa_mask)
    sa.sa_flags = 0  // Omit SA_RESTART so poll() wakes immediately on EINTR
    sigaction(SIGINT, &sa, nil)
    sigaction(SIGTERM, &sa, nil)
    sigaction(SIGHUP, &sa, nil)
}

private func restoreDefaultSignalHandlers() {
    signal(SIGINT, SIG_DFL)
    signal(SIGTERM, SIG_DFL)
    signal(SIGHUP, SIG_DFL)
}

// MARK: - Commands

private func cmdList(bridge: CGSBridge?) {
    let displays = getOnlineDisplays()
    if displays.isEmpty {
        fputs("[FAIL] No online displays found.\n", stderr)
        exit(1)
    }
    for id in displays {
        let builtin = CGDisplayIsBuiltin(id) != 0
        let active = CGDisplayIsActive(id) != 0
        let mirror = CGDisplayIsInMirrorSet(id) != 0
        var modeDesc = "unknown"
        if let mode = CGDisplayCopyDisplayMode(id) {
            let w = mode.width
            let h = mode.height
            let pw = mode.pixelWidth
            let ph = mode.pixelHeight
            let hz = mode.refreshRate
            let hidpi = (pw == w * 2 && ph == h * 2) ? "2x" : "1x"
            modeDesc = "\(w)x\(h) (px \(pw)x\(ph), \(hidpi), \(String(format: "%.1f", hz))Hz)"
        }
        print("display=\(id) builtin=\(builtin) active=\(active) mirror=\(mirror) mode=\(modeDesc)")
        if let b = bridge, active {
            let hidpiModes = enumerateCGSModes(bridge: b, displayID: id).filter { $0.isUsable && $0.isHiDPI }
            print("  cgs_hidpi_modes_count=\(hidpiModes.count)")
        }
    }
}

private func cmdSetHiDPI(bridge: CGSBridge, targetW: UInt32, targetH: UInt32, timeoutSec: Int) {
    guard let panel = findBuiltinDisplay() else {
        fputs("[FAIL] Built-in display not found.\n", stderr)
        exit(1)
    }
    guard CGDisplayIsActive(panel) != 0 else {
        fputs("[FAIL] Built-in display is offline; run restore-internal first.\n", stderr)
        exit(1)
    }
    guard CGDisplayIsInMirrorSet(panel) == 0 else {
        fputs("[FAIL] Built-in display is in mirror set; disable mirroring first.\n", stderr)
        exit(1)
    }
    guard let currentCGMode = CGDisplayCopyDisplayMode(panel) else {
        fputs("[FAIL] Unable to read current display mode.\n", stderr)
        exit(1)
    }
    var origModeID: Int32 = -1
    guard bridge.getCurrentMode(panel, &origModeID) == 0 else {
        fputs("[FAIL] Unable to record original CGS mode ID.\n", stderr)
        exit(1)
    }
    let currentHz = currentCGMode.refreshRate
    let modes = enumerateCGSModes(bridge: bridge, displayID: panel)
    guard let target = modes.first(where: {
        $0.isUsable && $0.isHiDPI && $0.width == targetW && $0.height == targetH &&
        (currentHz <= 0 || abs(Double($0.refreshHz) - currentHz) < 0.2)
    }) else {
        fputs("[FAIL] No matching same-Hz HiDPI mode for \(targetW)x\(targetH) @ \(currentHz)Hz.\n", stderr)
        exit(1)
    }

    print("[INFO] Switching display \(panel) from mode \(origModeID) to \(target.modeID) (\(targetW)x\(targetH) @ 2x)...")
    installRollbackSignalHandlers()
    guard applyModeTransaction(bridge: bridge, displayID: panel, modeID: target.modeID, scope: .forSession) else {
        restoreDefaultSignalHandlers()
        fputs("[FAIL] Failed to apply target HiDPI mode.\n", stderr)
        exit(1)
    }

    // 15-second confirmation guardrail (auto-rollback on timeout, EOF, or SIGINT/SIGTERM/SIGHUP)
    print("[CONFIRM] Type 'yes' within \(timeoutSec)s to keep \(targetW)x\(targetH), otherwise auto-rollback:")
    fflush(stdout)

    var confirmed = false
    let fd = STDIN_FILENO
    var pfd = pollfd(fd: fd, events: Int16(POLLIN), revents: 0)
    let ready = poll(&pfd, 1, Int32(timeoutSec * 1000))
    if gInterruptedSignal == 0, ready > 0, (pfd.revents & Int16(POLLIN)) != 0, let line = readLine() {
        let trimmed = line.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
        if gInterruptedSignal == 0 && (trimmed == "yes" || trimmed == "y") {
            confirmed = true
        }
    }

    let sig = gInterruptedSignal
    restoreDefaultSignalHandlers()

    if confirmed && sig == 0 {
        _ = applyModeTransaction(bridge: bridge, displayID: panel, modeID: target.modeID, scope: .permanently)
        print("[PASS] Confirmed and persisted \(targetW)x\(targetH) HiDPI mode.")
        exit(0)
    } else {
        if sig != 0 {
            print("\n[ROLLBACK] Interrupted by signal \(sig). Restoring mode \(origModeID)...")
        } else {
            print("[ROLLBACK] Not confirmed within \(timeoutSec)s. Restoring mode \(origModeID)...")
        }
        if applyModeTransaction(bridge: bridge, displayID: panel, modeID: origModeID, scope: .forSession) {
            print("[PASS] Rolled back to original mode \(origModeID).")
            exit(sig != 0 ? 128 + sig : 2)
        } else {
            fputs("[FAIL] Rollback failed for mode \(origModeID)!\n", stderr)
            exit(3)
        }
    }
}

private func cmdRestoreInternal(bridge: CGSBridge) {
    guard let panel = findBuiltinDisplay() else {
        fputs("[FAIL] Built-in display not found in online display list.\n", stderr)
        exit(1)
    }

    // Stage 1: Bring offline internal panel online in its own transaction (avoids WindowServer 1001)
    if CGDisplayIsActive(panel) == 0 {
        print("[INFO] Stage 1: Enabling offline internal panel \(panel)...")
        var cfg1: CGDisplayConfigRef?
        guard CGBeginDisplayConfiguration(&cfg1) == .success, let config1 = cfg1 else {
            fputs("[FAIL] Stage 1 CGBeginDisplayConfiguration failed.\n", stderr)
            exit(1)
        }
        if bridge.configureEnabled(config1, panel, true) != 0 {
            CGCancelDisplayConfiguration(config1)
            fputs("[FAIL] Stage 1 CGSConfigureDisplayEnabled failed.\n", stderr)
            exit(1)
        }
        guard CGCompleteDisplayConfiguration(config1, .forSession) == .success else {
            fputs("[FAIL] Stage 1 CGCompleteDisplayConfiguration failed.\n", stderr)
            exit(1)
        }

        // Poll up to 3.0s (30 x 100ms) for WindowServer activation
        var active = false
        for _ in 0..<30 {
            if CGDisplayIsActive(panel) != 0 {
                active = true
                break
            }
            usleep(100_000)
        }
        guard active else {
            fputs("[FAIL] Internal panel did not become active within 3.0s.\n", stderr)
            exit(1)
        }
        print("[PASS] Stage 1 complete: internal panel is active.")
    }

    // Stage 2: Place internal panel at origin (0, 0) in a separate transaction
    print("[INFO] Stage 2: Restoring internal panel origin to (0, 0)...")
    var cfg2: CGDisplayConfigRef?
    guard CGBeginDisplayConfiguration(&cfg2) == .success, let config2 = cfg2 else {
        fputs("[FAIL] Stage 2 CGBeginDisplayConfiguration failed.\n", stderr)
        exit(1)
    }
    if CGConfigureDisplayOrigin(config2, panel, 0, 0) != .success {
        CGCancelDisplayConfiguration(config2)
        fputs("[FAIL] Stage 2 CGConfigureDisplayOrigin failed.\n", stderr)
        exit(1)
    }
    guard CGCompleteDisplayConfiguration(config2, .forSession) == .success else {
        fputs("[FAIL] Stage 2 CGCompleteDisplayConfiguration failed.\n", stderr)
        exit(1)
    }
    print("[PASS] Two-stage internal display recovery complete.")
}

// MARK: - Main Entry

let args = CommandLine.arguments
let bridge = CGSBridge.load()

if args.count < 2 {
    print("Usage: tb375fc-display-helper <list | set-hidpi <w> <h> [--timeout 15] | restore-internal>")
    exit(0)
}

switch args[1] {
case "list":
    cmdList(bridge: bridge)
case "set-hidpi":
    guard let b = bridge else {
        fputs("[FAIL] SkyLight/CGS private symbols unavailable.\n", stderr)
        exit(1)
    }
    guard args.count >= 4, let w = UInt32(args[2]), let h = UInt32(args[3]) else {
        fputs("Usage: tb375fc-display-helper set-hidpi <width> <height> [--timeout 15]\n", stderr)
        exit(2)
    }
    var timeoutSec = 15
    if args.count >= 6 && args[4] == "--timeout", let t = Int(args[5]), t > 0 {
        timeoutSec = t
    }
    cmdSetHiDPI(bridge: b, targetW: w, targetH: h, timeoutSec: timeoutSec)
case "restore-internal":
    guard let b = bridge else {
        fputs("[FAIL] SkyLight/CGS private symbols unavailable.\n", stderr)
        exit(1)
    }
    cmdRestoreInternal(bridge: b)
default:
    fputs("[FAIL] Unknown subcommand: \(args[1])\n", stderr)
    exit(2)
}
