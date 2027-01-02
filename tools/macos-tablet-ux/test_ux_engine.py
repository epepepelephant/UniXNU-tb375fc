#!/usr/bin/env python3
"""Host-side unit tests for TB375FC macOS 27 UX engines (stdlib unittest only)."""

import unittest

from tb375fc_ux_engine import (
    AXErrorCode,
    BottomGestureFSM,
    CloseAction,
    ErrorCategory,
    GestureEventKind,
    GestureType,
    Rect,
    WindowCloseGuard,
    WindowSnapshot,
    classify_ax_error,
    compute_keyboard_avoidance_rect,
    compute_stage_workspace,
)


class TestBottomGestureFSM(unittest.TestCase):
    """Tests covering all 9 gestures, threshold re-timing, and release locking."""

    def setUp(self) -> None:
        # TB375FC 2944x1840 @ 2x landscape -> 1472x920 pt, 1/3 threshold = 307 pt.
        self.fsm = BottomGestureFSM(screen_height_pt=920.0)
        self.assertEqual(self.fsm.switcher_threshold, 307.0)

    def test_01_single_tap_fires_after_double_tap_window(self) -> None:
        self.fsm.on_press(736, 10, 1.00)
        rel = self.fsm.on_release(738, 12, 1.08)
        self.assertEqual(rel.kind, GestureEventKind.NONE)

        # Still inside 0.30s double-tap window -> must not fire yet.
        early = self.fsm.poll_timers(1.30)
        self.assertEqual(early.kind, GestureEventKind.NONE)

        # After 0.30s -> triggers tap ("shelf").
        fired = self.fsm.poll_timers(1.39)
        self.assertEqual(fired.kind, GestureEventKind.TRIGGER)
        self.assertEqual(fired.gesture, GestureType.TAP)
        self.assertEqual(fired.action, "shelf")

    def test_02_double_tap_cancels_single_tap_and_triggers_keyboard(self) -> None:
        self.fsm.on_press(736, 10, 1.00)
        self.fsm.on_release(736, 10, 1.06)

        # Second tap within 0.30s and within (42, 24) pt.
        self.fsm.on_press(750, 14, 1.25)
        out = self.fsm.on_release(751, 14, 1.31)
        self.assertEqual(out.kind, GestureEventKind.TRIGGER)
        self.assertEqual(out.gesture, GestureType.DOUBLE_TAP)
        self.assertEqual(out.action, "keyboard")

        # Pending single-tap timer must have been cancelled.
        self.assertEqual(self.fsm.poll_timers(2.00).kind, GestureEventKind.NONE)

    def test_03_long_press_triggers_stage(self) -> None:
        self.fsm.on_press(736, 10, 1.00)
        self.fsm.on_drag(739, 13, 1.30)
        out = self.fsm.on_release(740, 14, 1.70)
        self.assertEqual(out.kind, GestureEventKind.TRIGGER)
        self.assertEqual(out.gesture, GestureType.LONG_PRESS)
        self.assertEqual(out.action, "stage")

    def test_04_four_way_swipes_up_down_left_right(self) -> None:
        cases = [
            ((736, 10), (736, 90), GestureType.UP, "desktop"),
            ((736, 30), (736, 5), GestureType.DOWN, "dismiss"),
            ((736, 10), (660, 15), GestureType.LEFT, "next"),
            ((736, 10), (810, 14), GestureType.RIGHT, "previous"),
        ]
        t = 1.0
        for (x0, y0), (x1, y1), expected_gesture, expected_action in cases:
            self.fsm.on_press(x0, y0, t)
            self.fsm.on_drag(x1, y1, t + 0.05)
            out = self.fsm.on_release(x1, y1, t + 0.10)
            self.assertEqual(out.kind, GestureEventKind.TRIGGER)
            self.assertEqual(out.gesture, expected_gesture)
            self.assertEqual(out.action, expected_action)
            t += 1.0

    def test_05_swipe_up_and_hold_below_threshold_triggers_hold_on_release(self) -> None:
        self.fsm.on_press(736, 10, 1.00)
        self.fsm.on_drag(736, 120, 1.05)  # dy = 110 (< 307)
        # Timer expires at 1.05 + 0.28 = 1.33 -> shows hold hint, does NOT consume touch.
        hint = self.fsm.poll_timers(1.34)
        self.assertEqual(hint.kind, GestureEventKind.HINT)
        self.assertEqual(hint.gesture, GestureType.HOLD)
        self.assertEqual(hint.action, "shelf")
        self.assertFalse(hint.consumed_touch)

        # Releasing within 8 pt deadzone triggers HOLD.
        out = self.fsm.on_release(739, 122, 1.40)
        self.assertEqual(out.kind, GestureEventKind.TRIGGER)
        self.assertEqual(out.gesture, GestureType.HOLD)
        self.assertEqual(out.action, "shelf")

    def test_06_cross_one_third_threshold_within_8pt_resets_pause_timer(self) -> None:
        # threshold = 307, start_y = 10 -> threshold y = 317.
        self.fsm.on_press(736, 10, 1.00)
        # Pause just below threshold: dy = 304 (y = 314).
        self.fsm.on_drag(736, 314, 1.10)
        # 0.25s later, finger nudges +5 pt to y = 319 (dy = 309 >= 307),
        # which is STILL inside the 8 pt jitter radius, but crossed the 1/3 line!
        self.fsm.on_drag(736, 319, 1.35)

        # At 1.39 (0.29s after 1.10, but only 0.04s after crossing at 1.35),
        # switcher MUST NOT fire yet because crossing re-timed the 0.28s window!
        early = self.fsm.poll_timers(1.39)
        self.assertEqual(early.kind, GestureEventKind.NONE)

        # At 1.64 (0.29s after crossing at 1.35), switcher MUST fire immediately.
        fired = self.fsm.poll_timers(1.64)
        self.assertEqual(fired.kind, GestureEventKind.TRIGGER)
        self.assertEqual(fired.gesture, GestureType.SWITCHER)
        self.assertEqual(fired.action, "switcher")
        self.assertTrue(fired.consumed_touch)

    def test_07_switcher_immediate_trigger_locks_release_preventing_reentry(self) -> None:
        self.fsm.on_press(736, 10, 1.00)
        self.fsm.on_drag(736, 350, 1.10)  # dy = 340 >= 307
        fired = self.fsm.poll_timers(1.39)
        self.assertEqual(fired.kind, GestureEventKind.TRIGGER)
        self.assertEqual(fired.gesture, GestureType.SWITCHER)
        self.assertTrue(fired.consumed_touch)
        self.assertFalse(self.fsm.has_active_touch)

        # Subsequent drag and release events must be ignored completely (no re-entry).
        self.assertEqual(self.fsm.on_drag(736, 360, 1.45).kind, GestureEventKind.NONE)
        self.assertEqual(self.fsm.on_release(736, 360, 1.50).kind, GestureEventKind.NONE)

    def test_08_upward_retreat_cancels_gesture(self) -> None:
        self.fsm.on_press(736, 10, 1.00)
        self.fsm.on_drag(736, 130, 1.05)  # peak dy = 120
        # Pull back by 40 pt (>= max(22, 120 * 0.30 = 36)) -> retreat!
        self.fsm.on_drag(736, 90, 1.12)
        out = self.fsm.on_release(736, 90, 1.18)
        self.assertEqual(out.kind, GestureEventKind.HIDE_HINT)
        self.assertEqual(out.action, "")

    def test_09_moved_out_and_back_to_origin_does_not_trigger_tap(self) -> None:
        self.fsm.on_press(736, 10, 1.00)
        self.fsm.on_drag(760, 10, 1.05)  # |dx| = 24 > 12 -> moved = True
        out = self.fsm.on_release(737, 11, 1.12)
        self.assertEqual(out.kind, GestureEventKind.HIDE_HINT)
        # Ensure no pending tap was armed.
        self.assertEqual(self.fsm.poll_timers(2.00).kind, GestureEventKind.NONE)

    def test_10_locked_screen_only_allows_upward_keyboard_swipe(self) -> None:
        # Locked horizontal swipe -> blocked.
        self.fsm.on_press(736, 10, 1.00, locked=True)
        self.fsm.on_drag(820, 10, 1.05, locked=True)
        blocked = self.fsm.on_release(820, 10, 1.10, locked=True)
        self.assertEqual(blocked.kind, GestureEventKind.HIDE_HINT)

        # Locked upward swipe >= 46 pt -> keyboard.
        self.fsm.on_press(736, 10, 2.00, locked=True)
        self.fsm.on_drag(740, 70, 2.05, locked=True)
        allowed = self.fsm.on_release(740, 70, 2.10, locked=True)
        self.assertEqual(allowed.kind, GestureEventKind.TRIGGER)
        self.assertEqual(allowed.action, "keyboard")


class TestWindowCloseGuard(unittest.TestCase):
    """Tests covering fullscreen exit+recheck, Steam, QQ 7.0.6, and dock-exit errors."""

    def setUp(self) -> None:
        self.guard = WindowCloseGuard()

    def test_11_normal_window_direct_close(self) -> None:
        win = WindowSnapshot(pid=101, window_id="w-safari-1", bundle_id="com.apple.Safari", title="Start Page")
        self.assertTrue(self.guard.capture(win))
        decision = self.guard.request_close(win)
        self.assertEqual(decision.action, CloseAction.PRESS_CLOSE_BUTTON)
        self.assertEqual(decision.target_window_id, "w-safari-1")

    def test_12_fullscreen_disabled_close_exits_fullscreen_then_rechecks_and_closes(self) -> None:
        fs_win = WindowSnapshot(
            pid=202,
            window_id="w-notes-1",
            bundle_id="com.apple.Notes",
            title="Notes",
            is_fullscreen=True,
            close_button_present=True,
            close_button_enabled=False,
        )
        self.assertTrue(self.guard.capture(fs_win))
        step1 = self.guard.request_close(fs_win)
        self.assertEqual(step1.action, CloseAction.EXIT_FULLSCREEN_AND_DEFER)
        self.assertAlmostEqual(step1.delay_seconds, 0.65)

        # After 0.65s: same window is now non-fullscreen and close button is enabled.
        windowed_same = WindowSnapshot(
            pid=202,
            window_id="w-notes-1",
            bundle_id="com.apple.Notes",
            title="Notes",
            is_fullscreen=False,
            close_button_present=True,
            close_button_enabled=True,
        )
        step2 = self.guard.complete_after_fullscreen_exit(windowed_same)
        self.assertEqual(step2.action, CloseAction.PRESS_CLOSE_BUTTON)

    def test_13_fullscreen_exit_aborts_if_user_switched_window(self) -> None:
        fs_win = WindowSnapshot(
            pid=202,
            window_id="w-notes-1",
            bundle_id="com.apple.Notes",
            title="Notes",
            is_fullscreen=True,
            close_button_present=True,
            close_button_enabled=False,
        )
        self.guard.capture(fs_win)
        self.assertEqual(self.guard.request_close(fs_win).action, CloseAction.EXIT_FULLSCREEN_AND_DEFER)

        # User switched to another window during the 0.65s exit animation.
        other_win = WindowSnapshot(
            pid=303,
            window_id="w-xcode-1",
            bundle_id="com.apple.dt.Xcode",
            title="Project",
            is_fullscreen=False,
            close_button_present=True,
            close_button_enabled=True,
        )
        step2 = self.guard.complete_after_fullscreen_exit(other_win)
        self.assertEqual(step2.action, CloseAction.ABORT_WINDOW_CHANGED)

    def test_14_steam_main_window_synthesizes_custom_red_dot_click(self) -> None:
        steam = WindowSnapshot(
            pid=404,
            window_id="w-steam-main",
            bundle_id="com.valvesoftware.steam.helper",
            title="Steam",
            frame=Rect(180.0, 40.0, 1200.0, 780.0),
            close_button_present=False,
            close_button_enabled=None,
            close_button_error=AXErrorCode.ATTRIBUTE_UNSUPPORTED,
        )
        self.assertTrue(self.guard.capture(steam))
        step1 = self.guard.request_close(steam)
        self.assertEqual(step1.action, CloseAction.DEFER_STEAM_CLICK)
        self.assertAlmostEqual(step1.delay_seconds, 0.15)

        step2 = self.guard.complete_steam_close(steam, hit_window_id="w-steam-main")
        self.assertEqual(step2.action, CloseAction.SYNTHESIZE_STEAM_CLICK)
        self.assertEqual(step2.click_point, (198.0, 56.0))

    def test_15_steam_occluded_or_small_popup_aborts_safely(self) -> None:
        steam = WindowSnapshot(
            pid=404,
            window_id="w-steam-main",
            bundle_id="com.valvesoftware.steam.helper",
            title="Steam",
            frame=Rect(180.0, 40.0, 1200.0, 780.0),
            close_button_present=False,
            close_button_enabled=None,
            close_button_error=AXErrorCode.ATTRIBUTE_UNSUPPORTED,
        )
        self.guard.capture(steam)
        self.guard.request_close(steam)
        # Another window occludes (x+18, y+16).
        occluded = self.guard.complete_steam_close(steam, hit_window_id="w-other-overlay")
        self.assertEqual(occluded.action, CloseAction.ABORT_WINDOW_CHANGED)

        # Small Steam popup (< 800x450) must not trigger synthetic red-dot click.
        popup = WindowSnapshot(
            pid=404,
            window_id="w-steam-pop",
            bundle_id="com.valvesoftware.steam.helper",
            title="Steam",
            frame=Rect(400.0, 200.0, 500.0, 320.0),
            close_button_present=False,
            close_button_enabled=None,
            close_button_error=AXErrorCode.ATTRIBUTE_UNSUPPORTED,
        )
        self.guard.capture(popup)
        self.guard.request_close(popup)
        small = self.guard.complete_steam_close(popup, hit_window_id="w-steam-pop")
        self.assertEqual(small.action, CloseAction.ABORT_UNSUPPORTED)

    def test_16_qq_706_login_window_minimizes_instead_of_closing(self) -> None:
        qq_login = WindowSnapshot(
            pid=505,
            window_id="w-qq-login",
            bundle_id="com.tencent.qq",
            title="QQ",
            app_version="7.0.6",
            frame=Rect(576.0, 230.0, 320.0, 460.0),
        )
        self.guard.capture(qq_login)
        decision = self.guard.request_close(qq_login)
        self.assertEqual(decision.action, CloseAction.MINIMIZE_INSTEAD)

        # QQ main chat window (960x680) must still close normally.
        qq_chat = WindowSnapshot(
            pid=505,
            window_id="w-qq-chat",
            bundle_id="com.tencent.qq",
            title="QQ",
            app_version="7.0.6",
            frame=Rect(200.0, 100.0, 960.0, 680.0),
        )
        self.guard.capture(qq_chat)
        self.assertEqual(self.guard.request_close(qq_chat).action, CloseAction.PRESS_CLOSE_BUTTON)

    def test_17_axpress_timeout_never_double_presses_and_post_verifies(self) -> None:
        # Process already exited -> CLOSED immediately.
        res_exit = self.guard.handle_press_result(AXErrorCode.CANNOT_COMPLETE, process_terminated=True)
        self.assertEqual(res_exit.action, CloseAction.CLOSED)

        # Process still alive -> schedule 0.45s post-verify, never press twice.
        res_alive = self.guard.handle_press_result(AXErrorCode.CANNOT_COMPLETE, process_terminated=False)
        self.assertEqual(res_alive.action, CloseAction.SCHEDULE_POST_VERIFY)
        self.assertAlmostEqual(res_alive.delay_seconds, 0.45)

        # Window still present after 0.45s -> prompt user to check save dialog.
        verify = self.guard.verify_post_close(still_in_ax_windows=True, process_terminated=False)
        self.assertEqual(verify.action, CloseAction.STILL_OPEN_CHECK_DIALOG)

    def test_18_dock_exit_ax_error_classification_avoids_permission_false_positive(self) -> None:
        self.assertEqual(
            classify_ax_error(AXErrorCode.CANNOT_COMPLETE, display_transitioning=True),
            ErrorCategory.TRANSIENT_DISPLAY_RECONFIG,
        )
        self.assertEqual(
            classify_ax_error(AXErrorCode.API_DISABLED, display_transitioning=True),
            ErrorCategory.PERMISSION_REQUIRED,
        )

    def test_19_tb375fc_keyboard_avoidance_and_stage_workspace(self) -> None:
        # TB375FC 2x landscape visible area: 1472x895 (25 pt menu bar).
        visible = Rect(0.0, 25.0, 1472.0, 895.0)
        keyboard = Rect(336.0, 560.0, 800.0, 340.0)
        avoid = compute_keyboard_avoidance_rect(visible, keyboard, gap=16.0)
        self.assertIsNotNone(avoid)
        assert avoid is not None
        # Largest non-overlapping region is above the keyboard: 1472 x (560 - 25 - 16 = 519).
        self.assertEqual((avoid.x, avoid.y, avoid.width, avoid.height), (0.0, 25.0, 1472.0, 519.0))

        # Stage Manager workspace on TB375FC 2x (1472 pt wide): gutter capped at 180 pt.
        stage_rect = compute_stage_workspace(1472.0, visible, bundle_id="com.bilibili.bilibiliPC")
        self.assertEqual((stage_rect.x, stage_rect.width), (180.0, 1292.0))


if __name__ == "__main__":
    unittest.main(verbosity=2)
