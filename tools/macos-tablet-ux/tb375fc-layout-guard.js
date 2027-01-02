#!/usr/bin/osascript -l JavaScript
// tb375fc-layout-guard.js
// Standalone 15-second display layout rollback guard for Lenovo TB375FC (macOS 27.3 arm64).
//
// Build on macOS (zero Xcode):
//   osacompile -l JavaScript -o TB375FC-LayoutGuard.app tb375fc-layout-guard.js
//
// Usage (via osascript or compiled app):
//   osascript -l JavaScript tb375fc-layout-guard.js \
//     --panel-id <panelID> --display-id <displayID> --token <token> --timeout <timeoutSec> \
//     [--state-dir <dir>] [--snapshot <jsonPath>]
//
// Or positional:
//   osascript -l JavaScript tb375fc-layout-guard.js <panelID> <displayID> <token> <timeoutSec>
//
// Safety design:
//   - Polls keep-<token> / cancel-<token> within timeoutSec.
//   - On timeout or cancel-<token>, executes strictly two-stage internal panel recovery:
//       Stage 1: CGSConfigureDisplayEnabled(cfg, panelID, true) ONLY -> commit ->
//                poll CGDisplayIsActive(panelID) up to 3.0s (30 x 0.1s).
//       Stage 2: Restore primary origin (0, 0) and external display origin/mode from snapshot
//                (avoids WindowServer error 1001 caused by combining enable + reconfigure in one tx).
//   - Fallback: CGRestorePermanentDisplayConfiguration() if Stage 1/2 fails.

'use strict';

ObjC.import('Foundation');
ObjC.import('CoreGraphics');
ObjC.import('stdlib');

// Dynamically bind CoreGraphics & SkyLight display configuration APIs
(function bindDisplayAPIs() {
  const bindings = [
    ['CGBeginDisplayConfiguration', ['int', ['void **']]],
    ['CGCancelDisplayConfiguration', ['int', ['void *']]],
    ['CGCompleteDisplayConfiguration', ['int', ['void *', 'unsigned int']]],
    ['CGConfigureDisplayOrigin', ['int', ['void *', 'unsigned int', 'int', 'int']]],
    ['CGRestorePermanentDisplayConfiguration', ['void', []]],
    ['CGDisplayIsActive', ['bool', ['unsigned int']]],
    ['CGDisplayModelNumber', ['unsigned int', ['unsigned int']]],
    ['CGDisplayPixelsWide', ['unsigned long', ['unsigned int']]],
    ['CGSConfigureDisplayEnabled', ['int', ['void *', 'unsigned int', 'bool']]],
    ['CGSConfigureDisplayMode', ['int', ['void *', 'unsigned int', 'int']]],
  ];
  bindings.forEach(function (entry) {
    try {
      ObjC.bindFunction(entry[0], entry[1]);
    } catch (e) {}
  });
})();

const GUARD = {
  kCGConfigureForSession: 1,
  POLL_INTERVAL_SEC: 0.2,
  STAGE1_ACTIVE_POLL_MAX: 30,
  STAGE1_ACTIVE_POLL_STEP_SEC: 0.1,
  DEFAULT_TIMEOUT_SEC: 15,
  DEFAULT_STATE_REL: 'Library/Application Support/TB375FC-Desktop/layout-guard',
};

function defaultStateDir() {
  return ObjC.unwrap($.NSHomeDirectory()) + '/' + GUARD.DEFAULT_STATE_REL;
}

function parseArgs(argv) {
  const opts = {
    panelID: 0,
    displayID: 0,
    token: '',
    timeoutSec: GUARD.DEFAULT_TIMEOUT_SEC,
    stateDir: defaultStateDir(),
    snapshotPath: '',
  };

  if (!Array.isArray(argv) || argv.length === 0) {
    return opts;
  }

  // Positional form: <panelID> <displayID> <token> <timeoutSec>
  if (argv[0] && String(argv[0]).indexOf('--') !== 0) {
    opts.panelID = parseInt(argv[0], 10) || 0;
    if (argv.length >= 2) opts.displayID = parseInt(argv[1], 10) || 0;
    if (argv.length >= 3) opts.token = String(argv[2]);
    if (argv.length >= 4) opts.timeoutSec = parseFloat(argv[3]) || GUARD.DEFAULT_TIMEOUT_SEC;
    if (argv.length >= 5) opts.stateDir = String(argv[4]);
    return opts;
  }

  // Named flags form
  for (let i = 0; i < argv.length; i++) {
    const flag = String(argv[i]);
    const next = i + 1 < argv.length ? String(argv[i + 1]) : '';
    if (flag === '--panel-id' && next) {
      opts.panelID = parseInt(next, 10) || 0;
      i++;
    } else if (flag === '--display-id' && next) {
      opts.displayID = parseInt(next, 10) || 0;
      i++;
    } else if (flag === '--token' && next) {
      opts.token = next;
      i++;
    } else if (flag === '--timeout' && next) {
      opts.timeoutSec = parseFloat(next) || GUARD.DEFAULT_TIMEOUT_SEC;
      i++;
    } else if (flag === '--state-dir' && next) {
      opts.stateDir = next;
      i++;
    } else if (flag === '--snapshot' && next) {
      opts.snapshotPath = next;
      i++;
    }
  }
  return opts;
}

function fileExists(path) {
  return Boolean($.NSFileManager.defaultManager.fileExistsAtPath(path));
}

function removeFileQuiet(path) {
  try {
    $.NSFileManager.defaultManager.removeItemAtPathError(path, null);
  } catch (e) {}
}

function loadSnapshot(path) {
  if (!path || !fileExists(path)) {
    return null;
  }
  try {
    const data = $.NSData.dataWithContentsOfFile(path);
    if (!data || data.isNil()) return null;
    const str = $.NSString.alloc.initWithDataEncoding(data, $.NSUTF8StringEncoding);
    return JSON.parse(ObjC.unwrap(str));
  } catch (e) {
    return null;
  }
}

function waitForPanelActive(panelID) {
  for (let i = 0; i < GUARD.STAGE1_ACTIVE_POLL_MAX; i++) {
    if ($.CGDisplayIsActive(panelID)) {
      return true;
    }
    $.NSThread.sleepForTimeInterval(GUARD.STAGE1_ACTIVE_POLL_STEP_SEC);
  }
  return Boolean($.CGDisplayIsActive(panelID));
}

// ---------------------------------------------------------------------------
// Two-Stage Internal Display Recovery (Avoids WindowServer 1001 Error)
// ---------------------------------------------------------------------------

function executeStage1EnablePanel(panelID) {
  const cfgRef = Ref();
  const beginRc = $.CGBeginDisplayConfiguration(cfgRef);
  if (beginRc !== 0 || !cfgRef[0]) {
    return { ok: false, stage: 1, step: 'begin', rc: beginRc };
  }
  const cfg = cfgRef[0];

  // Stage 1: ONLY enable the offline internal panel in this transaction
  const enableRc = $.CGSConfigureDisplayEnabled(cfg, panelID, true);
  if (enableRc !== 0) {
    $.CGCancelDisplayConfiguration(cfg);
    return { ok: false, stage: 1, step: 'enable', rc: enableRc };
  }

  const completeRc = $.CGCompleteDisplayConfiguration(cfg, GUARD.kCGConfigureForSession);
  if (completeRc !== 0) {
    return { ok: false, stage: 1, step: 'complete', rc: completeRc };
  }

  // Poll CGDisplayIsActive(panelID) for up to 3.0s until panel is truly online
  const active = waitForPanelActive(panelID);
  if (!active) {
    return { ok: false, stage: 1, step: 'wait_active_timeout', rc: -1 };
  }
  return { ok: true, stage: 1 };
}

function executeStage2RestoreOrigin(panelID, displayID, snapshot) {
  const cfgRef = Ref();
  const beginRc = $.CGBeginDisplayConfiguration(cfgRef);
  if (beginRc !== 0 || !cfgRef[0]) {
    return { ok: false, stage: 2, step: 'begin', rc: beginRc };
  }
  const cfg = cfgRef[0];

  // Restore primary internal panel origin to (0, 0)
  const primaryOriginRc = $.CGConfigureDisplayOrigin(cfg, panelID, 0, 0);
  if (primaryOriginRc !== 0) {
    $.CGCancelDisplayConfiguration(cfg);
    return { ok: false, stage: 2, step: 'primary_origin', rc: primaryOriginRc };
  }

  // Optionally restore internal panel mode from snapshot
  if (snapshot && snapshot.panel && typeof snapshot.panel.modeID === 'number') {
    $.CGSConfigureDisplayMode(cfg, panelID, snapshot.panel.modeID);
  }

  // Restore external display position/mode if present and active
  if (displayID > 0 && displayID !== panelID && $.CGDisplayIsActive(displayID)) {
    const extSnap = snapshot && snapshot.external ? snapshot.external : null;
    const currentModel = $.CGDisplayModelNumber(displayID);
    const snapMatches =
      extSnap &&
      extSnap.displayID === displayID &&
      extSnap.modelNumber === currentModel;

    if (snapMatches) {
      if (typeof extSnap.modeID === 'number') {
        $.CGSConfigureDisplayMode(cfg, displayID, extSnap.modeID);
      }
      $.CGConfigureDisplayOrigin(cfg, displayID, extSnap.originX || 0, extSnap.originY || 0);
    } else {
      const panelWidth = Number($.CGDisplayPixelsWide(panelID)) || 1472;
      $.CGConfigureDisplayOrigin(cfg, displayID, panelWidth, 0);
    }
  }

  const completeRc = $.CGCompleteDisplayConfiguration(cfg, GUARD.kCGConfigureForSession);
  if (completeRc !== 0) {
    return { ok: false, stage: 2, step: 'complete', rc: completeRc };
  }
  return { ok: true, stage: 2 };
}

function rollbackTwoStage(panelID, displayID, snapshot) {
  const s1 = executeStage1EnablePanel(panelID);
  if (!s1.ok) {
    $.CGRestorePermanentDisplayConfiguration();
    return { status: 'fallback_permanent_restore', stage1: s1 };
  }

  const s2 = executeStage2RestoreOrigin(panelID, displayID, snapshot);
  if (!s2.ok) {
    $.CGRestorePermanentDisplayConfiguration();
    return { status: 'fallback_permanent_restore', stage1: s1, stage2: s2 };
  }

  return { status: 'rolled_back_two_stage', stage1: s1, stage2: s2 };
}

// ---------------------------------------------------------------------------
// Main Guard Loop
// ---------------------------------------------------------------------------

function resolveArgs(argv) {
  if (Array.isArray(argv) && argv.length > 0) {
    return argv;
  }
  const procArgs = [];
  try {
    const nsArgs = $.NSProcessInfo.processInfo.arguments;
    if (nsArgs && (typeof nsArgs.isNil !== 'function' || !nsArgs.isNil())) {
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
  const opts = parseArgs(resolveArgs(argv));
  if (!opts.panelID || !opts.token) {
    return JSON.stringify({
      status: 'error',
      message: 'Required arguments: panelID, displayID, token, timeoutSec',
    });
  }

  const fm = $.NSFileManager.defaultManager;
  fm.createDirectoryAtPathWithIntermediateDirectoriesAttributesError(
    opts.stateDir,
    true,
    null,
    null
  );

  const keepPath = opts.stateDir + '/keep-' + opts.token;
  const cancelPath = opts.stateDir + '/cancel-' + opts.token;
  const snapshot = loadSnapshot(opts.snapshotPath);

  const start = $.NSProcessInfo.processInfo.systemUptime;
  const deadline = start + Math.max(1, opts.timeoutSec);

  while ($.NSProcessInfo.processInfo.systemUptime < deadline) {
    if (fileExists(keepPath)) {
      removeFileQuiet(keepPath);
      removeFileQuiet(cancelPath);
      return JSON.stringify({
        status: 'kept',
        token: opts.token,
        panelID: opts.panelID,
        displayID: opts.displayID,
      });
    }
    if (fileExists(cancelPath)) {
      removeFileQuiet(cancelPath);
      const res = rollbackTwoStage(opts.panelID, opts.displayID, snapshot);
      return JSON.stringify(
        Object.assign({ trigger: 'cancel_token', token: opts.token }, res)
      );
    }
    $.NSThread.sleepForTimeInterval(GUARD.POLL_INTERVAL_SEC);
  }

  // Timeout expired without keep-<token>: perform two-stage recovery
  const res = rollbackTwoStage(opts.panelID, opts.displayID, snapshot);
  return JSON.stringify(
    Object.assign({ trigger: 'timeout', token: opts.token }, res)
  );
}
