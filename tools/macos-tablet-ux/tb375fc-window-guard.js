#!/usr/bin/osascript -l JavaScript
// tb375fc-window-guard.js
// Native macOS 27.3 (arm64) top-left window close safety guard for Lenovo TB375FC.
//
// Build on macOS (zero Xcode):
//   osacompile -l JavaScript -o TB375FC-WindowGuard.app tb375fc-window-guard.js
//
// Capabilities:
//   - Frontmost PID + AXFocusedWindow verification (CFEqual + AXStandardWindow + non-modal/non-minimized)
//   - Fullscreen disabled close button fix: AXFullScreen=false -> wait 0.65s -> re-verify same window -> AXPress
//   - Steam main window (com.valvesoftware.steam.helper) custom traffic-light synthetic click (keeps background alive)
//   - QQ 7.0.6 login window (320x460 exact match) -> AXMinimized=true instead of AXPress to prevent crash
//   - Strict TCC error classification (-25211/-1743) vs transient window rebuild errors (-25204/-25202)
//     (never misreports transient rebuild errors as missing permissions; never double-presses AXPress)

'use strict';

ObjC.import('Cocoa');
ObjC.import('Foundation');
ObjC.import('CoreGraphics');
ObjC.import('ApplicationServices');
ObjC.import('stdlib');

// Bind Accessibility & CoreGraphics C functions not covered by default BridgeSupport
// (CGEventCreateMouseEvent, CGEventSetIntegerValueField, CGEventPost use native CoreGraphics BridgeSupport)
(function bindNativeAPIs() {
  const bindings = [
    ['AXIsProcessTrusted', ['bool', []]],
    ['AXUIElementCreateApplication', ['id', ['int']]],
    ['AXUIElementCreateSystemWide', ['id', []]],
    ['AXUIElementSetMessagingTimeout', ['int', ['id', 'float']]],
    ['AXUIElementCopyAttributeValue', ['int', ['id', 'id', 'id *']]],
    ['AXUIElementIsAttributeSettable', ['int', ['id', 'id', 'bool *']]],
    ['AXUIElementSetAttributeValue', ['int', ['id', 'id', 'id']]],
    ['AXUIElementPerformAction', ['int', ['id', 'id']]],
    ['AXUIElementCopyElementAtPosition', ['int', ['id', 'float', 'float', 'id *']]],
    ['CFEqual', ['bool', ['id', 'id']]],
    ['CGSessionCopyCurrentDictionary', ['id', []]],
  ];
  bindings.forEach(function (entry) {
    try {
      ObjC.bindFunction(entry[0], entry[1]);
    } catch (e) {}
  });
})();

const ERR = {
  OK: 0,
  AX_INVALID_UI_ELEMENT: -25202,
  AX_CANNOT_COMPLETE: -25204,
  AX_API_DISABLED: -25211,
  AX_ATTRIBUTE_UNSUPPORTED: -25212,
  AE_EVENT_NOT_PERMITTED: -1743,
};

const GUARD_CFG = {
  AX_TIMEOUT_SEC: 0.18,
  FULLSCREEN_EXIT_WAIT_SEC: 0.65,
  STEAM_OVERLAY_SETTLE_SEC: 0.15,
  POST_CLOSE_VERIFY_SEC: 0.45,
  STEAM_BUNDLE_ID: 'com.valvesoftware.steam.helper',
  STEAM_MIN_WIDTH: 800,
  STEAM_MIN_HEIGHT: 450,
  STEAM_CLOSE_OFFSET_X: 18,
  STEAM_CLOSE_OFFSET_Y: 16,
  QQ_BUNDLE_ID: 'com.tencent.qq',
  QQ_LOGIN_VERSION: '7.0.6',
  QQ_LOGIN_WIDTH: 320,
  QQ_LOGIN_HEIGHT: 460,
  // CoreGraphics event constants
  kCGEventLeftMouseDown: 1,
  kCGEventLeftMouseUp: 2,
  kCGMouseButtonLeft: 0,
  kCGMouseEventClickState: 1,
  kCGHIDEventTap: 0,
};

// ---------------------------------------------------------------------------
// Error Classification (Strict TCC vs Transient Rebuild Separation)
// ---------------------------------------------------------------------------

function classifyErrorCode(code) {
  if (code === ERR.OK) {
    return { kind: 'ok', isTccError: false, isTransient: false, message: 'ok' };
  }
  if (code === ERR.AX_API_DISABLED) {
    return {
      kind: 'tcc_accessibility_denied',
      isTccError: true,
      isTransient: false,
      message: 'Accessibility permission denied (-25211); grant access in Privacy & Security > Accessibility',
    };
  }
  if (code === ERR.AE_EVENT_NOT_PERMITTED) {
    return {
      kind: 'tcc_automation_denied',
      isTccError: true,
      isTransient: false,
      message: 'Automation permission denied (-1743); grant access in Privacy & Security > Automation',
    };
  }
  if (code === ERR.AX_CANNOT_COMPLETE || code === ERR.AX_INVALID_UI_ELEMENT) {
    return {
      kind: 'transient_window_rebuild',
      isTccError: false,
      isTransient: true,
      message: 'Transient window tree / IPC error (' + code + '); do NOT report as missing TCC permission',
    };
  }
  if (code === ERR.AX_ATTRIBUTE_UNSUPPORTED) {
    return {
      kind: 'attribute_unsupported',
      isTccError: false,
      isTransient: false,
      message: 'AX attribute unsupported (-25212)',
    };
  }
  return {
    kind: 'other_ax_error',
    isTccError: false,
    isTransient: false,
    message: 'AX error code ' + code,
  };
}

// ---------------------------------------------------------------------------
// Session / App / AX Helpers
// ---------------------------------------------------------------------------

function isObjCNil(v) {
  return !v || (typeof v.isNil === 'function' && v.isNil());
}

function isSessionLocked() {
  try {
    const dict = $.CGSessionCopyCurrentDictionary();
    if (isObjCNil(dict)) return false;
    const obj = ObjC.deepUnwrap(dict);
    if (!obj) return false;
    return (
      obj.CGSSessionScreenIsLocked === true ||
      obj.CGSSessionScreenIsLocked === 1 ||
      obj.kCGSSessionOnConsoleKey === false ||
      obj.kCGSSessionOnConsoleKey === 0
    );
  } catch (e) {
    return false;
  }
}

function getFrontmostAppInfo() {
  const app = $.NSWorkspace.sharedWorkspace.frontmostApplication;
  if (isObjCNil(app)) {
    return null;
  }
  const rawBundleId = app.bundleIdentifier;
  const bundleId = !isObjCNil(rawBundleId) ? ObjC.unwrap(rawBundleId) : '';
  let shortVersion = '';
  try {
    if (!isObjCNil(app.bundleURL)) {
      const bundle = $.NSBundle.bundleWithURL(app.bundleURL);
      if (!isObjCNil(bundle)) {
        const ver = bundle.objectForInfoDictionaryKey('CFBundleShortVersionString');
        if (!isObjCNil(ver)) {
          shortVersion = ObjC.unwrap(ver);
        }
      }
    }
  } catch (e) {}

  return {
    nsApp: app,
    pid: app.processIdentifier,
    bundleId: bundleId,
    shortVersion: shortVersion,
    activationPolicy: app.activationPolicy,
    terminated: app.isTerminated,
  };
}

function axCopyAttr(elem, attrName) {
  const outRef = Ref();
  const code = $.AXUIElementCopyAttributeValue(elem, $(attrName), outRef);
  if (code !== ERR.OK || isObjCNil(outRef[0])) {
    return { code: code, value: null };
  }
  return { code: ERR.OK, value: outRef[0] };
}

function axBoolAttr(elem, attrName, fallback) {
  const res = axCopyAttr(elem, attrName);
  if (res.code !== ERR.OK || !res.value) {
    return { code: res.code, value: fallback };
  }
  try {
    return { code: ERR.OK, value: Boolean(ObjC.unwrap(res.value)) };
  } catch (e) {
    return { code: ERR.OK, value: fallback };
  }
}

function axStringAttr(elem, attrName) {
  const res = axCopyAttr(elem, attrName);
  if (res.code !== ERR.OK || !res.value) {
    return { code: res.code, value: '' };
  }
  try {
    return { code: ERR.OK, value: String(ObjC.unwrap(res.value)) };
  } catch (e) {
    return { code: ERR.OK, value: '' };
  }
}

function axIsSettable(elem, attrName) {
  const ref = Ref();
  const code = $.AXUIElementIsAttributeSettable(elem, $(attrName), ref);
  return code === ERR.OK && Boolean(ref[0]);
}

function axGetWindowFrame(winElem) {
  const posRes = axCopyAttr(winElem, 'AXPosition');
  const sizeRes = axCopyAttr(winElem, 'AXSize');
  if (posRes.code !== ERR.OK || sizeRes.code !== ERR.OK || !posRes.value || !sizeRes.value) {
    return null;
  }
  try {
    // Parse AXValue description fallback (arm64-safe without unsafe struct pointer assumptions)
    const posDesc = ObjC.unwrap(posRes.value.description);
    const sizeDesc = ObjC.unwrap(sizeRes.value.description);
    const pm = /x:([-\d.]+)\s+y:([-\d.]+)/.exec(posDesc);
    const sm = /w:([-\d.]+)\s+h:([-\d.]+)/.exec(sizeDesc);
    if (!pm || !sm) {
      return null;
    }
    return {
      x: parseFloat(pm[1]),
      y: parseFloat(pm[2]),
      width: parseFloat(sm[1]),
      height: parseFloat(sm[2]),
    };
  } catch (e) {
    return null;
  }
}

function isSameElement(elemA, elemB) {
  if (isObjCNil(elemA) || isObjCNil(elemB)) return false;
  try {
    return Boolean($.CFEqual(elemA, elemB));
  } catch (e) {
    return false;
  }
}

function verifyTargetWindow(capturedPid, capturedWin) {
  if (isSessionLocked()) {
    return { ok: false, reason: 'session_locked' };
  }
  const front = getFrontmostAppInfo();
  if (!front || front.pid !== capturedPid) {
    return { ok: false, reason: 'frontmost_pid_changed' };
  }

  const appElem = $.AXUIElementCreateApplication(capturedPid);
  $.AXUIElementSetMessagingTimeout(appElem, GUARD_CFG.AX_TIMEOUT_SEC);

  const focusedRes = axCopyAttr(appElem, 'AXFocusedWindow');
  if (focusedRes.code !== ERR.OK || !focusedRes.value) {
    return { ok: false, reason: 'focused_window_unavailable', axCode: focusedRes.code };
  }

  const currentWin = focusedRes.value;
  if (capturedWin && !isSameElement(currentWin, capturedWin)) {
    return { ok: false, reason: 'window_changed' };
  }

  const subrole = axStringAttr(currentWin, 'AXSubrole').value;
  if (subrole && subrole !== 'AXStandardWindow') {
    return { ok: false, reason: 'not_standard_window', subrole: subrole };
  }

  if (axBoolAttr(currentWin, 'AXMinimized', false).value) {
    return { ok: false, reason: 'already_minimized' };
  }
  if (axBoolAttr(currentWin, 'AXModal', false).value) {
    return { ok: false, reason: 'modal_window' };
  }

  return {
    ok: true,
    front: front,
    appElem: appElem,
    winElem: currentWin,
  };
}

function windowStillExistsInApp(appElem, targetWin) {
  const winsRes = axCopyAttr(appElem, 'AXWindows');
  if (winsRes.code !== ERR.OK || !winsRes.value) {
    return false;
  }
  try {
    const count = winsRes.value.count;
    for (let i = 0; i < count; i++) {
      if (isSameElement(winsRes.value.objectAtIndex(i), targetWin)) {
        return true;
      }
    }
  } catch (e) {}
  return false;
}

// ---------------------------------------------------------------------------
// Special-Case App Handlers: QQ 7.0.6 Login & Steam Main Window
// ---------------------------------------------------------------------------

function isQQ706LoginWindow(front, winElem) {
  if (front.bundleId !== GUARD_CFG.QQ_BUNDLE_ID) return false;
  if (front.shortVersion !== GUARD_CFG.QQ_LOGIN_VERSION) return false;
  if (axBoolAttr(winElem, 'AXFullScreen', false).value) return false;
  if (axBoolAttr(winElem, 'AXModal', false).value) return false;
  if (!axBoolAttr(winElem, 'AXMain', false).value) return false;
  if (axStringAttr(winElem, 'AXTitle').value !== 'QQ') return false;

  const frame = axGetWindowFrame(winElem);
  if (!frame) return false;
  return (
    Math.round(frame.width) === GUARD_CFG.QQ_LOGIN_WIDTH &&
    Math.round(frame.height) === GUARD_CFG.QQ_LOGIN_HEIGHT
  );
}

function tryCloseSteamMainWindow(capturedPid, capturedWin) {
  // Wait 0.15s so any top-left overlay bar exits the hit-test tree
  $.NSThread.sleepForTimeInterval(GUARD_CFG.STEAM_OVERLAY_SETTLE_SEC);

  const check = verifyTargetWindow(capturedPid, capturedWin);
  if (!check.ok) {
    return { status: 'aborted', reason: check.reason };
  }
  const winElem = check.winElem;
  if (check.front.bundleId !== GUARD_CFG.STEAM_BUNDLE_ID) {
    return { status: 'aborted', reason: 'not_steam_helper' };
  }
  if (axStringAttr(winElem, 'AXTitle').value !== 'Steam') {
    return { status: 'aborted', reason: 'steam_title_mismatch' };
  }
  if (!axBoolAttr(winElem, 'AXMain', false).value) {
    return { status: 'aborted', reason: 'steam_not_main' };
  }
  if (axBoolAttr(winElem, 'AXFullScreen', false).value || axBoolAttr(winElem, 'AXModal', false).value) {
    return { status: 'aborted', reason: 'steam_invalid_state' };
  }

  const frame = axGetWindowFrame(winElem);
  if (!frame || frame.width < GUARD_CFG.STEAM_MIN_WIDTH || frame.height < GUARD_CFG.STEAM_MIN_HEIGHT) {
    return { status: 'aborted', reason: 'steam_popup_excluded' };
  }

  const clickX = frame.x + GUARD_CFG.STEAM_CLOSE_OFFSET_X;
  const clickY = frame.y + GUARD_CFG.STEAM_CLOSE_OFFSET_Y;

  // Anti-occlusion hit-test verification at (clickX, clickY)
  const sysWide = $.AXUIElementCreateSystemWide();
  $.AXUIElementSetMessagingTimeout(sysWide, GUARD_CFG.AX_TIMEOUT_SEC);
  const hitRef = Ref();
  const hitCode = $.AXUIElementCopyElementAtPosition(sysWide, clickX, clickY, hitRef);
  if (hitCode !== ERR.OK || isObjCNil(hitRef[0])) {
    return { status: 'aborted', reason: 'steam_hittest_failed', axCode: hitCode };
  }

  const hitWinRes = axCopyAttr(hitRef[0], 'AXWindow');
  const hitMatches =
    isSameElement(hitRef[0], winElem) ||
    (hitWinRes.code === ERR.OK && hitWinRes.value && isSameElement(hitWinRes.value, winElem));
  if (!hitMatches) {
    return { status: 'aborted', reason: 'steam_occluded_by_other_window' };
  }

  // Re-verify geometry did not drift right before posting synthetic click
  const frameNow = axGetWindowFrame(winElem);
  if (
    !frameNow ||
    Math.abs(frameNow.x - frame.x) > 1 ||
    Math.abs(frameNow.y - frame.y) > 1
  ) {
    return { status: 'aborted', reason: 'steam_geometry_drifted' };
  }

  // Synthesize left click (clickState = 1) on Steam custom red close dot
  const pt = $.CGPointMake(clickX, clickY);
  const downEv = $.CGEventCreateMouseEvent(
    null,
    GUARD_CFG.kCGEventLeftMouseDown,
    pt,
    GUARD_CFG.kCGMouseButtonLeft
  );
  $.CGEventSetIntegerValueField(downEv, GUARD_CFG.kCGMouseEventClickState, 1);
  const upEv = $.CGEventCreateMouseEvent(
    null,
    GUARD_CFG.kCGEventLeftMouseUp,
    pt,
    GUARD_CFG.kCGMouseButtonLeft
  );
  $.CGEventSetIntegerValueField(upEv, GUARD_CFG.kCGMouseEventClickState, 1);

  $.CGEventPost(GUARD_CFG.kCGHIDEventTap, downEv);
  $.CGEventPost(GUARD_CFG.kCGHIDEventTap, upEv);

  // Post-click verification after 0.45s
  $.NSThread.sleepForTimeInterval(GUARD_CFG.POST_CLOSE_VERIFY_SEC);
  const stillAlive = windowStillExistsInApp(check.appElem, winElem);
  return {
    status: stillAlive ? 'still_open' : 'closed_keep_background',
    app: 'steam',
  };
}

// ---------------------------------------------------------------------------
// Core Safe Close Chain
// ---------------------------------------------------------------------------

function executeSafeCloseFrontmost() {
  if (!$.AXIsProcessTrusted()) {
    return {
      status: 'error',
      classification: classifyErrorCode(ERR.AX_API_DISABLED),
    };
  }

  const front = getFrontmostAppInfo();
  if (!front) {
    return { status: 'aborted', reason: 'no_frontmost_app' };
  }

  const initial = verifyTargetWindow(front.pid, null);
  if (!initial.ok) {
    return {
      status: 'aborted',
      reason: initial.reason,
      classification: initial.axCode !== undefined ? classifyErrorCode(initial.axCode) : null,
    };
  }

  const capturedPid = front.pid;
  const capturedWin = initial.winElem;

  // Special case 1: QQ 7.0.6 login window -> AXMinimized=true (prevents crash)
  if (isQQ706LoginWindow(initial.front, capturedWin)) {
    const minCode = $.AXUIElementSetAttributeValue(capturedWin, $('AXMinimized'), $(true));
    if (minCode === ERR.OK) {
      return { status: 'minimized_qq_login', bundleId: initial.front.bundleId };
    }
    return {
      status: 'error',
      reason: 'qq_minimize_failed',
      classification: classifyErrorCode(minCode),
    };
  }

  // Inspect AXFullScreen and AXCloseButton
  const isFullScreen = axBoolAttr(capturedWin, 'AXFullScreen', false).value;
  const closeBtnRes = axCopyAttr(capturedWin, 'AXCloseButton');

  // Special case 2: Steam main window (custom traffic lights -> -25212 on AXCloseButton)
  if (
    closeBtnRes.code === ERR.AX_ATTRIBUTE_UNSUPPORTED &&
    !isFullScreen &&
    initial.front.bundleId === GUARD_CFG.STEAM_BUNDLE_ID
  ) {
    return tryCloseSteamMainWindow(capturedPid, capturedWin);
  }

  if (closeBtnRes.code !== ERR.OK || !closeBtnRes.value) {
    return {
      status: 'error',
      reason: 'close_button_unavailable',
      classification: classifyErrorCode(closeBtnRes.code),
    };
  }

  let closeBtn = closeBtnRes.value;
  const closeEnabled = axBoolAttr(closeBtn, 'AXEnabled', true).value;

  // Fullscreen disabled close button sequence:
  // AXFullScreen=false -> wait 0.65s -> re-verify same PID & same window -> AXPress
  if (!closeEnabled && isFullScreen) {
    if (!axIsSettable(capturedWin, 'AXFullScreen')) {
      return { status: 'aborted', reason: 'fullscreen_not_settable' };
    }
    const exitCode = $.AXUIElementSetAttributeValue(capturedWin, $('AXFullScreen'), $(false));
    if (exitCode !== ERR.OK) {
      return {
        status: 'error',
        reason: 'fullscreen_exit_failed',
        classification: classifyErrorCode(exitCode),
      };
    }

    $.NSThread.sleepForTimeInterval(GUARD_CFG.FULLSCREEN_EXIT_WAIT_SEC);

    // Secondary verification (closeAfterFull): must still be exact same PID and window
    const recheck = verifyTargetWindow(capturedPid, capturedWin);
    if (!recheck.ok) {
      return {
        status: 'aborted_after_fullscreen_exit',
        reason: recheck.reason,
        classification: recheck.axCode !== undefined ? classifyErrorCode(recheck.axCode) : null,
      };
    }
    if (axBoolAttr(recheck.winElem, 'AXFullScreen', true).value) {
      return { status: 'aborted_after_fullscreen_exit', reason: 'still_fullscreen' };
    }
    const reCloseRes = axCopyAttr(recheck.winElem, 'AXCloseButton');
    if (reCloseRes.code !== ERR.OK || !reCloseRes.value) {
      return {
        status: 'aborted_after_fullscreen_exit',
        reason: 'close_button_missing_after_exit',
        classification: classifyErrorCode(reCloseRes.code),
      };
    }
    if (!axBoolAttr(reCloseRes.value, 'AXEnabled', false).value) {
      return { status: 'aborted_after_fullscreen_exit', reason: 'close_button_still_disabled' };
    }
    closeBtn = reCloseRes.value;
  } else if (!closeEnabled) {
    return { status: 'aborted', reason: 'close_button_disabled' };
  }

  // Execute AXPress ONCE (never retry on -25204 / -25202!)
  const pressCode = $.AXUIElementPerformAction(closeBtn, $('AXPress'));
  if (pressCode === ERR.OK) {
    return { status: 'closed', pid: capturedPid, bundleId: initial.front.bundleId };
  }

  const cls = classifyErrorCode(pressCode);
  if (cls.isTransient) {
    // Iron rule: DO NOT retry AXPress on -25204 / -25202!
    // Check if app terminated; if not, wait 0.45s and inspect AXWindows via CFEqual.
    const appNow = $.NSRunningApplication.runningApplicationWithProcessIdentifier(capturedPid);
    if (isObjCNil(appNow) || appNow.isTerminated) {
      return { status: 'closed_app_terminated', pid: capturedPid, classification: cls };
    }
    $.NSThread.sleepForTimeInterval(GUARD_CFG.POST_CLOSE_VERIFY_SEC);
    const stillAlive = windowStillExistsInApp(initial.appElem, capturedWin);
    return {
      status: stillAlive ? 'still_open_check_dialog' : 'closed_after_transient_ipc',
      pid: capturedPid,
      classification: cls,
    };
  }

  return {
    status: 'error',
    pid: capturedPid,
    classification: cls,
  };
}

// ---------------------------------------------------------------------------
// Entry Point (supports CLI args or direct app invocation)
// ---------------------------------------------------------------------------

function resolveArgs(argv) {
  if (Array.isArray(argv) && argv.length > 0) {
    return argv;
  }
  const procArgs = [];
  try {
    const nsArgs = $.NSProcessInfo.processInfo.arguments;
    if (!isObjCNil(nsArgs)) {
      const count = nsArgs.count;
      for (let i = 1; i < count; i++) {
        const arg = String(ObjC.unwrap(nsArgs.objectAtIndex(i)));
        if (arg.indexOf('-psn_') === 0) continue;
        procArgs.push(arg);
      }
    }
  } catch (e) {}
  return procArgs;
}

function run(argv) {
  const args = resolveArgs(argv);
  if (args.length > 0 && args[0] === '--classify-error' && args.length >= 2) {
    const code = parseInt(args[1], 10);
    return JSON.stringify(classifyErrorCode(code));
  }
  if (args.length > 0 && args[0] === '--status') {
    const front = getFrontmostAppInfo();
    return JSON.stringify({
      axTrusted: Boolean($.AXIsProcessTrusted()),
      locked: isSessionLocked(),
      frontmost: front
        ? { pid: front.pid, bundleId: front.bundleId, shortVersion: front.shortVersion }
        : null,
    });
  }
  const result = executeSafeCloseFrontmost();
  return JSON.stringify(result);
}
