#!/usr/bin/osascript -l JavaScript
// tb375fc-gestures-daemon.js
// Native macOS 27.3 (arm64) tablet bottom-edge gesture daemon for Lenovo TB375FC
// (12.7" 2944x1840 120Hz, 8GB RAM).
//
// Build on macOS (zero Xcode):
//   osacompile -l JavaScript -s -o TB375FC-Gestures.app tb375fc-gestures-daemon.js
//
// Design highlights:
//   - Non-activating transparent NSPanel (alpha=0.02 hit-test surface, no global CGEventTap)
//   - 9-gesture state machine (tap, double_tap, long_press, up, hold, switcher, down, left, right)
//   - Dynamic H/3 threshold, 8pt jitter deadzone with threshold-crossing re-timing (0.28s)
//   - Immediate lock on switcher trigger (CONSUMED_LOCKED) to prevent mouseUp re-entry
//   - Upward retreat cancellation & lock-screen swipe-up-only keyboard gating
//   - 8GB RAM friendly: single resident accessory process, event-driven, zero high-frequency polling

'use strict';

ObjC.import('Cocoa');
ObjC.import('Foundation');
ObjC.import('CoreGraphics');
ObjC.import('stdlib');

// Bind CoreGraphics C functions needed for window level & session lock state
(function bindCGFunctions() {
  try {
    ObjC.bindFunction('CGWindowLevelForKey', ['int', ['int']]);
  } catch (e) {}
  try {
    ObjC.bindFunction('CGSessionCopyCurrentDictionary', ['id', []]);
  } catch (e) {}
})();

// Constants aligned with TB375FC macOS 27.3 UX specification
const CONSTANTS = {
  // Window / Panel geometry
  BAR_WIDTH_RATIO: 0.36,
  BAR_MIN_WIDTH: 300,
  BAR_MAX_WIDTH: 520,
  BAR_HEIGHT: 28,
  PILL_WIDTH: 148,
  PILL_HEIGHT: 5,
  PILL_IDLE_FADE_SEC: 2.5,
  PANEL_HITTEST_ALPHA: 0.02,

  // NSWindow / NSPanel constants
  NSWindowStyleMaskBorderless: 0,
  NSWindowStyleMaskNonactivatingPanel: 128,
  NSWindowCollectionBehaviorCanJoinAllSpaces: 1,
  NSWindowCollectionBehaviorStationary: 64,
  NSWindowCollectionBehaviorFullScreenAuxiliary: 256,
  kCGAssistiveTechHighWindowLevelKey: 20,

  // State machine timing (seconds)
  TAP_MAX_DURATION: 0.45,
  DOUBLE_TAP_WINDOW: 0.30,
  LONG_PRESS_DURATION: 0.65,
  PAUSE_HOLD_DURATION: 0.28,

  // State machine geometry (points)
  TAP_MAX_DELTA: 9,
  MOVED_LATCH_DELTA: 12,
  DOUBLE_TAP_MAX_DX: 42,
  DOUBLE_TAP_MAX_DY: 24,
  LONG_PRESS_MAX_DELTA: 12,
  UP_MIN_DY: 26,
  DOWN_MIN_DY: 18,
  HORIZ_MIN_DX: 52,
  DEADZONE_PT: 8,
  RETREAT_MIN_DROP: 22,
  RETREAT_DROP_RATIO: 0.30,
  LOCKSCREEN_UP_MIN_DY: 46,

  // Config path
  CONFIG_DIR_REL: 'Library/Application Support/TB375FC-Desktop',
  CONFIG_FILE: 'gestures-config.json',
};

const DEFAULT_ACTIONS = {
  tap: 'shelf',
  double_tap: 'keyboard',
  long_press: 'stage',
  up: 'desktop',
  hold: 'shelf',
  switcher: 'switcher',
  down: 'dismiss',
  left: 'next',
  right: 'previous',
};

const STATES = {
  IDLE: 'IDLE',
  PENDING_TAP: 'PENDING_TAP',
  TRACKING: 'TRACKING',
  PAUSE_ARMED: 'PAUSE_ARMED',
  PAUSE_HINT: 'PAUSE_HINT',
  CONSUMED_LOCKED: 'CONSUMED_LOCKED',
};

// ---------------------------------------------------------------------------
// Utility helpers: Session Lock Check & Atomic Config I/O
// ---------------------------------------------------------------------------

function isSessionLocked() {
  try {
    const dict = $.CGSessionCopyCurrentDictionary();
    if (!dict || dict.isNil()) {
      return false;
    }
    const obj = ObjC.deepUnwrap(dict);
    if (!obj) {
      return false;
    }
    if (obj.CGSSessionScreenIsLocked === true || obj.CGSSessionScreenIsLocked === 1) {
      return true;
    }
    if (obj.kCGSSessionOnConsoleKey === false || obj.kCGSSessionOnConsoleKey === 0) {
      return true;
    }
    if (obj.kCGSessionLoginDoneKey === false || obj.kCGSessionLoginDoneKey === 0) {
      return true;
    }
    return false;
  } catch (e) {
    return false;
  }
}

function getConfigPath() {
  const home = ObjC.unwrap($.NSHomeDirectory());
  return home + '/' + CONSTANTS.CONFIG_DIR_REL + '/' + CONSTANTS.CONFIG_FILE;
}

function loadConfigAtomic() {
  const cfg = { actions: Object.assign({}, DEFAULT_ACTIONS), enabled: true };
  try {
    const path = getConfigPath();
    const fm = $.NSFileManager.defaultManager;
    if (!fm.fileExistsAtPath(path)) {
      return cfg;
    }
    const data = $.NSData.dataWithContentsOfFile(path);
    if (!data || data.isNil()) {
      return cfg;
    }
    const str = $.NSString.alloc.initWithDataEncoding(data, $.NSUTF8StringEncoding);
    const parsed = JSON.parse(ObjC.unwrap(str));
    if (parsed && typeof parsed === 'object') {
      if (typeof parsed.enabled === 'boolean') {
        cfg.enabled = parsed.enabled;
      }
      if (parsed.actions && typeof parsed.actions === 'object') {
        Object.keys(DEFAULT_ACTIONS).forEach(function (k) {
          if (typeof parsed.actions[k] === 'string') {
            cfg.actions[k] = parsed.actions[k];
          }
        });
      }
    }
  } catch (e) {
    // Keep defaults on malformed or partial config
  }
  return cfg;
}

function saveConfigAtomic(cfg) {
  try {
    const path = getConfigPath();
    const dir = $(path).stringByDeletingLastPathComponent;
    const fm = $.NSFileManager.defaultManager;
    fm.createDirectoryAtPathWithIntermediateDirectoriesAttributesError(dir, true, null, null);
    const json = JSON.stringify(cfg, null, 2) + '\n';
    const data = $(json).dataUsingEncoding($.NSUTF8StringEncoding);
    data.writeToFileAtomically(path, true);
  } catch (e) {
    // Ignore write failure
  }
}

// ---------------------------------------------------------------------------
// Action Dispatcher (lightweight, zero polling)
// ---------------------------------------------------------------------------

function dispatchAction(gestureId, actionName) {
  if (!actionName || actionName === 'none') {
    return;
  }
  try {
    const se = Application('System Events');
    switch (actionName) {
      case 'switcher':
        // Mission Control (Ctrl + Up Arrow, key code 126)
        se.keyCode(126, { using: ['control down'] });
        break;
      case 'desktop':
        // Show Desktop (F11 / key code 103)
        se.keyCode(103);
        break;
      case 'shelf':
        // Toggle Dock visibility (Option + Command + D)
        se.keystroke('d', { using: ['option down', 'command down'] });
        break;
      case 'keyboard':
        // Toggle Accessibility Keyboard via AssistiveControl / System Events
        toggleFloatingKeyboard();
        break;
      case 'stage':
        // Trigger Window Control / Stage Manager helper
        se.keyCode(125, { using: ['control down'] });
        break;
      case 'dismiss':
        // Escape key to dismiss floating panels / overlays
        se.keyCode(53);
        break;
      case 'next':
        // Switch to next application / space (Ctrl + Right Arrow)
        se.keyCode(124, { using: ['control down'] });
        break;
      case 'previous':
        // Switch to previous application / space (Ctrl + Left Arrow)
        se.keyCode(123, { using: ['control down'] });
        break;
      default:
        break;
    }
  } catch (e) {
    // Never crash daemon on action dispatch errors
  }
}

function toggleFloatingKeyboard() {
  try {
    const task = $.NSTask.alloc.init;
    task.launchPath = '/usr/bin/open';
    task.arguments = $(['-b', 'com.apple.inputmethod.AssistiveControl']);
    task.launch;
  } catch (e) {
    // Fallback ignored if AssistiveControl is unavailable
  }
}

// ---------------------------------------------------------------------------
// Gesture State Machine Controller
// ---------------------------------------------------------------------------

function createGestureEngine(uiCallbacks) {
  const engine = {
    state: STATES.IDLE,
    config: loadConfigAtomic(),
    isSleeping: false,
    configMtime: 0,

    // Active touch session fields
    startX: 0,
    startY: 0,
    startTime: 0,
    startLocked: false,
    screenHeight: 920,
    threshold: 307,
    moved: false,
    peak: 0,
    retreated: false,
    secondTapCandidate: false,

    // Pause anchor (8pt deadzone & threshold re-timing)
    pauseAnchorX: 0,
    pauseAnchorY: 0,
    pauseAnchorArmed: false,
    pauseHintShown: false,

    // Pending tap memory (for double_tap detection)
    lastTapX: 0,
    lastTapY: 0,
    lastTapTime: 0,

    // Active NSRunLoop timers (managed by ObjC helper target)
    pauseTimer: null,
    tapTimer: null,
    longPressTimer: null,
  };

  function nowSec() {
    return $.NSProcessInfo.processInfo.systemUptime;
  }

  function invalidateTimer(refName) {
    if (engine[refName]) {
      engine[refName].invalidate;
      engine[refName] = null;
    }
  }

  function clearTouchTimers() {
    invalidateTimer('pauseTimer');
    invalidateTimer('longPressTimer');
  }

  function scheduleTimer(refName, intervalSec, selectorName, targetObj, includeTrackingMode) {
    invalidateTimer(refName);
    const timer = $.NSTimer.timerWithTimeIntervalTargetSelectorUserInfoRepeats(
      intervalSec,
      targetObj,
      selectorName,
      null,
      false
    );
    const rl = $.NSRunLoop.mainRunLoop;
    rl.addTimerForMode(timer, $.NSDefaultRunLoopMode);
    if (includeTrackingMode) {
      rl.addTimerForMode(timer, $.NSEventTrackingRunLoopMode);
    }
    engine[refName] = timer;
  }

  function maybeReloadConfig() {
    if (engine.isSleeping) return;
    if (engine.state !== STATES.IDLE) return;
    try {
      const path = getConfigPath();
      const attrs = $.NSFileManager.defaultManager.attributesOfItemAtPathError(path, null);
      if (!attrs || attrs.isNil()) return;
      const modDate = attrs.fileModificationDate;
      if (!modDate || modDate.isNil()) return;
      const mtime = modDate.timeIntervalSince1970;
      if (mtime > engine.configMtime) {
        engine.config = loadConfigAtomic();
        engine.configMtime = mtime;
      }
    } catch (e) {}
  }

  function fireGesture(gestureId) {
    if (!engine.config.enabled) return;
    const action = engine.config.actions[gestureId] || DEFAULT_ACTIONS[gestureId];
    if (uiCallbacks && uiCallbacks.onGesture) {
      uiCallbacks.onGesture(gestureId, action);
    }
    dispatchAction(gestureId, action);
  }

  function resetSessionToIdle() {
    clearTouchTimers();
    engine.state = STATES.IDLE;
    engine.moved = false;
    engine.peak = 0;
    engine.retreated = false;
    engine.secondTapCandidate = false;
    engine.pauseAnchorArmed = false;
    engine.pauseHintShown = false;
    if (uiCallbacks && uiCallbacks.onHint) {
      uiCallbacks.onHint('none');
    }
  }

  engine.handleMouseDown = function (x, y, screenH, timerTarget) {
    maybeReloadConfig();
    if (engine.isSleeping || !engine.config.enabled) {
      return;
    }

    const now = nowSec();
    const locked = isSessionLocked();

    // Check if this completes a pending tap -> double_tap candidate
    let isSecond = false;
    if (
      !locked &&
      engine.state === STATES.PENDING_TAP &&
      now - engine.lastTapTime <= CONSTANTS.DOUBLE_TAP_WINDOW &&
      Math.abs(x - engine.lastTapX) <= CONSTANTS.DOUBLE_TAP_MAX_DX &&
      Math.abs(y - engine.lastTapY) <= CONSTANTS.DOUBLE_TAP_MAX_DY
    ) {
      invalidateTimer('tapTimer');
      isSecond = true;
    } else if (engine.state === STATES.PENDING_TAP) {
      invalidateTimer('tapTimer');
    }

    clearTouchTimers();

    engine.state = STATES.TRACKING;
    engine.startX = x;
    engine.startY = y;
    engine.startTime = now;
    engine.startLocked = locked;
    engine.screenHeight = screenH > 0 ? screenH : 920;
    engine.threshold = Math.round(engine.screenHeight / 3);
    engine.moved = false;
    engine.peak = 0;
    engine.retreated = false;
    engine.secondTapCandidate = isSecond;
    engine.pauseAnchorArmed = false;
    engine.pauseHintShown = false;

    if (uiCallbacks && uiCallbacks.onTouchActive) {
      uiCallbacks.onTouchActive(true);
    }

    // Arm long_press timer only when unlocked and not a double-tap second press
    if (!locked && !isSecond && timerTarget) {
      scheduleTimer(
        'longPressTimer',
        CONSTANTS.LONG_PRESS_DURATION,
        'onLongPressTimer:',
        timerTarget,
        true
      );
    }
  };

  engine.handleMouseDragged = function (x, y, timerTarget) {
    if (
      engine.state !== STATES.TRACKING &&
      engine.state !== STATES.PAUSE_ARMED &&
      engine.state !== STATES.PAUSE_HINT
    ) {
      // CONSUMED_LOCKED or IDLE: ignore all drags
      return;
    }

    const dx = x - engine.startX;
    const dy = y - engine.startY;
    const absDx = Math.abs(dx);
    const absDy = Math.abs(dy);

    // Moved latch: once outside 12pt, never allow tap or long_press
    if (!engine.moved && (absDx > CONSTANTS.MOVED_LATCH_DELTA || absDy > CONSTANTS.MOVED_LATCH_DELTA)) {
      engine.moved = true;
      invalidateTimer('longPressTimer');
    }

    // In lock screen, do not run pause/switcher state machine (handled on mouseUp)
    if (engine.startLocked) {
      return;
    }

    const inUpCone = dy >= CONSTANTS.UP_MIN_DY && dy >= 2 * absDx;

    if (inUpCone && dy > engine.peak) {
      engine.peak = dy;
    }

    // Upward retreat cancellation
    if (
      !engine.retreated &&
      engine.peak >= CONSTANTS.UP_MIN_DY &&
      engine.peak - dy >= Math.max(CONSTANTS.RETREAT_MIN_DROP, CONSTANTS.RETREAT_DROP_RATIO * engine.peak)
    ) {
      engine.retreated = true;
      engine.pauseAnchorArmed = false;
      engine.pauseHintShown = false;
      invalidateTimer('pauseTimer');
      engine.state = STATES.TRACKING;
      if (uiCallbacks && uiCallbacks.onHint) {
        uiCallbacks.onHint('retreat');
      }
      return;
    }

    const canPause = inUpCone && !engine.retreated;
    if (!canPause) {
      if (engine.pauseAnchorArmed) {
        engine.pauseAnchorArmed = false;
        engine.pauseHintShown = false;
        invalidateTimer('pauseTimer');
        engine.state = STATES.TRACKING;
        if (uiCallbacks && uiCallbacks.onHint) {
          uiCallbacks.onHint('none');
        }
      }
      return;
    }

    // Inside upward pause-eligible zone
    const threshold = engine.threshold;

    if (engine.pauseAnchorArmed) {
      const withinDeadzone =
        Math.abs(x - engine.pauseAnchorX) <= CONSTANTS.DEADZONE_PT &&
        Math.abs(y - engine.pauseAnchorY) <= CONSTANTS.DEADZONE_PT;

      const anchorDy = engine.pauseAnchorY - engine.startY;
      const crossedThresholdInsideDeadzone = dy >= threshold && anchorDy < threshold;

      if (withinDeadzone && !crossedThresholdInsideDeadzone) {
        // Stable inside 8pt jitter deadzone and did not cross H/3 boundary -> keep timer
        return;
      }

      // Either moved outside 8pt deadzone OR crossed H/3 threshold inside 8pt deadzone:
      // Reset anchor and restart 0.28s pause timer!
      engine.pauseAnchorX = x;
      engine.pauseAnchorY = y;
      engine.pauseHintShown = false;
      engine.state = STATES.PAUSE_ARMED;
      if (timerTarget) {
        scheduleTimer(
          'pauseTimer',
          CONSTANTS.PAUSE_HOLD_DURATION,
          'onPauseTimer:',
          timerTarget,
          true
        );
      }
      return;
    }

    // First entry into pause-eligible zone
    engine.pauseAnchorX = x;
    engine.pauseAnchorY = y;
    engine.pauseAnchorArmed = true;
    engine.pauseHintShown = false;
    engine.state = STATES.PAUSE_ARMED;
    if (timerTarget) {
      scheduleTimer(
        'pauseTimer',
        CONSTANTS.PAUSE_HOLD_DURATION,
        'onPauseTimer:',
        timerTarget,
        true
      );
    }
  };

  engine.handlePauseTimerFired = function () {
    engine.pauseTimer = null;
    if (engine.state !== STATES.PAUSE_ARMED || engine.retreated || engine.startLocked) {
      return;
    }

    const anchorDy = engine.pauseAnchorY - engine.startY;
    if (anchorDy >= engine.threshold) {
      // Crossed 1/3 screen and held >= 0.28s:
      // IMMEDIATELY lock session (CONSUMED_LOCKED) BEFORE dispatching switcher to prevent mouseUp re-entry
      clearTouchTimers();
      engine.state = STATES.CONSUMED_LOCKED;
      engine.pauseAnchorArmed = false;
      engine.pauseHintShown = false;
      if (uiCallbacks && uiCallbacks.onHint) {
        uiCallbacks.onHint('switcher');
      }
      fireGesture('switcher');
      return;
    }

    // Below 1/3 screen: enter PAUSE_HINT, will fire 'hold' on mouseUp unless user drags higher
    engine.state = STATES.PAUSE_HINT;
    engine.pauseHintShown = true;
    if (uiCallbacks && uiCallbacks.onHint) {
      uiCallbacks.onHint('hold');
    }
  };

  engine.handleLongPressTimerFired = function () {
    engine.longPressTimer = null;
    if (engine.state !== STATES.TRACKING || engine.moved || engine.startLocked) {
      return;
    }
    // Trigger long_press immediately and lock to prevent mouseUp re-entry
    clearTouchTimers();
    engine.state = STATES.CONSUMED_LOCKED;
    fireGesture('long_press');
  };

  engine.handleTapTimerFired = function () {
    engine.tapTimer = null;
    if (engine.state !== STATES.PENDING_TAP) {
      return;
    }
    engine.state = STATES.IDLE;
    if (!isSessionLocked()) {
      fireGesture('tap');
    }
  };

  engine.handleMouseUp = function (x, y, timerTarget) {
    if (uiCallbacks && uiCallbacks.onTouchActive) {
      uiCallbacks.onTouchActive(false);
    }

    // If already consumed (e.g. switcher or long_press triggered), drop mouseUp completely
    if (engine.state === STATES.CONSUMED_LOCKED) {
      resetSessionToIdle();
      return;
    }

    if (
      engine.state !== STATES.TRACKING &&
      engine.state !== STATES.PAUSE_ARMED &&
      engine.state !== STATES.PAUSE_HINT
    ) {
      return;
    }

    const now = nowSec();
    const dt = now - engine.startTime;
    const dx = x - engine.startX;
    const dy = y - engine.startY;
    const absDx = Math.abs(dx);
    const absDy = Math.abs(dy);

    const endLocked = isSessionLocked();
    const wasPauseHint = engine.state === STATES.PAUSE_HINT && engine.pauseHintShown;
    const wasRetreated = engine.retreated;
    const wasMoved = engine.moved;
    const wasSecond = engine.secondTapCandidate;
    const startLocked = engine.startLocked;

    clearTouchTimers();

    // Discard if lock state changed mid-gesture
    if (startLocked !== endLocked) {
      resetSessionToIdle();
      return;
    }

    // Lock screen gating: ONLY allow upward swipe >= 46pt && dy > |dx| -> keyboard
    if (endLocked) {
      resetSessionToIdle();
      if (dy >= CONSTANTS.LOCKSCREEN_UP_MIN_DY && dy > absDx) {
        dispatchAction('lockscreen_up', 'keyboard');
      }
      return;
    }

    // Upward retreat cancels gesture completely
    if (wasRetreated) {
      resetSessionToIdle();
      return;
    }

    // Hold gesture (released while in PAUSE_HINT)
    if (wasPauseHint && dy >= CONSTANTS.UP_MIN_DY && dy >= 2 * absDx) {
      resetSessionToIdle();
      fireGesture('hold');
      return;
    }

    // Directional swipes
    if (dy >= CONSTANTS.UP_MIN_DY && dy >= 2 * absDx) {
      resetSessionToIdle();
      fireGesture('up');
      return;
    }
    if (dy <= -CONSTANTS.DOWN_MIN_DY && absDy >= 2 * absDx) {
      resetSessionToIdle();
      fireGesture('down');
      return;
    }
    if (dx <= -CONSTANTS.HORIZ_MIN_DX && absDx >= 2 * absDy) {
      resetSessionToIdle();
      fireGesture('left');
      return;
    }
    if (dx >= CONSTANTS.HORIZ_MIN_DX && absDx >= 2 * absDy) {
      resetSessionToIdle();
      fireGesture('right');
      return;
    }

    // Stationary gestures (must NOT have exceeded moved latch)
    if (!wasMoved) {
      if (dt >= CONSTANTS.LONG_PRESS_DURATION && absDx <= CONSTANTS.LONG_PRESS_MAX_DELTA && absDy <= CONSTANTS.LONG_PRESS_MAX_DELTA) {
        resetSessionToIdle();
        fireGesture('long_press');
        return;
      }

      if (dt < CONSTANTS.TAP_MAX_DURATION && absDx <= CONSTANTS.TAP_MAX_DELTA && absDy <= CONSTANTS.TAP_MAX_DELTA) {
        if (wasSecond) {
          resetSessionToIdle();
          fireGesture('double_tap');
          return;
        }
        // Enter PENDING_TAP for 0.30s to distinguish tap vs double_tap
        resetSessionToIdle();
        engine.state = STATES.PENDING_TAP;
        engine.lastTapX = x;
        engine.lastTapY = y;
        engine.lastTapTime = now;
        if (timerTarget) {
          scheduleTimer(
            'tapTimer',
            CONSTANTS.DOUBLE_TAP_WINDOW,
            'onTapTimer:',
            timerTarget,
            false
          );
        }
        return;
      }
    }

    resetSessionToIdle();
  };

  engine.cleanup = function () {
    clearTouchTimers();
    invalidateTimer('tapTimer');
  };

  return engine;
}

// ---------------------------------------------------------------------------
// AppKit UI: Non-activating NSPanel + NSVisualEffectView Pill + Custom NSView
// ---------------------------------------------------------------------------

let gAppController = null;
let gObjCClassesRegistered = false;

function isObjCClassRegistered(className) {
  try {
    const cls = $.NSClassFromString(className);
    return Boolean(cls && (typeof cls.isNil !== 'function' || !cls.isNil()));
  } catch (e) {
    return false;
  }
}

function registerObjCClasses() {
  if (gObjCClassesRegistered) {
    return;
  }

  if (!isObjCClassRegistered('TB375FCGestureTouchView')) {
    ObjC.registerSubclass({
      name: 'TB375FCGestureTouchView',
      superclass: 'NSView',
      methods: {
        'acceptsFirstMouse:': {
          types: ['bool', ['id']],
          implementation: function () {
            return true;
          },
        },
        'hitTest:': {
          types: ['id', ['NSPoint']],
          implementation: function () {
            // Return self so pillView is completely mouse-transparent
            return this;
          },
        },
        'mouseDown:': {
          types: ['void', ['id']],
          implementation: function () {
            if (!gAppController) return;
            const loc = $.NSEvent.mouseLocation;
            const screenH = gAppController.currentScreenHeight();
            gAppController.engine.handleMouseDown(loc.x, loc.y, screenH, gAppController.timerTarget);
          },
        },
        'mouseDragged:': {
          types: ['void', ['id']],
          implementation: function () {
            if (!gAppController) return;
            const loc = $.NSEvent.mouseLocation;
            gAppController.engine.handleMouseDragged(loc.x, loc.y, gAppController.timerTarget);
          },
        },
        'mouseUp:': {
          types: ['void', ['id']],
          implementation: function () {
            if (!gAppController) return;
            const loc = $.NSEvent.mouseLocation;
            gAppController.engine.handleMouseUp(loc.x, loc.y, gAppController.timerTarget);
          },
        },
      },
    });
  }

  if (!isObjCClassRegistered('TB375FCGestureTimerTarget')) {
    ObjC.registerSubclass({
      name: 'TB375FCGestureTimerTarget',
      superclass: 'NSObject',
      methods: {
        'onPauseTimer:': {
          types: ['void', ['id']],
          implementation: function () {
            if (gAppController) gAppController.engine.handlePauseTimerFired();
          },
        },
        'onLongPressTimer:': {
          types: ['void', ['id']],
          implementation: function () {
            if (gAppController) gAppController.engine.handleLongPressTimerFired();
          },
        },
        'onTapTimer:': {
          types: ['void', ['id']],
          implementation: function () {
            if (gAppController) gAppController.engine.handleTapTimerFired();
          },
        },
        'onPillFadeTimer:': {
          types: ['void', ['id']],
          implementation: function () {
            if (gAppController) gAppController.fadePillOut();
          },
        },
        'onScreenParametersChanged:': {
          types: ['void', ['id']],
          implementation: function () {
            if (gAppController) gAppController.repositionPanel();
          },
        },
        'onSystemWillSleep:': {
          types: ['void', ['id']],
          implementation: function () {
            if (gAppController) gAppController.engine.isSleeping = true;
          },
        },
        'onSystemDidWake:': {
          types: ['void', ['id']],
          implementation: function () {
            if (gAppController) {
              gAppController.engine.isSleeping = false;
              gAppController.repositionPanel();
            }
          },
        },
      },
    });
  }

  gObjCClassesRegistered = true;
}

function getTargetScreenFrame() {
  const screens = $.NSScreen.screens;
  if (!screens || screens.count === 0) {
    return $.NSMakeRect(0, 0, 1472, 920);
  }
  const mainScreen = $.NSScreen.mainScreen || screens.objectAtIndex(0);
  return mainScreen.frame;
}

function computePanelRect(screenFrame) {
  const rawW = Math.round(screenFrame.size.width * CONSTANTS.BAR_WIDTH_RATIO);
  const w = Math.max(CONSTANTS.BAR_MIN_WIDTH, Math.min(CONSTANTS.BAR_MAX_WIDTH, rawW));
  const h = CONSTANTS.BAR_HEIGHT;
  const x = Math.round(screenFrame.origin.x + (screenFrame.size.width - w) / 2);
  const y = Math.round(screenFrame.origin.y);
  return $.NSMakeRect(x, y, w, h);
}

function buildDaemonController() {
  const timerTarget = $.TB375FCGestureTimerTarget.alloc.init;
  let fadeTimer = null;

  const screenFrame = getTargetScreenFrame();
  const panelRect = computePanelRect(screenFrame);

  const styleMask =
    CONSTANTS.NSWindowStyleMaskBorderless | CONSTANTS.NSWindowStyleMaskNonactivatingPanel;
  const panel = $.NSPanel.alloc.initWithContentRectStyleMaskBackingDefer(
    panelRect,
    styleMask,
    $.NSBackingStoreBuffered,
    false
  );

  // Window level above regular windows, fullscreen spaces, and Dock
  let highLevel = 1500;
  try {
    highLevel = $.CGWindowLevelForKey(CONSTANTS.kCGAssistiveTechHighWindowLevelKey) + 1;
  } catch (e) {}

  panel.level = highLevel;
  panel.collectionBehavior =
    CONSTANTS.NSWindowCollectionBehaviorCanJoinAllSpaces |
    CONSTANTS.NSWindowCollectionBehaviorStationary |
    CONSTANTS.NSWindowCollectionBehaviorFullScreenAuxiliary;
  panel.hidesOnDeactivate = false;
  panel.canBecomeVisibleWithoutLogin = true;
  panel.ignoresMouseEvents = false;
  panel.opaque = false;
  panel.hasShadow = false;
  panel.alphaValue = 1.0;

  // Critical: keep panel background alpha=0.02 so WindowServer never drops hit-testing
  panel.backgroundColor = $.NSColor.colorWithCalibratedRedGreenBlueAlpha(
    0.0,
    0.0,
    0.0,
    CONSTANTS.PANEL_HITTEST_ALPHA
  );

  const contentView = $.TB375FCGestureTouchView.alloc.initWithFrame(
    $.NSMakeRect(0, 0, panelRect.size.width, panelRect.size.height)
  );
  contentView.wantsLayer = true;

  // Independent visual indicator pill (fades out after 2.5s idle without affecting panel hit-testing)
  const pillX = Math.round((panelRect.size.width - CONSTANTS.PILL_WIDTH) / 2);
  const pillY = 6;
  const pillView = $.NSVisualEffectView.alloc.initWithFrame(
    $.NSMakeRect(pillX, pillY, CONSTANTS.PILL_WIDTH, CONSTANTS.PILL_HEIGHT)
  );
  pillView.material = $.NSVisualEffectMaterialHUDWindow;
  pillView.blendingMode = $.NSVisualEffectBlendingModeBehindWindow;
  pillView.state = $.NSVisualEffectStateActive;
  pillView.wantsLayer = true;
  pillView.alphaValue = 0.72;

  contentView.addSubview(pillView);
  const pillLayer = pillView.layer;
  if (pillLayer && (typeof pillLayer.isNil !== 'function' || !pillLayer.isNil())) {
    pillLayer.cornerRadius = CONSTANTS.PILL_HEIGHT / 2;
    pillLayer.masksToBounds = true;
  }
  panel.contentView = contentView;
  panel.orderFrontRegardless;

  function schedulePillFade() {
    if (fadeTimer) {
      fadeTimer.invalidate;
      fadeTimer = null;
    }
    fadeTimer = $.NSTimer.scheduledTimerWithTimeIntervalTargetSelectorUserInfoRepeats(
      CONSTANTS.PILL_IDLE_FADE_SEC,
      timerTarget,
      'onPillFadeTimer:',
      null,
      false
    );
  }

  function showPill(alpha) {
    pillView.animator.alphaValue = alpha;
    schedulePillFade();
  }

  const controller = {
    panel: panel,
    contentView: contentView,
    pillView: pillView,
    timerTarget: timerTarget,
    currentScreenHeight: function () {
      return getTargetScreenFrame().size.height;
    },
    fadePillOut: function () {
      fadeTimer = null;
      pillView.animator.alphaValue = 0.0;
    },
    repositionPanel: function () {
      const sf = getTargetScreenFrame();
      const pr = computePanelRect(sf);
      panel.setFrameDisplay(pr, true);
      contentView.frame = $.NSMakeRect(0, 0, pr.size.width, pr.size.height);
      const px = Math.round((pr.size.width - CONSTANTS.PILL_WIDTH) / 2);
      pillView.frame = $.NSMakeRect(px, 6, CONSTANTS.PILL_WIDTH, CONSTANTS.PILL_HEIGHT);
      showPill(0.65);
    },
    engine: null,
  };

  controller.engine = createGestureEngine({
    onTouchActive: function (active) {
      if (active) {
        if (fadeTimer) {
          fadeTimer.invalidate;
          fadeTimer = null;
        }
        pillView.animator.alphaValue = 0.90;
      } else {
        schedulePillFade();
      }
    },
    onHint: function (hintType) {
      if (hintType === 'hold' || hintType === 'switcher') {
        pillView.animator.alphaValue = 1.0;
      } else if (hintType === 'retreat') {
        pillView.animator.alphaValue = 0.30;
      }
    },
    onGesture: function () {
      showPill(0.85);
    },
  });

  // Subscribe to display & sleep notifications (event-driven, zero polling)
  const nc = $.NSNotificationCenter.defaultCenter;
  nc.addObserverSelectorNameObject(
    timerTarget,
    'onScreenParametersChanged:',
    $.NSApplicationDidChangeScreenParametersNotification,
    null
  );
  const wsnc = $.NSWorkspace.sharedWorkspace.notificationCenter;
  wsnc.addObserverSelectorNameObject(
    timerTarget,
    'onSystemWillSleep:',
    $.NSWorkspaceWillSleepNotification,
    null
  );
  wsnc.addObserverSelectorNameObject(
    timerTarget,
    'onSystemDidWake:',
    $.NSWorkspaceDidWakeNotification,
    null
  );

  schedulePillFade();

  controller.cleanup = function () {
    if (fadeTimer) {
      fadeTimer.invalidate;
      fadeTimer = null;
    }
    if (controller.engine && typeof controller.engine.cleanup === 'function') {
      controller.engine.cleanup();
    }
    try {
      nc.removeObserver(timerTarget);
    } catch (e) {}
    try {
      wsnc.removeObserver(timerTarget);
    } catch (e) {}
    try {
      panel.orderOut(null);
    } catch (e) {}
  };

  return controller;
}

function quit() {
  if (gAppController) {
    try {
      gAppController.cleanup();
    } catch (e) {}
    gAppController = null;
  }
}

function run() {
  const app = $.NSApplication.sharedApplication;
  app.setActivationPolicy($.NSApplicationActivationPolicyAccessory);

  // Ensure default config exists on first run
  if (!$.NSFileManager.defaultManager.fileExistsAtPath(getConfigPath())) {
    saveConfigAtomic({ actions: DEFAULT_ACTIONS, enabled: true });
  }

  registerObjCClasses();
  if (gAppController) {
    try {
      gAppController.cleanup();
    } catch (e) {}
  }
  gAppController = buildDaemonController();
  if (!app.isRunning) {
    app.run;
  }
}
