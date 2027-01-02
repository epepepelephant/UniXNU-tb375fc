#!/usr/bin/env python3
"""TB375FC macOS 27 tablet UX pure-logic engines (zero third-party dependencies).

Provides two reusable, deterministic state/rule engines designed for host-side
verification and direct porting to a lightweight macOS native/Swift daemon:

1. BottomGestureFSM:
   - Implements all 9 bottom-strip gestures (tap, double_tap, long_press,
     up, down, left, right, hold, switcher).
   - Enforces dynamic 1/3-screen threshold, retreat cancellation, 8 pt
     micro-jitter deadzone with mandatory re-timing when crossing the 1/3
     threshold, immediate trigger on >=1/3 pause expiry, and release lock to
     prevent re-entry.

2. WindowCloseGuard:
   - Implements safe window closing policies:
     * Fullscreen disabled close button -> exit fullscreen -> 0.65s defer ->
       re-verify same (pid, window_id) & non-fullscreen & enabled -> press.
     * Steam normal main window (com.valvesoftware.steam.helper, missing
       AXCloseButton -25212) -> 0.15s defer -> geometry & hit-test verify ->
       synthesize click at (x + 18, y + 16) to close window while keeping
       Steam alive in background.
     * QQ 7.0.6 login window (320x460, AXTitle == "QQ") -> minimize instead of
       AXPress close to avoid client crash.
     * Normal window direct AXPress + no-double-press handling for -25204/-25202.
     * Dock-mode exit AX error classification to prevent permission false positives.
"""

from __future__ import annotations

from dataclasses import dataclass, field
from enum import Enum
from typing import Dict, List, Optional, Tuple


# ---------------------------------------------------------------------------
# Shared geometry & TB375FC layout helpers
# ---------------------------------------------------------------------------

@dataclass(frozen=True)
class Rect:
    """Top-left origin logical-point rectangle (AX / Quartz coordinates)."""
    x: float
    y: float
    width: float
    height: float

    @property
    def right(self) -> float:
        return self.x + self.width

    @property
    def bottom(self) -> float:
        return self.y + self.height

    @property
    def area(self) -> float:
        return max(0.0, self.width) * max(0.0, self.height)


def compute_keyboard_avoidance_rect(
    visible_area: Rect,
    keyboard_rect: Optional[Rect],
    gap: float = 16.0,
    min_width: float = 320.0,
    min_height: float = 200.0,
) -> Optional[Rect]:
    """Return the largest non-overlapping candidate rect around the soft keyboard."""
    if keyboard_rect is None:
        return None
    if (
        keyboard_rect.x >= visible_area.right
        or keyboard_rect.y >= visible_area.bottom
        or keyboard_rect.right <= visible_area.x
        or keyboard_rect.bottom <= visible_area.y
    ):
        return None

    candidates = [
        # Above keyboard
        Rect(
            visible_area.x,
            visible_area.y,
            visible_area.width,
            float(int(keyboard_rect.y - visible_area.y - gap)),
        ),
        # Below keyboard
        Rect(
            visible_area.x,
            float(int(keyboard_rect.bottom + gap + 0.999999)),
            visible_area.width,
            visible_area.bottom - float(int(keyboard_rect.bottom + gap + 0.999999)),
        ),
        # Left of keyboard
        Rect(
            visible_area.x,
            visible_area.y,
            float(int(keyboard_rect.x - visible_area.x - gap)),
            visible_area.height,
        ),
        # Right of keyboard
        Rect(
            float(int(keyboard_rect.right + gap + 0.999999)),
            visible_area.y,
            visible_area.right - float(int(keyboard_rect.right + gap + 0.999999)),
            visible_area.height,
        ),
    ]

    best: Optional[Rect] = None
    for cand in candidates:
        if cand.width < min_width or cand.height < min_height:
            continue
        if best is None or cand.area > best.area:
            best = cand
    return best


def compute_stage_workspace(
    screen_width: float,
    visible_area: Rect,
    bundle_id: str = "",
) -> Rect:
    """Compute Stage Manager work area with a stable left thumbnail gutter."""
    gutter = min(180.0, max(126.0, float(round(screen_width * 0.136))))
    known_min_widths = {
        "com.bilibili.bilibiliPC": 1080.0,
        "com.netease.163music": 1056.0,
    }
    preferred_width = known_min_widths.get(bundle_id)
    if preferred_width is not None and (visible_area.right - preferred_width) >= 126.0:
        gutter = min(gutter, visible_area.right - preferred_width)
    left = max(gutter, visible_area.x)
    return Rect(left, visible_area.y, visible_area.right - left, visible_area.height)


# ---------------------------------------------------------------------------
# Engine 1: BottomGestureFSM
# ---------------------------------------------------------------------------

class GestureType(str, Enum):
    UP = "up"
    HOLD = "hold"
    SWITCHER = "switcher"
    DOWN = "down"
    LEFT = "left"
    RIGHT = "right"
    TAP = "tap"
    DOUBLE_TAP = "double_tap"
    LONG_PRESS = "long_press"


DEFAULT_GESTURE_MAP: Dict[GestureType, str] = {
    GestureType.UP: "desktop",
    GestureType.HOLD: "shelf",
    GestureType.SWITCHER: "switcher",
    GestureType.DOWN: "dismiss",
    GestureType.LEFT: "next",
    GestureType.RIGHT: "previous",
    GestureType.TAP: "shelf",
    GestureType.DOUBLE_TAP: "keyboard",
    GestureType.LONG_PRESS: "stage",
}


class GestureEventKind(str, Enum):
    NONE = "none"
    HINT = "hint"
    HIDE_HINT = "hide_hint"
    TRIGGER = "trigger"


@dataclass(frozen=True)
class GestureOutput:
    kind: GestureEventKind
    gesture: Optional[GestureType] = None
    action: str = ""
    consumed_touch: bool = False


@dataclass
class _ActiveTouch:
    start_x: float
    start_y: float
    start_time: float
    locked: bool
    is_second_tap: bool
    threshold_y: float
    moved: bool = False
    peak_dy: float = 0.0
    can_pause: bool = False
    pause_anchor_x: float = 0.0
    pause_anchor_y: float = 0.0
    pause_start_time: float = 0.0
    pause_deadline: Optional[float] = None
    showing_pause_hint: bool = False
    last_preview_action: str = ""
    consumed: bool = False


@dataclass
class _PendingTap:
    action: str
    release_time: float
    x: float
    y: float
    deadline: float


class BottomGestureFSM:
    """Deterministic finite state machine for the 9 bottom-strip gestures.

    Coordinate convention matches macOS AppKit screen coordinates:
    X increases rightward, Y increases upward from the bottom edge.
    """

    MOVE_THRESHOLD = 12.0
    TAP_MAX_DELTA = 9.0
    TAP_MAX_DURATION = 0.45
    DOUBLE_TAP_WINDOW = 0.30
    DOUBLE_TAP_MAX_DX = 42.0
    DOUBLE_TAP_MAX_DY = 24.0
    LONG_PRESS_DURATION = 0.65
    HORIZONTAL_MIN_DX = 52.0
    DOWN_MIN_DY = 18.0
    UP_MIN_DY = 26.0
    LOCKED_UP_MIN_DY = 46.0
    PAUSE_DURATION = 0.28
    PAUSE_JITTER_RADIUS = 8.0
    RETREAT_MIN_DROP = 22.0
    RETREAT_RATIO = 0.30

    def __init__(
        self,
        screen_height_pt: float = 920.0,
        enabled: bool = True,
        mapping: Optional[Dict[GestureType, str]] = None,
    ) -> None:
        self.screen_height_pt = float(screen_height_pt)
        self.enabled = enabled
        self.mapping: Dict[GestureType, str] = dict(DEFAULT_GESTURE_MAP)
        if mapping:
            self.mapping.update(mapping)
        self._touch: Optional[_ActiveTouch] = None
        self._pending_tap: Optional[_PendingTap] = None

    @property
    def switcher_threshold(self) -> float:
        return float(round(self.screen_height_pt / 3.0))

    @property
    def has_active_touch(self) -> bool:
        return self._touch is not None and not self._touch.consumed

    @property
    def next_timer_deadline(self) -> Optional[float]:
        deadlines: List[float] = []
        if self._touch is not None and not self._touch.consumed and self._touch.pause_deadline is not None:
            deadlines.append(self._touch.pause_deadline)
        if self._pending_tap is not None:
            deadlines.append(self._pending_tap.deadline)
        return min(deadlines) if deadlines else None

    def set_screen_height(self, height_pt: float) -> None:
        self.screen_height_pt = float(height_pt)

    def reset(self) -> None:
        self._touch = None
        self._pending_tap = None

    def _resolve_action(self, gesture: GestureType) -> str:
        if not self.enabled:
            return ""
        act = self.mapping.get(gesture, "none")
        return "" if not act or act == "none" else act

    def _is_retreating(self, peak_dy: float, dy: float) -> bool:
        return peak_dy >= self.UP_MIN_DY and (peak_dy - dy) >= max(
            self.RETREAT_MIN_DROP, peak_dy * self.RETREAT_RATIO
        )

    def _classify_vector(
        self,
        dx: float,
        dy: float,
        duration: float,
        locked: bool,
        paused: bool,
        threshold_y: float,
    ) -> Tuple[Optional[GestureType], str]:
        adx = abs(dx)
        ady = abs(dy)
        if locked:
            if dy >= self.LOCKED_UP_MIN_DY and dy > adx:
                return GestureType.UP, "keyboard"
            return None, ""

        if duration >= self.LONG_PRESS_DURATION and adx <= self.MOVE_THRESHOLD and ady <= self.MOVE_THRESHOLD:
            act = self._resolve_action(GestureType.LONG_PRESS)
            return (GestureType.LONG_PRESS, act) if act else (None, "")

        if adx >= self.HORIZONTAL_MIN_DX and adx >= 2.0 * ady:
            g = GestureType.RIGHT if dx > 0 else GestureType.LEFT
            act = self._resolve_action(g)
            return (g, act) if act else (None, "")

        if ady < 2.0 * adx:
            return None, ""

        if dy <= -self.DOWN_MIN_DY:
            act = self._resolve_action(GestureType.DOWN)
            return (GestureType.DOWN, act) if act else (None, "")

        if paused and dy >= self.UP_MIN_DY:
            g = GestureType.SWITCHER if dy >= threshold_y else GestureType.HOLD
            act = self._resolve_action(g)
            return (g, act) if act else (None, "")

        if dy >= self.UP_MIN_DY:
            act = self._resolve_action(GestureType.UP)
            return (GestureType.UP, act) if act else (None, "")

        return None, ""

    def on_press(self, x: float, y: float, timestamp: float, locked: bool = False) -> GestureOutput:
        if not self.enabled and not locked:
            return GestureOutput(GestureEventKind.NONE)

        is_second = (
            self._pending_tap is not None
            and timestamp >= self._pending_tap.release_time
            and (timestamp - self._pending_tap.release_time) <= self.DOUBLE_TAP_WINDOW
            and abs(x - self._pending_tap.x) <= self.DOUBLE_TAP_MAX_DX
            and abs(y - self._pending_tap.y) <= self.DOUBLE_TAP_MAX_DY
        )
        self._pending_tap = None
        self._touch = _ActiveTouch(
            start_x=x,
            start_y=y,
            start_time=timestamp,
            locked=locked,
            is_second_tap=is_second,
            threshold_y=self.switcher_threshold,
            pause_anchor_x=x,
            pause_anchor_y=y,
            pause_start_time=timestamp,
        )
        return GestureOutput(GestureEventKind.HIDE_HINT)

    def on_drag(self, x: float, y: float, timestamp: float, locked: bool = False) -> GestureOutput:
        t = self._touch
        if t is None or t.consumed:
            return GestureOutput(GestureEventKind.NONE)

        dx = x - t.start_x
        dy = y - t.start_y
        if abs(dx) > self.MOVE_THRESHOLD or abs(dy) > self.MOVE_THRESHOLD:
            t.moved = True
        if not t.moved or t.locked:
            return GestureOutput(GestureEventKind.NONE)

        g, preview_action = self._classify_vector(dx, dy, 0.0, False, False, t.threshold_y)
        if dy >= 2.0 * abs(dx):
            t.peak_dy = max(t.peak_dy, dy)
        retreat = self._is_retreating(t.peak_dy, dy)
        if retreat:
            g = None
            preview_action = ""

        can_pause = (not retreat) and dy >= self.UP_MIN_DY and dy >= 2.0 * abs(dx)

        # Stay within 8 pt deadzone unless this step just crossed the 1/3 threshold.
        if (
            not retreat
            and t.can_pause
            and abs(x - t.pause_anchor_x) <= self.PAUSE_JITTER_RADIUS
            and abs(y - t.pause_anchor_y) <= self.PAUSE_JITTER_RADIUS
        ):
            prev_anchor_dy = t.pause_anchor_y - t.start_y
            crossed_threshold = can_pause and dy >= t.threshold_y and prev_anchor_dy < t.threshold_y
            if not crossed_threshold:
                return GestureOutput(GestureEventKind.NONE)

        # Reset pause timer & anchor (including when crossing 1/3 threshold).
        t.can_pause = can_pause
        t.pause_anchor_x = x
        t.pause_anchor_y = y
        t.pause_start_time = timestamp
        t.pause_deadline = (timestamp + self.PAUSE_DURATION) if can_pause else None

        if t.last_preview_action != preview_action or t.showing_pause_hint:
            t.last_preview_action = preview_action
            t.showing_pause_hint = False
            if not locked and preview_action:
                return GestureOutput(GestureEventKind.HINT, gesture=g, action=preview_action)
            return GestureOutput(GestureEventKind.HIDE_HINT)

        return GestureOutput(GestureEventKind.NONE)

    def poll_timers(self, now: float, locked: bool = False) -> GestureOutput:
        """Evaluate pause timer and single-tap confirmation timer at timestamp `now`."""
        t = self._touch
        if t is not None and not t.consumed and t.pause_deadline is not None and now >= t.pause_deadline:
            t.pause_deadline = None
            if t.locked or locked or not t.can_pause:
                return GestureOutput(GestureEventKind.HIDE_HINT)
            anchor_dy = t.pause_anchor_y - t.start_y
            if anchor_dy >= t.threshold_y:
                # Immediately consume & lock touch so Mission Control release cannot re-trigger.
                action = self._resolve_action(GestureType.SWITCHER)
                t.consumed = True
                t.can_pause = False
                if action:
                    return GestureOutput(
                        GestureEventKind.TRIGGER,
                        gesture=GestureType.SWITCHER,
                        action=action,
                        consumed_touch=True,
                    )
                return GestureOutput(GestureEventKind.HIDE_HINT, consumed_touch=True)

            t.showing_pause_hint = True
            hold_action = self._resolve_action(GestureType.HOLD)
            if hold_action:
                return GestureOutput(GestureEventKind.HINT, gesture=GestureType.HOLD, action=hold_action)
            return GestureOutput(GestureEventKind.HIDE_HINT)

        pt = self._pending_tap
        if pt is not None and now >= pt.deadline:
            self._pending_tap = None
            if not locked and self._touch is None and pt.action:
                return GestureOutput(
                    GestureEventKind.TRIGGER,
                    gesture=GestureType.TAP,
                    action=pt.action,
                )
            return GestureOutput(GestureEventKind.NONE)

        return GestureOutput(GestureEventKind.NONE)

    def on_release(self, x: float, y: float, timestamp: float, locked: bool = False) -> GestureOutput:
        t = self._touch
        self._touch = None
        if t is None or t.consumed:
            # Already fired (e.g., >=1/3 pause triggered switcher): block re-entry.
            return GestureOutput(GestureEventKind.NONE)

        if locked != t.locked:
            return GestureOutput(GestureEventKind.HIDE_HINT)

        dx = x - t.start_x
        dy = y - t.start_y

        if not locked and self._is_retreating(t.peak_dy, dy):
            return GestureOutput(GestureEventKind.HIDE_HINT)

        paused = (
            t.can_pause
            and (timestamp - t.pause_start_time) >= self.PAUSE_DURATION
            and abs(x - t.pause_anchor_x) <= self.PAUSE_JITTER_RADIUS
            and abs(y - t.pause_anchor_y) <= self.PAUSE_JITTER_RADIUS
        )

        if paused:
            g, action = self._classify_vector(
                t.pause_anchor_x - t.start_x,
                t.pause_anchor_y - t.start_y,
                0.0,
                locked,
                True,
                t.threshold_y,
            )
        else:
            g, action = self._classify_vector(
                dx,
                dy,
                timestamp - t.start_time,
                locked,
                False,
                t.threshold_y,
            )

        if locked:
            if action == "keyboard":
                return GestureOutput(GestureEventKind.TRIGGER, gesture=GestureType.UP, action="keyboard")
            return GestureOutput(GestureEventKind.HIDE_HINT)

        # Moved out and returned near start -> treat as cancelled gesture.
        if t.moved and abs(dx) <= self.MOVE_THRESHOLD and abs(dy) <= self.MOVE_THRESHOLD:
            return GestureOutput(GestureEventKind.HIDE_HINT)

        # Tap / Double-tap candidate.
        if (
            not action
            and not t.moved
            and (timestamp - t.start_time) < self.TAP_MAX_DURATION
            and abs(dx) <= self.TAP_MAX_DELTA
            and abs(dy) <= self.TAP_MAX_DELTA
        ):
            if t.is_second_tap:
                dbl_action = self._resolve_action(GestureType.DOUBLE_TAP)
                if dbl_action:
                    return GestureOutput(
                        GestureEventKind.TRIGGER,
                        gesture=GestureType.DOUBLE_TAP,
                        action=dbl_action,
                    )
                return GestureOutput(GestureEventKind.NONE)

            tap_action = self._resolve_action(GestureType.TAP)
            self._pending_tap = _PendingTap(
                action=tap_action,
                release_time=timestamp,
                x=t.start_x,
                y=t.start_y,
                deadline=timestamp + self.DOUBLE_TAP_WINDOW,
            )
            return GestureOutput(GestureEventKind.NONE)

        if action and g is not None:
            return GestureOutput(GestureEventKind.TRIGGER, gesture=g, action=action)
        return GestureOutput(GestureEventKind.HIDE_HINT)


# ---------------------------------------------------------------------------
# Engine 2: WindowCloseGuard & AX error classification
# ---------------------------------------------------------------------------

class AXErrorCode(int, Enum):
    SUCCESS = 0
    INVALID_UI_ELEMENT = -25202
    CANNOT_COMPLETE = -25204
    API_DISABLED = -25211
    ATTRIBUTE_UNSUPPORTED = -25212


class ErrorCategory(str, Enum):
    OK = "ok"
    PERMISSION_REQUIRED = "permission_required"
    TRANSIENT_WINDOW_BUSY = "transient_window_busy"
    TRANSIENT_DISPLAY_RECONFIG = "transient_display_reconfig"
    ATTRIBUTE_UNSUPPORTED = "attribute_unsupported"
    OTHER_ERROR = "other_error"


def classify_ax_error(code: int, display_transitioning: bool = False) -> ErrorCategory:
    """Classify macOS AX error codes without misreporting dock-exit transitions."""
    if code == AXErrorCode.SUCCESS:
        return ErrorCategory.OK
    if code == AXErrorCode.API_DISABLED:
        return ErrorCategory.PERMISSION_REQUIRED
    if code == AXErrorCode.ATTRIBUTE_UNSUPPORTED:
        return ErrorCategory.ATTRIBUTE_UNSUPPORTED
    if code in (AXErrorCode.CANNOT_COMPLETE, AXErrorCode.INVALID_UI_ELEMENT):
        if display_transitioning:
            return ErrorCategory.TRANSIENT_DISPLAY_RECONFIG
        return ErrorCategory.TRANSIENT_WINDOW_BUSY
    return ErrorCategory.OTHER_ERROR


@dataclass(frozen=True)
class WindowSnapshot:
    """Immutable snapshot of the frontmost application's focused window."""
    pid: int
    window_id: str
    bundle_id: str
    title: str
    subrole: str = "AXStandardWindow"
    is_main: bool = True
    is_modal: bool = False
    is_minimized: bool = False
    is_fullscreen: bool = False
    fullscreen_settable: bool = True
    frame: Rect = field(default_factory=lambda: Rect(0.0, 0.0, 1200.0, 800.0))
    app_version: str = ""
    close_button_present: bool = True
    close_button_enabled: Optional[bool] = True
    close_button_error: int = AXErrorCode.SUCCESS
    is_frontmost: bool = True
    sleeping: bool = False
    locked: bool = False


class CloseAction(str, Enum):
    PRESS_CLOSE_BUTTON = "press_close_button"
    MINIMIZE_INSTEAD = "minimize_instead"
    EXIT_FULLSCREEN_AND_DEFER = "exit_fullscreen_and_defer"
    DEFER_STEAM_CLICK = "defer_steam_click"
    SYNTHESIZE_STEAM_CLICK = "synthesize_steam_click"
    SCHEDULE_POST_VERIFY = "schedule_post_verify"
    CLOSED = "closed"
    STILL_OPEN_CHECK_DIALOG = "still_open_check_dialog"
    ABORT_NO_TARGET = "abort_no_target"
    ABORT_WINDOW_CHANGED = "abort_window_changed"
    ABORT_UNSUPPORTED = "abort_unsupported"
    ABORT_PERMISSION_DENIED = "abort_permission_denied"


@dataclass(frozen=True)
class CloseDecision:
    action: CloseAction
    reason: str
    delay_seconds: float = 0.0
    click_point: Optional[Tuple[float, float]] = None
    target_pid: Optional[int] = None
    target_window_id: Optional[str] = None


@dataclass
class _CapturedTarget:
    pid: int
    window_id: str
    frame: Rect


class WindowCloseGuard:
    """Safe window-closing state machine with macOS 27 quirk workarounds."""

    FULLSCREEN_EXIT_DELAY = 0.65
    STEAM_HITTEST_DELAY = 0.15
    POST_VERIFY_DELAY = 0.45

    STEAM_HELPER_BUNDLE = "com.valvesoftware.steam.helper"
    STEAM_MIN_WIDTH = 800.0
    STEAM_MIN_HEIGHT = 450.0
    STEAM_CLOSE_OFFSET_X = 18.0
    STEAM_CLOSE_OFFSET_Y = 16.0

    QQ_BUNDLE = "com.tencent.qq"
    QQ_BUGGY_VERSION = "7.0.6"
    QQ_LOGIN_WIDTH = 320.0
    QQ_LOGIN_HEIGHT = 460.0

    def __init__(self) -> None:
        self._captured: Optional[_CapturedTarget] = None
        self._pending_fullscreen_target: Optional[_CapturedTarget] = None
        self._pending_steam_target: Optional[_CapturedTarget] = None

    @property
    def captured_target(self) -> Optional[_CapturedTarget]:
        return self._captured

    def reset(self) -> None:
        self._captured = None
        self._pending_fullscreen_target = None
        self._pending_steam_target = None

    def capture(self, snapshot: Optional[WindowSnapshot]) -> bool:
        """Capture the frontmost standard window when the corner bar opens."""
        self.reset()
        if snapshot is None or snapshot.sleeping or snapshot.locked or not snapshot.is_frontmost:
            return False
        if not self._is_valid_standard_window(snapshot):
            return False
        self._captured = _CapturedTarget(
            pid=snapshot.pid,
            window_id=snapshot.window_id,
            frame=snapshot.frame,
        )
        return True

    @staticmethod
    def _is_valid_standard_window(s: WindowSnapshot) -> bool:
        return (
            s.subrole == "AXStandardWindow"
            and not s.is_minimized
            and not s.is_modal
        )

    def _matches_captured(self, s: Optional[WindowSnapshot], ref: Optional[_CapturedTarget]) -> bool:
        if s is None or ref is None:
            return False
        if s.sleeping or s.locked or not s.is_frontmost:
            return False
        if s.pid != ref.pid or s.window_id != ref.window_id:
            return False
        return self._is_valid_standard_window(s)

    def is_qq_buggy_login_window(self, s: WindowSnapshot) -> bool:
        return (
            s.bundle_id == self.QQ_BUNDLE
            and s.app_version == self.QQ_BUGGY_VERSION
            and not s.is_fullscreen
            and not s.is_modal
            and s.is_main
            and s.title == "QQ"
            and s.frame.width == self.QQ_LOGIN_WIDTH
            and s.frame.height == self.QQ_LOGIN_HEIGHT
        )

    def request_close(self, current: Optional[WindowSnapshot]) -> CloseDecision:
        """Evaluate initial close request against the previously captured window."""
        if self._captured is None:
            return CloseDecision(CloseAction.ABORT_NO_TARGET, "未捕获目标窗口")

        if not self._matches_captured(current, self._captured):
            return CloseDecision(CloseAction.ABORT_WINDOW_CHANGED, "窗口已切换，请重新选择")

        assert current is not None

        # 1. QQ 7.0.6 login window crashes on AXCloseButton AXPress -> minimize instead.
        if self.is_qq_buggy_login_window(current):
            return CloseDecision(
                CloseAction.MINIMIZE_INSTEAD,
                "QQ 7.0.6 登录窗直接关闭会闪退，已改最小化",
                target_pid=current.pid,
                target_window_id=current.window_id,
            )

        # 2. Accessibility permission denied check.
        if current.close_button_error == AXErrorCode.API_DISABLED:
            return CloseDecision(CloseAction.ABORT_PERMISSION_DENIED, "请检查辅助功能授权")

        # 3. Steam normal main window lacks AXCloseButton (-25212).
        if (
            not current.close_button_present
            and current.close_button_error == AXErrorCode.ATTRIBUTE_UNSUPPORTED
            and current.bundle_id == self.STEAM_HELPER_BUNDLE
        ):
            self._pending_steam_target = _CapturedTarget(
                pid=current.pid,
                window_id=current.window_id,
                frame=current.frame,
            )
            return CloseDecision(
                CloseAction.DEFER_STEAM_CLICK,
                "等待控制浮条退出命中树后点击 Steam 自绘关闭键",
                delay_seconds=self.STEAM_HITTEST_DELAY,
                target_pid=current.pid,
                target_window_id=current.window_id,
            )

        if not current.close_button_present:
            return CloseDecision(CloseAction.ABORT_UNSUPPORTED, "当前窗口不支持关闭操作")

        # 4. Fullscreen window with disabled AXCloseButton: exit fullscreen first.
        if current.close_button_enabled is False:
            if (
                not current.is_fullscreen
                or self._pending_fullscreen_target is not None
                or not current.fullscreen_settable
            ):
                return CloseDecision(CloseAction.ABORT_UNSUPPORTED, "关闭按钮不可用且无法退出全屏")
            self._pending_fullscreen_target = self._captured
            return CloseDecision(
                CloseAction.EXIT_FULLSCREEN_AND_DEFER,
                "全屏下关闭键禁用，先退全屏并延迟二次校验",
                delay_seconds=self.FULLSCREEN_EXIT_DELAY,
                target_pid=current.pid,
                target_window_id=current.window_id,
            )

        # 5. Standard enabled close button.
        return CloseDecision(
            CloseAction.PRESS_CLOSE_BUTTON,
            "直接执行 AXCloseButton AXPress",
            target_pid=current.pid,
            target_window_id=current.window_id,
        )

    def complete_after_fullscreen_exit(self, current: Optional[WindowSnapshot]) -> CloseDecision:
        """Second-stage verification after the 0.65s fullscreen exit delay."""
        pending = self._pending_fullscreen_target
        self._pending_fullscreen_target = None

        if pending is None or pending is not self._captured:
            return CloseDecision(CloseAction.ABORT_WINDOW_CHANGED, "挂起的退全屏目标已失效")

        if not self._matches_captured(current, pending):
            return CloseDecision(CloseAction.ABORT_WINDOW_CHANGED, "退全屏期间窗口已切换，已取消关闭防误关")

        assert current is not None

        if current.is_fullscreen:
            return CloseDecision(CloseAction.ABORT_UNSUPPORTED, "窗口仍处于全屏状态，取消关闭")

        if not current.close_button_present or current.close_button_enabled is not True:
            return CloseDecision(CloseAction.ABORT_UNSUPPORTED, "退全屏后关闭按钮仍不可用")

        return CloseDecision(
            CloseAction.PRESS_CLOSE_BUTTON,
            "退全屏二次校验通过，执行 AXCloseButton AXPress",
            target_pid=current.pid,
            target_window_id=current.window_id,
        )

    def complete_steam_close(
        self,
        current: Optional[WindowSnapshot],
        hit_window_id: Optional[str],
    ) -> CloseDecision:
        """Verify Steam main window geometry & hit-test before clicking its custom red dot."""
        pending = self._pending_steam_target
        self._pending_steam_target = None

        if not self._matches_captured(current, pending):
            return CloseDecision(CloseAction.ABORT_WINDOW_CHANGED, "Steam 窗口已切换或失去焦点")

        assert current is not None and pending is not None

        if (
            current.bundle_id != self.STEAM_HELPER_BUNDLE
            or current.title != "Steam"
            or not current.is_main
            or current.is_fullscreen
            or current.is_modal
        ):
            return CloseDecision(CloseAction.ABORT_UNSUPPORTED, "不符合 Steam 普通主窗特征")

        f = current.frame
        if f.width < self.STEAM_MIN_WIDTH or f.height < self.STEAM_MIN_HEIGHT:
            return CloseDecision(CloseAction.ABORT_UNSUPPORTED, "Steam 窗口尺寸小于主窗阈值")

        if f != pending.frame:
            return CloseDecision(CloseAction.ABORT_WINDOW_CHANGED, "Steam 窗口几何在延迟期间发生变化")

        if hit_window_id != current.window_id:
            return CloseDecision(CloseAction.ABORT_WINDOW_CHANGED, "目标点击坐标被其他窗口遮挡")

        return CloseDecision(
            CloseAction.SYNTHESIZE_STEAM_CLICK,
            "合成点击 Steam 自绘关闭键（关窗保留后台）",
            delay_seconds=self.POST_VERIFY_DELAY,
            click_point=(f.x + self.STEAM_CLOSE_OFFSET_X, f.y + self.STEAM_CLOSE_OFFSET_Y),
            target_pid=current.pid,
            target_window_id=current.window_id,
        )

    def handle_press_result(
        self,
        ax_error_code: int,
        process_terminated: bool,
        display_transitioning: bool = False,
    ) -> CloseDecision:
        """Handle AXPress return code without ever pressing twice on timeout/exit."""
        if ax_error_code == AXErrorCode.SUCCESS:
            return CloseDecision(CloseAction.CLOSED, "窗口关闭指令已确认")

        if ax_error_code in (AXErrorCode.CANNOT_COMPLETE, AXErrorCode.INVALID_UI_ELEMENT):
            if process_terminated:
                return CloseDecision(CloseAction.CLOSED, "应用已随关窗退出，无需重试")
            return CloseDecision(
                CloseAction.SCHEDULE_POST_VERIFY,
                "未收到 AX 应答，禁止重复按压，延迟核验窗口是否已关",
                delay_seconds=self.POST_VERIFY_DELAY,
            )

        category = classify_ax_error(ax_error_code, display_transitioning=display_transitioning)
        if category == ErrorCategory.PERMISSION_REQUIRED:
            return CloseDecision(CloseAction.ABORT_PERMISSION_DENIED, "请检查辅助功能授权")
        return CloseDecision(CloseAction.ABORT_UNSUPPORTED, f"关闭失败 (AXError={ax_error_code})")

    @staticmethod
    def verify_post_close(still_in_ax_windows: bool, process_terminated: bool) -> CloseDecision:
        if process_terminated or not still_in_ax_windows:
            return CloseDecision(CloseAction.CLOSED, "后置核验确认窗口已关闭")
        return CloseDecision(CloseAction.STILL_OPEN_CHECK_DIALOG, "窗口仍在，请检查弹窗")
