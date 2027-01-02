/*
 * Host-side unit test suite for TB375FC Stage 0 Dual-Boot Picker State Machine.
 * Compiles cleanly with: -Wall -Wextra -Werror -std=c99
 */

#include "stage0_picker.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct test_harness {
    uint32_t pet_count;
    uint64_t last_pet_ms;
    uint64_t max_pet_gap_ms;
    bool has_pet;

    uint32_t redraw_count;
    stage0_view_model_t last_view;

    uint32_t probe_calls;
    uint32_t probe_succeed_on_attempt; /* 0 = always fail, 1-based attempt index to succeed */
} test_harness_t;

static void harness_reset(test_harness_t *h) {
    memset(h, 0, sizeof(*h));
}

static void on_pet_watchdog(void *user_ctx, uint64_t now_ms) {
    test_harness_t *h = (test_harness_t *)user_ctx;
    if (h->has_pet && now_ms >= h->last_pet_ms) {
        uint64_t gap = now_ms - h->last_pet_ms;
        if (gap > h->max_pet_gap_ms) {
            h->max_pet_gap_ms = gap;
        }
    }
    h->has_pet = true;
    h->last_pet_ms = now_ms;
    h->pet_count += 1u;
}

static void on_redraw(void *user_ctx, const stage0_view_model_t *view) {
    test_harness_t *h = (test_harness_t *)user_ctx;
    h->redraw_count += 1u;
    h->last_view = *view;
}

static bool on_probe_touch(void *user_ctx, uint32_t attempt_index) {
    test_harness_t *h = (test_harness_t *)user_ctx;
    h->probe_calls += 1u;
    if (h->probe_succeed_on_attempt == 0u) {
        return false;
    }
    return (attempt_index + 1u) >= h->probe_succeed_on_attempt;
}

static stage0_picker_callbacks_t make_callbacks(test_harness_t *h) {
    stage0_picker_callbacks_t cb;
    cb.pet_watchdog = on_pet_watchdog;
    cb.redraw = on_redraw;
    cb.probe_touch = NULL;
    cb.user_ctx = h;
    return cb;
}

static void advance_ms(stage0_picker_t *p, uint32_t total_ms, uint32_t step_ms) {
    uint32_t elapsed = 0u;
    while (elapsed < total_ms) {
        uint32_t chunk = step_ms;
        if (total_ms - elapsed < chunk) {
            chunk = total_ms - elapsed;
        }
        (void)stage0_picker_tick(p, chunk);
        elapsed += chunk;
    }
}

static void press_and_release_key(stage0_picker_t *p,
                                  uint32_t key_mask,
                                  uint32_t hold_ms) {
    (void)stage0_picker_set_key_state(p, key_mask);
    advance_ms(p, hold_ms, 25u);
    (void)stage0_picker_set_key_state(p, STAGE0_KEY_NONE);
    advance_ms(p, 25u, 25u);
}

#define ASSERT_TRUE(cond)                                                     \
    do {                                                                      \
        if (!(cond)) {                                                        \
            fprintf(stderr, "  FAIL at %s:%d: %s\n", __FILE__, __LINE__,      \
                    #cond);                                                   \
            return false;                                                     \
        }                                                                     \
    } while (0)

#define ASSERT_EQ_U32(actual, expected)                                       \
    do {                                                                      \
        uint32_t _a = (uint32_t)(actual);                                     \
        uint32_t _e = (uint32_t)(expected);                                   \
        if (_a != _e) {                                                       \
            fprintf(stderr, "  FAIL at %s:%d: %s == %u (expected %u)\n",      \
                    __FILE__, __LINE__, #actual, _a, _e);                     \
            return false;                                                     \
        }                                                                     \
    } while (0)

#define ASSERT_EQ_U64(actual, expected)                                       \
    do {                                                                      \
        uint64_t _a = (uint64_t)(actual);                                     \
        uint64_t _e = (uint64_t)(expected);                                   \
        if (_a != _e) {                                                       \
            fprintf(stderr, "  FAIL at %s:%d: %s == %llu (expected %llu)\n",  \
                    __FILE__, __LINE__, #actual,                              \
                    (unsigned long long)_a, (unsigned long long)_e);          \
            return false;                                                     \
        }                                                                     \
    } while (0)

/* 1. Cold boot with no input times out at 5s and boots stock Android. */
static bool test_cold_boot_5s_timeout_boots_android(void) {
    stage0_picker_config_t cfg;
    stage0_picker_t p;
    test_harness_t h;
    stage0_picker_callbacks_t cb;

    harness_reset(&h);
    cb = make_callbacks(&h);
    stage0_picker_default_config(&cfg);

    ASSERT_TRUE(stage0_picker_init(&p, &cfg, &cb));
    ASSERT_EQ_U32(stage0_picker_get_state(&p), STAGE0_STATE_MENU);
    ASSERT_EQ_U32(stage0_picker_get_action(&p), STAGE0_ACTION_NONE);
    ASSERT_EQ_U32(stage0_picker_get_selected_target(&p), STAGE0_PICKER_TARGET_ANDROID);
    ASSERT_EQ_U32(h.pet_count, 1u);
    ASSERT_EQ_U32(h.redraw_count, 1u);

    advance_ms(&p, 4975u, 25u);
    ASSERT_EQ_U32(stage0_picker_get_action(&p), STAGE0_ACTION_NONE);
    ASSERT_EQ_U32(stage0_picker_get_state(&p), STAGE0_STATE_MENU);

    advance_ms(&p, 25u, 25u);
    ASSERT_EQ_U32(stage0_picker_get_state(&p), STAGE0_STATE_DECIDED);
    ASSERT_EQ_U32(stage0_picker_get_action(&p), STAGE0_ACTION_BOOT_ANDROID);
    ASSERT_EQ_U32(p.reason, STAGE0_REASON_TIMEOUT_DEFAULT);
    ASSERT_TRUE(h.pet_count >= 5u);
    ASSERT_TRUE(h.redraw_count >= 5u);
    return true;
}

/* 2. Custom 15s timeout variant (timeout15s image configuration). */
static bool test_custom_15s_timeout_variant(void) {
    stage0_picker_config_t cfg;
    stage0_picker_t p;
    test_harness_t h;
    stage0_picker_callbacks_t cb;

    harness_reset(&h);
    cb = make_callbacks(&h);
    stage0_picker_default_config(&cfg);
    cfg.timeout_ms = 15000u;

    ASSERT_TRUE(stage0_picker_init(&p, &cfg, &cb));
    ASSERT_EQ_U32(h.last_view.countdown_remaining_sec, 15u);

    advance_ms(&p, 5000u, 50u);
    ASSERT_EQ_U32(stage0_picker_get_action(&p), STAGE0_ACTION_NONE);
    ASSERT_EQ_U32(h.last_view.countdown_remaining_sec, 10u);

    advance_ms(&p, 9950u, 50u);
    ASSERT_EQ_U32(stage0_picker_get_action(&p), STAGE0_ACTION_NONE);

    advance_ms(&p, 50u, 50u);
    ASSERT_EQ_U32(stage0_picker_get_action(&p), STAGE0_ACTION_BOOT_ANDROID);
    ASSERT_EQ_U32(p.reason, STAGE0_REASON_TIMEOUT_DEFAULT);
    ASSERT_TRUE(h.pet_count >= 15u);
    return true;
}

/* 3. Volume down/up navigation and wraparound at boundaries. */
static bool test_volume_keys_navigation_and_wraparound(void) {
    stage0_picker_config_t cfg;
    stage0_picker_t p;
    test_harness_t h;
    stage0_picker_callbacks_t cb;

    harness_reset(&h);
    cb = make_callbacks(&h);
    stage0_picker_default_config(&cfg);

    ASSERT_TRUE(stage0_picker_init(&p, &cfg, &cb));
    ASSERT_EQ_U32(stage0_picker_get_selected_target(&p), STAGE0_PICKER_TARGET_ANDROID);

    /* Down: Android -> macOS -> Bootloader -> wrap to Android */
    press_and_release_key(&p, STAGE0_KEY_VOL_DOWN, 75u);
    ASSERT_EQ_U32(stage0_picker_get_selected_target(&p), STAGE0_PICKER_TARGET_MACOS);

    press_and_release_key(&p, STAGE0_KEY_VOL_DOWN, 75u);
    ASSERT_EQ_U32(stage0_picker_get_selected_target(&p), STAGE0_PICKER_TARGET_BOOTLOADER);

    press_and_release_key(&p, STAGE0_KEY_VOL_DOWN, 75u);
    ASSERT_EQ_U32(stage0_picker_get_selected_target(&p), STAGE0_PICKER_TARGET_ANDROID);

    /* Up from index 0 wraps to last item (Bootloader), then back to macOS */
    press_and_release_key(&p, STAGE0_KEY_VOL_UP, 75u);
    ASSERT_EQ_U32(stage0_picker_get_selected_target(&p), STAGE0_PICKER_TARGET_BOOTLOADER);

    press_and_release_key(&p, STAGE0_KEY_VOL_UP, 75u);
    ASSERT_EQ_U32(stage0_picker_get_selected_target(&p), STAGE0_PICKER_TARGET_MACOS);
    ASSERT_EQ_U32(stage0_picker_get_action(&p), STAGE0_ACTION_NONE);
    return true;
}

/* 4. Any valid key press cancels the auto-boot countdown. */
static bool test_any_valid_key_cancels_auto_countdown(void) {
    stage0_picker_config_t cfg;
    stage0_picker_t p;
    test_harness_t h;
    stage0_picker_callbacks_t cb;

    harness_reset(&h);
    cb = make_callbacks(&h);
    stage0_picker_default_config(&cfg);

    ASSERT_TRUE(stage0_picker_init(&p, &cfg, &cb));
    advance_ms(&p, 1000u, 25u);
    ASSERT_TRUE(p.countdown_active);

    press_and_release_key(&p, STAGE0_KEY_VOL_DOWN, 75u);
    ASSERT_TRUE(!p.countdown_active);
    ASSERT_EQ_U32(p.countdown_remaining_ms, 0u);
    ASSERT_TRUE(!h.last_view.countdown_active);

    /* Even after waiting 20s, menu remains open and never auto-boots. */
    advance_ms(&p, 20000u, 100u);
    ASSERT_EQ_U32(stage0_picker_get_state(&p), STAGE0_STATE_MENU);
    ASSERT_EQ_U32(stage0_picker_get_action(&p), STAGE0_ACTION_NONE);
    return true;
}

/* 5. Key debounce ignores brief glitches without changing selection or cancelling countdown. */
static bool test_key_debounce_ignores_short_glitch(void) {
    stage0_picker_config_t cfg;
    stage0_picker_t p;
    test_harness_t h;
    stage0_picker_callbacks_t cb;

    harness_reset(&h);
    cb = make_callbacks(&h);
    stage0_picker_default_config(&cfg);
    cfg.debounce_ms = 50u;

    ASSERT_TRUE(stage0_picker_init(&p, &cfg, &cb));

    /* 25ms glitch (< 50ms debounce) */
    (void)stage0_picker_set_key_state(&p, STAGE0_KEY_VOL_DOWN);
    advance_ms(&p, 25u, 25u);
    (void)stage0_picker_set_key_state(&p, STAGE0_KEY_NONE);
    advance_ms(&p, 25u, 25u);

    ASSERT_EQ_U32(stage0_picker_get_selected_target(&p), STAGE0_PICKER_TARGET_ANDROID);
    ASSERT_TRUE(p.countdown_active);

    /* Another 40ms glitch on Power (< 50ms debounce) must not confirm boot */
    (void)stage0_picker_set_key_state(&p, STAGE0_KEY_POWER);
    advance_ms(&p, 40u, 20u);
    (void)stage0_picker_set_key_state(&p, STAGE0_KEY_NONE);
    ASSERT_EQ_U32(stage0_picker_get_action(&p), STAGE0_ACTION_NONE);
    ASSERT_TRUE(p.countdown_active);
    return true;
}

/* 6. Holding a key continuously triggers only once until all keys are released. */
static bool test_long_press_prevents_repeat_trigger(void) {
    stage0_picker_config_t cfg;
    stage0_picker_t p;
    test_harness_t h;
    stage0_picker_callbacks_t cb;

    harness_reset(&h);
    cb = make_callbacks(&h);
    stage0_picker_default_config(&cfg);
    cfg.debounce_ms = 50u;

    ASSERT_TRUE(stage0_picker_init(&p, &cfg, &cb));

    /* Hold VOL_DOWN for 3 full seconds: must move only once (Android -> macOS). */
    (void)stage0_picker_set_key_state(&p, STAGE0_KEY_VOL_DOWN);
    advance_ms(&p, 3000u, 25u);
    ASSERT_EQ_U32(stage0_picker_get_selected_target(&p), STAGE0_PICKER_TARGET_MACOS);

    /* Adding POWER while VOL_DOWN is still held must stay latched and not confirm. */
    (void)stage0_picker_set_key_state(&p, STAGE0_KEY_VOL_DOWN | STAGE0_KEY_POWER);
    advance_ms(&p, 500u, 25u);
    ASSERT_EQ_U32(stage0_picker_get_action(&p), STAGE0_ACTION_NONE);

    /* Release all keys, then press VOL_DOWN again: now advances to Bootloader. */
    (void)stage0_picker_set_key_state(&p, STAGE0_KEY_NONE);
    advance_ms(&p, 25u, 25u);
    press_and_release_key(&p, STAGE0_KEY_VOL_DOWN, 75u);
    ASSERT_EQ_U32(stage0_picker_get_selected_target(&p), STAGE0_PICKER_TARGET_BOOTLOADER);
    return true;
}

/* 7. Power key confirms launching macOS (BootShim -> UEFI). */
static bool test_power_key_confirms_macos(void) {
    stage0_picker_config_t cfg;
    stage0_picker_t p;
    test_harness_t h;
    stage0_picker_callbacks_t cb;

    harness_reset(&h);
    cb = make_callbacks(&h);
    stage0_picker_default_config(&cfg);

    ASSERT_TRUE(stage0_picker_init(&p, &cfg, &cb));
    press_and_release_key(&p, STAGE0_KEY_VOL_DOWN, 75u);
    ASSERT_EQ_U32(stage0_picker_get_selected_target(&p), STAGE0_PICKER_TARGET_MACOS);

    press_and_release_key(&p, STAGE0_KEY_POWER, 75u);
    ASSERT_EQ_U32(stage0_picker_get_state(&p), STAGE0_STATE_DECIDED);
    ASSERT_EQ_U32(stage0_picker_get_action(&p), STAGE0_ACTION_BOOT_MACOS);
    ASSERT_EQ_U32(p.reason, STAGE0_REASON_USER_KEY_CONFIRM);
    return true;
}

/* 8. Optional Recovery and Bootloader slots can be selected and confirmed. */
static bool test_optional_recovery_and_bootloader_targets(void) {
    stage0_picker_config_t cfg;
    stage0_picker_t p;
    test_harness_t h;
    stage0_picker_callbacks_t cb;

    harness_reset(&h);
    cb = make_callbacks(&h);
    stage0_picker_default_config(&cfg);
    cfg.item_count = 4u;
    cfg.items[3].target = STAGE0_PICKER_TARGET_RECOVERY;
    cfg.items[3].touch_rect.x = 200;
    cfg.items[3].touch_rect.y = 1120;
    cfg.items[3].touch_rect.width = 1200;
    cfg.items[3].touch_rect.height = 180;

    ASSERT_TRUE(stage0_picker_init(&p, &cfg, &cb));

    /* VolUp wraps directly to index 3 (Recovery) */
    press_and_release_key(&p, STAGE0_KEY_VOL_UP, 75u);
    ASSERT_EQ_U32(stage0_picker_get_selected_target(&p), STAGE0_PICKER_TARGET_RECOVERY);
    press_and_release_key(&p, STAGE0_KEY_POWER, 75u);
    ASSERT_EQ_U32(stage0_picker_get_action(&p), STAGE0_ACTION_BOOT_RECOVERY);

    /* Re-init and confirm Bootloader (index 2) */
    ASSERT_TRUE(stage0_picker_init(&p, &cfg, &cb));
    press_and_release_key(&p, STAGE0_KEY_VOL_DOWN, 75u);
    press_and_release_key(&p, STAGE0_KEY_VOL_DOWN, 75u);
    ASSERT_EQ_U32(stage0_picker_get_selected_target(&p), STAGE0_PICKER_TARGET_BOOTLOADER);
    press_and_release_key(&p, STAGE0_KEY_POWER, 75u);
    ASSERT_EQ_U32(stage0_picker_get_action(&p), STAGE0_ACTION_BOOT_BOOTLOADER);
    return true;
}

/* 9. Touch tap with origin offset selects valid item and ignores out-of-bounds/empty hits. */
static bool test_touch_valid_hit_and_out_of_bounds_ignored(void) {
    stage0_picker_config_t cfg;
    stage0_picker_t p;
    test_harness_t h;
    stage0_picker_callbacks_t cb;
    uint32_t redraws_before;

    harness_reset(&h);
    cb = make_callbacks(&h);
    stage0_picker_default_config(&cfg);
    cfg.touch.available = true;
    cfg.touch.tap_selected_confirms = true;
    cfg.touch.origin_offset_x = 100;
    cfg.touch.origin_offset_y = 50;

    ASSERT_TRUE(stage0_picker_init(&p, &cfg, &cb));
    redraws_before = h.redraw_count;

    /* Out-of-bounds after offset subtraction: raw(50, 50) -> adj(-50, 0) */
    ASSERT_EQ_U32(stage0_picker_touch_tap(&p, 50, 50), STAGE0_ACTION_NONE);
    /* Out-of-bounds beyond screen width/height */
    ASSERT_EQ_U32(stage0_picker_touch_tap(&p, 5000, 700), STAGE0_ACTION_NONE);
    ASSERT_EQ_U32(stage0_picker_touch_tap(&p, 500, 3000), STAGE0_ACTION_NONE);
    /* Valid screen coords but outside all item rects (empty background) */
    ASSERT_EQ_U32(stage0_picker_touch_tap(&p, 150, 100), STAGE0_ACTION_NONE);

    ASSERT_EQ_U32(stage0_picker_get_selected_target(&p), STAGE0_PICKER_TARGET_ANDROID);
    ASSERT_TRUE(p.countdown_active);
    ASSERT_EQ_U32(h.redraw_count, redraws_before);

    /* Hit macOS rect [200..1400, 640..820]: raw(500, 750) -> adj(400, 700) */
    ASSERT_EQ_U32(stage0_picker_touch_tap(&p, 500, 750), STAGE0_ACTION_NONE);
    ASSERT_EQ_U32(stage0_picker_get_selected_target(&p), STAGE0_PICKER_TARGET_MACOS);
    ASSERT_TRUE(!p.countdown_active);
    ASSERT_EQ_U32(h.redraw_count, redraws_before + 1u);

    /* Second tap on already-selected macOS confirms when tap_selected_confirms=true */
    ASSERT_EQ_U32(stage0_picker_touch_tap(&p, 500, 750), STAGE0_ACTION_BOOT_MACOS);
    ASSERT_EQ_U32(p.reason, STAGE0_REASON_USER_TOUCH_CONFIRM);
    return true;
}

/* 10. When touch hardware is unavailable, touch events are ignored and physical keys work seamlessly. */
static bool test_touch_unavailable_falls_back_to_physical_keys(void) {
    stage0_picker_config_t cfg;
    stage0_picker_t p;
    test_harness_t h;
    stage0_picker_callbacks_t cb;

    harness_reset(&h);
    cb = make_callbacks(&h);
    stage0_picker_default_config(&cfg);
    cfg.touch.available = false;

    ASSERT_TRUE(stage0_picker_init(&p, &cfg, &cb));

    /* Tap right inside macOS rect: ignored because touch is unavailable. */
    ASSERT_EQ_U32(stage0_picker_touch_tap(&p, 400, 700), STAGE0_ACTION_NONE);
    ASSERT_EQ_U32(stage0_picker_get_selected_target(&p), STAGE0_PICKER_TARGET_ANDROID);
    ASSERT_TRUE(p.countdown_active);

    /* Physical keys operate normally. */
    press_and_release_key(&p, STAGE0_KEY_VOL_DOWN, 75u);
    ASSERT_EQ_U32(stage0_picker_get_selected_target(&p), STAGE0_PICKER_TARGET_MACOS);
    press_and_release_key(&p, STAGE0_KEY_POWER, 75u);
    ASSERT_EQ_U32(stage0_picker_get_action(&p), STAGE0_ACTION_BOOT_MACOS);
    return true;
}

/* 11. macOS load failure enters failback wait countdown and safely falls back to Android. */
static bool test_macos_load_failure_failback_to_android(void) {
    stage0_picker_config_t cfg;
    stage0_picker_t p;
    test_harness_t h;
    stage0_picker_callbacks_t cb;
    uint32_t pets_before_failback;

    harness_reset(&h);
    cb = make_callbacks(&h);
    stage0_picker_default_config(&cfg);
    cfg.failback_timeout_ms = 3000u;

    ASSERT_TRUE(stage0_picker_init(&p, &cfg, &cb));
    press_and_release_key(&p, STAGE0_KEY_VOL_DOWN, 75u);
    press_and_release_key(&p, STAGE0_KEY_POWER, 75u);
    ASSERT_EQ_U32(stage0_picker_get_action(&p), STAGE0_ACTION_BOOT_MACOS);

    pets_before_failback = h.pet_count;
    ASSERT_EQ_U32(stage0_picker_report_load_failure(&p, -42), STAGE0_ACTION_NONE);
    ASSERT_EQ_U32(stage0_picker_get_state(&p), STAGE0_STATE_FAILBACK_WAIT);
    ASSERT_EQ_U32(h.last_view.state, STAGE0_STATE_FAILBACK_WAIT);
    ASSERT_EQ_U32(h.last_view.reason, STAGE0_REDRAW_FAILBACK_ENTERED);
    ASSERT_EQ_U32(h.last_view.failback_remaining_sec, 3u);
    ASSERT_TRUE(h.last_view.last_error_code == -42);
    ASSERT_TRUE(h.pet_count > pets_before_failback);

    advance_ms(&p, 2950u, 50u);
    ASSERT_EQ_U32(stage0_picker_get_state(&p), STAGE0_STATE_FAILBACK_WAIT);
    ASSERT_EQ_U32(stage0_picker_get_action(&p), STAGE0_ACTION_NONE);

    advance_ms(&p, 50u, 50u);
    ASSERT_EQ_U32(stage0_picker_get_state(&p), STAGE0_STATE_DECIDED);
    ASSERT_EQ_U32(stage0_picker_get_action(&p), STAGE0_ACTION_BOOT_ANDROID);
    ASSERT_EQ_U32(p.reason, STAGE0_REASON_FAILBACK_TIMEOUT);
    ASSERT_TRUE(h.pet_count >= pets_before_failback + 3u);
    return true;
}

/* 12. Power key during failback countdown skips waiting and immediately boots Android. */
static bool test_failback_early_confirm_with_power_key(void) {
    stage0_picker_config_t cfg;
    stage0_picker_t p;
    test_harness_t h;
    stage0_picker_callbacks_t cb;

    harness_reset(&h);
    cb = make_callbacks(&h);
    stage0_picker_default_config(&cfg);
    cfg.failback_timeout_ms = 5000u;

    ASSERT_TRUE(stage0_picker_init(&p, &cfg, &cb));
    press_and_release_key(&p, STAGE0_KEY_VOL_DOWN, 75u);
    press_and_release_key(&p, STAGE0_KEY_POWER, 75u);
    ASSERT_EQ_U32(stage0_picker_report_load_failure(&p, -7), STAGE0_ACTION_NONE);

    /* Volume key during failback does nothing */
    press_and_release_key(&p, STAGE0_KEY_VOL_UP, 75u);
    ASSERT_EQ_U32(stage0_picker_get_state(&p), STAGE0_STATE_FAILBACK_WAIT);

    /* Power key confirms immediate failback to Android */
    press_and_release_key(&p, STAGE0_KEY_POWER, 75u);
    ASSERT_EQ_U32(stage0_picker_get_state(&p), STAGE0_STATE_DECIDED);
    ASSERT_EQ_U32(stage0_picker_get_action(&p), STAGE0_ACTION_BOOT_ANDROID);
    ASSERT_EQ_U32(p.reason, STAGE0_REASON_FAILBACK_USER_CONFIRM);
    return true;
}

/* 13. TOPRGU watchdog is petted periodically over >30s with zero missed windows. */
static bool test_watchdog_periodic_pet_within_30s(void) {
    stage0_picker_config_t cfg;
    stage0_picker_t p;
    test_harness_t h;
    stage0_picker_callbacks_t cb;

    harness_reset(&h);
    cb = make_callbacks(&h);
    stage0_picker_default_config(&cfg);
    cfg.watchdog_interval_ms = 1000u;

    ASSERT_TRUE(stage0_picker_init(&p, &cfg, &cb));
    /* Cancel countdown so menu stays open beyond the 30s TOPRGU hardware window. */
    press_and_release_key(&p, STAGE0_KEY_VOL_DOWN, 75u);

    /* Run for 35 seconds in 25ms ticks (matching Stage 0 hardware polling cadence). */
    advance_ms(&p, 35000u, 25u);

    ASSERT_EQ_U32(stage0_picker_get_state(&p), STAGE0_STATE_MENU);
    ASSERT_TRUE(h.pet_count >= 36u);
    ASSERT_EQ_U64(h.max_pet_gap_ms, 1000u);
    ASSERT_TRUE(p.now_ms - h.last_pet_ms < 1000u);
    return true;
}

/* 14. Invalid or corrupted config safely falls back to stock Android without drawing menu. */
static bool test_invalid_or_corrupted_config_falls_back_to_android(void) {
    stage0_picker_config_t cfg;
    stage0_picker_t p;
    test_harness_t h;
    stage0_picker_callbacks_t cb;

    /* Case A: NULL config */
    harness_reset(&h);
    cb = make_callbacks(&h);
    ASSERT_TRUE(!stage0_picker_init(&p, NULL, &cb));
    ASSERT_EQ_U32(stage0_picker_get_state(&p), STAGE0_STATE_DECIDED);
    ASSERT_EQ_U32(stage0_picker_get_action(&p), STAGE0_ACTION_BOOT_ANDROID);
    ASSERT_EQ_U32(p.reason, STAGE0_REASON_CONFIG_INVALID);
    ASSERT_EQ_U32(h.redraw_count, 0u);
    ASSERT_EQ_U32(h.pet_count, 1u);

    /* Case B: Corrupted default target */
    harness_reset(&h);
    stage0_picker_default_config(&cfg);
    cfg.default_target = (stage0_target_t)99;
    ASSERT_TRUE(!stage0_picker_init(&p, &cfg, &cb));
    ASSERT_EQ_U32(stage0_picker_get_action(&p), STAGE0_ACTION_BOOT_ANDROID);
    ASSERT_EQ_U32(p.reason, STAGE0_REASON_CONFIG_INVALID);

    /* Case C: Zero timeout */
    harness_reset(&h);
    stage0_picker_default_config(&cfg);
    cfg.timeout_ms = 0u;
    ASSERT_TRUE(!stage0_picker_init(&p, &cfg, &cb));
    ASSERT_EQ_U32(stage0_picker_get_action(&p), STAGE0_ACTION_BOOT_ANDROID);

    /* Case D: Unsafe watchdog interval (> 25s risks 30s TOPRGU reset) */
    harness_reset(&h);
    stage0_picker_default_config(&cfg);
    cfg.watchdog_interval_ms = 30000u;
    ASSERT_TRUE(!stage0_picker_init(&p, &cfg, &cb));
    ASSERT_EQ_U32(stage0_picker_get_action(&p), STAGE0_ACTION_BOOT_ANDROID);

    /* Case E: Corrupted item_count or missing Android entry */
    harness_reset(&h);
    stage0_picker_default_config(&cfg);
    cfg.item_count = 1u;
    ASSERT_TRUE(!stage0_picker_init(&p, &cfg, &cb));
    ASSERT_EQ_U32(stage0_picker_get_action(&p), STAGE0_ACTION_BOOT_ANDROID);

    harness_reset(&h);
    stage0_picker_default_config(&cfg);
    cfg.items[0].target = STAGE0_PICKER_TARGET_RECOVERY;
    ASSERT_TRUE(!stage0_picker_init(&p, &cfg, &cb));
    ASSERT_EQ_U32(stage0_picker_get_action(&p), STAGE0_ACTION_BOOT_ANDROID);

    /* Case F: Touch enabled with invalid screen geometry */
    harness_reset(&h);
    stage0_picker_default_config(&cfg);
    cfg.touch.available = true;
    cfg.touch.screen_width = 0;
    ASSERT_TRUE(!stage0_picker_init(&p, &cfg, &cb));
    ASSERT_EQ_U32(stage0_picker_get_action(&p), STAGE0_ACTION_BOOT_ANDROID);

    /* Case G: Touch reinit enabled with zero retries or zero interval */
    harness_reset(&h);
    stage0_picker_default_config(&cfg);
    cfg.touch.available = true;
    cfg.touch.require_reinit = true;
    cfg.touch.reinit_max_retries = 0u;
    ASSERT_TRUE(!stage0_picker_init(&p, &cfg, &cb));
    ASSERT_EQ_U32(stage0_picker_get_action(&p), STAGE0_ACTION_BOOT_ANDROID);

    harness_reset(&h);
    stage0_picker_default_config(&cfg);
    cfg.touch.available = true;
    cfg.touch.require_reinit = true;
    cfg.touch.reinit_interval_ms = 0u;
    ASSERT_TRUE(!stage0_picker_init(&p, &cfg, &cb));
    ASSERT_EQ_U32(stage0_picker_get_action(&p), STAGE0_ACTION_BOOT_ANDROID);

    return true;
}

/* 15. Warm-reboot touch reinit retries and recovers to READY without blocking keys/watchdog. */
static bool test_touch_reinit_succeeds_after_warm_reboot_retries(void) {
    stage0_picker_config_t cfg;
    stage0_picker_t p;
    test_harness_t h;
    stage0_picker_callbacks_t cb;

    harness_reset(&h);
    h.probe_succeed_on_attempt = 3u; /* Fail attempts #1 (t=0) and #2 (t=100ms), succeed #3 (t=200ms) */
    cb = make_callbacks(&h);
    cb.probe_touch = on_probe_touch;

    stage0_picker_default_config(&cfg);
    cfg.touch.available = true;
    cfg.touch.tap_selected_confirms = true;
    cfg.touch.require_reinit = true;
    cfg.touch.reinit_max_retries = 4u;
    cfg.touch.reinit_interval_ms = 100u;
    cfg.touch.reinit_timeout_ms = 1000u;

    ASSERT_TRUE(stage0_picker_init(&p, &cfg, &cb));
    ASSERT_EQ_U32(h.probe_calls, 1u);
    ASSERT_EQ_U32(stage0_picker_get_touch_init_state(&p), STAGE0_TOUCH_INIT_PROBING);

    /* Touch taps while PROBING must be ignored */
    ASSERT_EQ_U32(stage0_picker_touch_tap(&p, 400, 700), STAGE0_ACTION_NONE);
    ASSERT_EQ_U32(stage0_picker_get_selected_target(&p), STAGE0_PICKER_TARGET_ANDROID);

    /* Advance 100ms -> attempt #2 fails, still PROBING */
    advance_ms(&p, 100u, 25u);
    ASSERT_EQ_U32(h.probe_calls, 2u);
    ASSERT_EQ_U32(stage0_picker_get_touch_init_state(&p), STAGE0_TOUCH_INIT_PROBING);

    /* Advance another 100ms -> attempt #3 succeeds, transitions to READY */
    advance_ms(&p, 100u, 25u);
    ASSERT_EQ_U32(h.probe_calls, 3u);
    ASSERT_EQ_U32(stage0_picker_get_touch_init_state(&p), STAGE0_TOUCH_INIT_READY);
    ASSERT_EQ_U32(h.last_view.reason, STAGE0_REDRAW_TOUCH_READY);

    /* Now touch works normally: tap macOS to select, tap again to confirm */
    ASSERT_EQ_U32(stage0_picker_touch_tap(&p, 400, 700), STAGE0_ACTION_NONE);
    ASSERT_EQ_U32(stage0_picker_get_selected_target(&p), STAGE0_PICKER_TARGET_MACOS);
    ASSERT_EQ_U32(stage0_picker_touch_tap(&p, 400, 700), STAGE0_ACTION_BOOT_MACOS);
    ASSERT_EQ_U32(p.reason, STAGE0_REASON_USER_TOUCH_CONFIRM);
    return true;
}

/* 16. Exhausting warm-reboot touch retries degrades cleanly to physical keys. */
static bool test_touch_reinit_exhausts_retries_and_falls_back_to_keys(void) {
    stage0_picker_config_t cfg;
    stage0_picker_t p;
    test_harness_t h;
    stage0_picker_callbacks_t cb;

    harness_reset(&h);
    h.probe_succeed_on_attempt = 0u; /* Always fail */
    cb = make_callbacks(&h);
    cb.probe_touch = on_probe_touch;

    stage0_picker_default_config(&cfg);
    cfg.touch.available = true;
    cfg.touch.require_reinit = true;
    cfg.touch.reinit_max_retries = 3u;
    cfg.touch.reinit_interval_ms = 100u;
    cfg.touch.reinit_timeout_ms = 2000u;

    ASSERT_TRUE(stage0_picker_init(&p, &cfg, &cb));
    ASSERT_EQ_U32(h.probe_calls, 1u);
    ASSERT_EQ_U32(stage0_picker_get_touch_init_state(&p), STAGE0_TOUCH_INIT_PROBING);

    advance_ms(&p, 200u, 25u);
    ASSERT_EQ_U32(h.probe_calls, 3u);
    ASSERT_EQ_U32(stage0_picker_get_touch_init_state(&p), STAGE0_TOUCH_INIT_FALLBACK_KEYS);
    ASSERT_EQ_U32(h.last_view.reason, STAGE0_REDRAW_TOUCH_FALLBACK);
    ASSERT_EQ_U32(h.last_view.touch_init_state, STAGE0_TOUCH_INIT_FALLBACK_KEYS);

    /* Further ticks must not re-probe touch */
    advance_ms(&p, 500u, 50u);
    ASSERT_EQ_U32(h.probe_calls, 3u);

    /* Touch remains permanently ignored, while physical keys select and boot macOS */
    ASSERT_EQ_U32(stage0_picker_touch_tap(&p, 400, 700), STAGE0_ACTION_NONE);
    ASSERT_EQ_U32(stage0_picker_get_selected_target(&p), STAGE0_PICKER_TARGET_ANDROID);

    press_and_release_key(&p, STAGE0_KEY_VOL_DOWN, 75u);
    ASSERT_EQ_U32(stage0_picker_get_selected_target(&p), STAGE0_PICKER_TARGET_MACOS);
    press_and_release_key(&p, STAGE0_KEY_POWER, 75u);
    ASSERT_EQ_U32(stage0_picker_get_action(&p), STAGE0_ACTION_BOOT_MACOS);
    return true;
}

/* 17. Touch reinit timeout budget forces fallback even before max_retries is reached. */
static bool test_touch_reinit_timeout_budget_caps_retry_window(void) {
    stage0_picker_config_t cfg;
    stage0_picker_t p;
    test_harness_t h;
    stage0_picker_callbacks_t cb;

    harness_reset(&h);
    h.probe_succeed_on_attempt = 0u;
    cb = make_callbacks(&h);
    cb.probe_touch = on_probe_touch;

    stage0_picker_default_config(&cfg);
    cfg.touch.available = true;
    cfg.touch.require_reinit = true;
    cfg.touch.reinit_max_retries = 10u;
    cfg.touch.reinit_interval_ms = 200u;
    cfg.touch.reinit_timeout_ms = 450u;

    ASSERT_TRUE(stage0_picker_init(&p, &cfg, &cb));
    ASSERT_EQ_U32(h.probe_calls, 1u);

    /* At t=400ms: attempts at 0, 200, 400 -> 3 attempts, still PROBING */
    advance_ms(&p, 400u, 50u);
    ASSERT_EQ_U32(h.probe_calls, 3u);
    ASSERT_EQ_U32(stage0_picker_get_touch_init_state(&p), STAGE0_TOUCH_INIT_PROBING);

    /* At t=450ms: timeout budget expires -> FALLBACK_KEYS without waiting for 10 retries */
    advance_ms(&p, 50u, 50u);
    ASSERT_EQ_U32(stage0_picker_get_touch_init_state(&p), STAGE0_TOUCH_INIT_FALLBACK_KEYS);
    ASSERT_EQ_U32(h.last_view.reason, STAGE0_REDRAW_TOUCH_FALLBACK);
    ASSERT_EQ_U32(h.probe_calls, 3u);

    /* Physical keys still work even during and after fallback */
    press_and_release_key(&p, STAGE0_KEY_VOL_DOWN, 75u);
    ASSERT_EQ_U32(stage0_picker_get_selected_target(&p), STAGE0_PICKER_TARGET_MACOS);
    return true;
}

/* 18. Sticky/held touch at warm reboot is suppressed until a clean release occurs. */
static bool test_touch_sticky_held_at_boot_is_blocked_until_release(void) {
    stage0_picker_config_t cfg;
    stage0_picker_t p;
    test_harness_t h;
    stage0_picker_callbacks_t cb;

    harness_reset(&h);
    cb = make_callbacks(&h);
    stage0_picker_default_config(&cfg);
    cfg.touch.available = true;
    cfg.touch.tap_selected_confirms = true;
    cfg.touch.ignore_initial_held_touch = true;

    ASSERT_TRUE(stage0_picker_init(&p, &cfg, &cb));

    /* First sample observed at boot is already pressed on macOS button (400, 700) */
    ASSERT_EQ_U32(stage0_picker_set_touch_state(&p, true, 400, 700), STAGE0_ACTION_NONE);
    advance_ms(&p, 200u, 50u);
    ASSERT_EQ_U32(stage0_picker_set_touch_state(&p, true, 400, 700), STAGE0_ACTION_NONE);
    /* Lifting that sticky contact must NOT trigger selection or boot */
    ASSERT_EQ_U32(stage0_picker_set_touch_state(&p, false, 400, 700), STAGE0_ACTION_NONE);
    ASSERT_EQ_U32(stage0_picker_get_selected_target(&p), STAGE0_PICKER_TARGET_ANDROID);
    ASSERT_TRUE(p.countdown_active);

    /* Subsequent clean press + release on macOS now selects macOS */
    ASSERT_EQ_U32(stage0_picker_set_touch_state(&p, true, 400, 700), STAGE0_ACTION_NONE);
    ASSERT_EQ_U32(stage0_picker_set_touch_state(&p, false, 400, 700), STAGE0_ACTION_NONE);
    ASSERT_EQ_U32(stage0_picker_get_selected_target(&p), STAGE0_PICKER_TARGET_MACOS);
    ASSERT_TRUE(!p.countdown_active);

    /* Also verify explicit prime_touch_state(true) suppresses initial contact */
    ASSERT_TRUE(stage0_picker_init(&p, &cfg, &cb));
    stage0_picker_prime_touch_state(&p, true);
    ASSERT_EQ_U32(stage0_picker_set_touch_state(&p, true, 400, 480), STAGE0_ACTION_NONE);
    ASSERT_EQ_U32(stage0_picker_set_touch_state(&p, false, 400, 480), STAGE0_ACTION_NONE);
    ASSERT_EQ_U32(stage0_picker_get_action(&p), STAGE0_ACTION_NONE);
    ASSERT_TRUE(p.countdown_active);
    return true;
}

/* 19. Touch requires full press+release on same item; holding never fires or repeats. */
static bool test_touch_press_release_confirms_and_hold_no_repeat(void) {
    stage0_picker_config_t cfg;
    stage0_picker_t p;
    test_harness_t h;
    stage0_picker_callbacks_t cb;

    harness_reset(&h);
    cb = make_callbacks(&h);
    stage0_picker_default_config(&cfg);
    cfg.touch.available = true;
    cfg.touch.tap_selected_confirms = true;
    cfg.touch.ignore_initial_held_touch = true;

    ASSERT_TRUE(stage0_picker_init(&p, &cfg, &cb));

    /* Clean idle frame clears initial boot sample */
    ASSERT_EQ_U32(stage0_picker_set_touch_state(&p, false, 0, 0), STAGE0_ACTION_NONE);

    /* Press and hold on macOS [200..1400, 640..820] for 1s: must NOT select yet */
    ASSERT_EQ_U32(stage0_picker_set_touch_state(&p, true, 500, 700), STAGE0_ACTION_NONE);
    advance_ms(&p, 500u, 50u);
    ASSERT_EQ_U32(stage0_picker_set_touch_state(&p, true, 505, 705), STAGE0_ACTION_NONE);
    advance_ms(&p, 500u, 50u);
    ASSERT_EQ_U32(stage0_picker_get_selected_target(&p), STAGE0_PICKER_TARGET_ANDROID);
    ASSERT_TRUE(p.countdown_active);

    /* Release inside macOS rect -> selects macOS and cancels countdown */
    ASSERT_EQ_U32(stage0_picker_set_touch_state(&p, false, 510, 710), STAGE0_ACTION_NONE);
    ASSERT_EQ_U32(stage0_picker_get_selected_target(&p), STAGE0_PICKER_TARGET_MACOS);
    ASSERT_TRUE(!p.countdown_active);
    ASSERT_EQ_U32(stage0_picker_get_action(&p), STAGE0_ACTION_NONE);

    /* Second clean press+hold on macOS does not boot until release */
    ASSERT_EQ_U32(stage0_picker_set_touch_state(&p, true, 500, 700), STAGE0_ACTION_NONE);
    ASSERT_EQ_U32(stage0_picker_set_touch_state(&p, true, 500, 700), STAGE0_ACTION_NONE);
    ASSERT_EQ_U32(stage0_picker_get_action(&p), STAGE0_ACTION_NONE);

    /* Release inside macOS rect confirms boot */
    ASSERT_EQ_U32(stage0_picker_set_touch_state(&p, false, 500, 700), STAGE0_ACTION_BOOT_MACOS);
    ASSERT_EQ_U32(p.reason, STAGE0_REASON_USER_TOUCH_CONFIRM);
    return true;
}

/* 20. Dragging off button or releasing out-of-bounds cancels the tap cleanly. */
static bool test_touch_drag_off_button_or_oob_release_cancels_tap(void) {
    stage0_picker_config_t cfg;
    stage0_picker_t p;
    test_harness_t h;
    stage0_picker_callbacks_t cb;

    harness_reset(&h);
    cb = make_callbacks(&h);
    stage0_picker_default_config(&cfg);
    cfg.touch.available = true;
    cfg.touch.tap_selected_confirms = true;
    cfg.touch.ignore_initial_held_touch = true;

    ASSERT_TRUE(stage0_picker_init(&p, &cfg, &cb));
    ASSERT_EQ_U32(stage0_picker_set_touch_state(&p, false, 0, 0), STAGE0_ACTION_NONE);

    /* Case A: Press on macOS, drag to empty gap, then drag back and release -> cancelled */
    ASSERT_EQ_U32(stage0_picker_set_touch_state(&p, true, 500, 700), STAGE0_ACTION_NONE);
    ASSERT_EQ_U32(stage0_picker_set_touch_state(&p, true, 500, 600), STAGE0_ACTION_NONE);
    ASSERT_EQ_U32(stage0_picker_set_touch_state(&p, false, 500, 700), STAGE0_ACTION_NONE);
    ASSERT_EQ_U32(stage0_picker_get_selected_target(&p), STAGE0_PICKER_TARGET_ANDROID);
    ASSERT_TRUE(p.countdown_active);

    /* Case B: Press on macOS, release on Android -> cancelled */
    ASSERT_EQ_U32(stage0_picker_set_touch_state(&p, true, 500, 700), STAGE0_ACTION_NONE);
    ASSERT_EQ_U32(stage0_picker_set_touch_state(&p, false, 500, 480), STAGE0_ACTION_NONE);
    ASSERT_EQ_U32(stage0_picker_get_selected_target(&p), STAGE0_PICKER_TARGET_ANDROID);
    ASSERT_TRUE(p.countdown_active);

    /* Case C: Press on macOS, release out-of-bounds -> cancelled */
    ASSERT_EQ_U32(stage0_picker_set_touch_state(&p, true, 500, 700), STAGE0_ACTION_NONE);
    ASSERT_EQ_U32(stage0_picker_set_touch_state(&p, false, 9999, 9999), STAGE0_ACTION_NONE);
    ASSERT_EQ_U32(stage0_picker_get_selected_target(&p), STAGE0_PICKER_TARGET_ANDROID);
    ASSERT_TRUE(p.countdown_active);
    return true;
}

/* 21. Zero-malloc RLE tile decodes an 8x8 checkmark and blits with index-0 transparency. */
static bool test_rle_tile_decode_and_transparent_blit_checkmark(void) {
    /* Palette: 0 = transparent/bg, 1 = orange badge, 2 = white checkmark */
    static const uint32_t palette[3] = {0x00000000u, 0x00DA841Fu, 0x00FFFFFFu};
    /*
     * 8x8 checkmark icon (64 pixels total):
     * Row 0: 8x idx1                       -> RLE(8, 1)    = [0x87, 1]
     * Row 1: 1,1,1,1,1,1,2,1               -> RLE(6, 1) + LIT(2: 2,1) = [0x85, 1, 0x01, 2, 1]
     * Row 2: 1,1,1,1,1,2,1,1               -> RLE(5, 1) + LIT(3: 2,1,1) = [0x84, 1, 0x02, 2, 1, 1]
     * Row 3: 1,2,1,1,2,1,1,1               -> LIT(5: 1,2,1,1,2) + RLE(3, 1) = [0x04, 1,2,1,1,2, 0x82, 1]
     * Row 4: 1,1,2,2,1,1,1,1               -> RLE(2, 1) + RLE(2, 2) + RLE(4, 1) = [0x81, 1, 0x81, 2, 0x83, 1]
     * Row 5: 1,1,1,2,1,1,1,1               -> RLE(3, 1) + LIT(1: 2) + RLE(4, 1) = [0x82, 1, 0x00, 2, 0x83, 1]
     * Row 6: 0,1,1,1,1,1,1,0               -> LIT(1: 0) + RLE(6, 1) + LIT(1: 0) = [0x00, 0, 0x85, 1, 0x00, 0]
     * Row 7: 0,0,0,0,0,0,0,0               -> RLE(8, 0)    = [0x87, 0]
     */
    static const uint8_t stream[] = {
        0x87u, 1u,
        0x85u, 1u, 0x01u, 2u, 1u,
        0x84u, 1u, 0x02u, 2u, 1u, 1u,
        0x04u, 1u, 2u, 1u, 1u, 2u, 0x82u, 1u,
        0x81u, 1u, 0x81u, 2u, 0x83u, 1u,
        0x82u, 1u, 0x00u, 2u, 0x83u, 1u,
        0x00u, 0u, 0x85u, 1u, 0x00u, 0u,
        0x87u, 0u
    };
    stage0_rle_tile_t tile;
    uint32_t decoded[64];
    uint32_t fb[16 * 16];
    size_t i;

    tile.width = 8u;
    tile.height = 8u;
    tile.palette_count = 3u;
    tile.palette = palette;
    tile.stream = stream;
    tile.stream_len = sizeof(stream);

    memset(decoded, 0xAA, sizeof(decoded));
    ASSERT_EQ_U32(stage0_rle_decode_tile(&tile, decoded, 64u, 8u), STAGE0_RLE_OK);
    ASSERT_EQ_U32(decoded[0], 0x00DA841Fu);
    ASSERT_EQ_U32(decoded[1 * 8 + 6], 0x00FFFFFFu);
    ASSERT_EQ_U32(decoded[4 * 8 + 2], 0x00FFFFFFu);
    ASSERT_EQ_U32(decoded[4 * 8 + 3], 0x00FFFFFFu);
    ASSERT_EQ_U32(decoded[6 * 8 + 0], 0x00000000u);
    ASSERT_EQ_U32(decoded[7 * 8 + 7], 0x00000000u);

    /* Fill 16x16 framebuffer with sentinel background 0x11223344 and blit at (4, 4) */
    for (i = 0u; i < 16u * 16u; ++i) {
        fb[i] = 0x11223344u;
    }
    ASSERT_EQ_U32(stage0_rle_blit_tile(&tile, fb, 16u, 16u, 16u, 4u, 4u, true), STAGE0_RLE_OK);

    /* Verify transparent index 0 preserved background while badge/checkmark wrote pixels */
    ASSERT_EQ_U32(fb[4 * 16 + 4], 0x00DA841Fu);          /* tile (0,0) = idx 1 */
    ASSERT_EQ_U32(fb[(4 + 1) * 16 + (4 + 6)], 0x00FFFFFFu); /* tile (6,1) = idx 2 */
    ASSERT_EQ_U32(fb[(4 + 6) * 16 + (4 + 0)], 0x11223344u); /* tile (0,6) = idx 0 -> preserved */
    ASSERT_EQ_U32(fb[(4 + 7) * 16 + (4 + 7)], 0x11223344u); /* tile (7,7) = idx 0 -> preserved */
    ASSERT_EQ_U32(fb[0], 0x11223344u);                   /* outside blit area untouched */
    return true;
}

/* 22. Malicious/corrupted RLE streams are safely rejected without corrupting guard canaries. */
static bool test_rle_tile_rejects_malicious_truncated_and_overflow_streams(void) {
    static const uint32_t palette[2] = {0x00000000u, 0x00FFFFFFu};
    /* Guarded buffer: [canary0][16 pixels][canary1] */
    uint32_t guarded[18];
    uint32_t *dst = &guarded[1];
    stage0_rle_tile_t tile;
    size_t i;

    for (i = 0u; i < 18u; ++i) {
        guarded[i] = 0xDEADBEEFu;
    }

    tile.width = 4u;
    tile.height = 4u;
    tile.palette_count = 2u;
    tile.palette = palette;

    /* Case A: Truncated repeat run (control byte without index byte) */
    {
        static const uint8_t bad[] = {0x8Fu};
        tile.stream = bad;
        tile.stream_len = sizeof(bad);
        ASSERT_EQ_U32(stage0_rle_decode_tile(&tile, dst, 16u, 4u), STAGE0_RLE_ERR_TRUNCATED);
    }

    /* Case B: Truncated literal run (claims 4 literals, only 2 bytes follow) */
    {
        static const uint8_t bad[] = {0x03u, 0u, 1u};
        tile.stream = bad;
        tile.stream_len = sizeof(bad);
        ASSERT_EQ_U32(stage0_rle_decode_tile(&tile, dst, 16u, 4u), STAGE0_RLE_ERR_TRUNCATED);
    }

    /* Case C: Pixel overflow (repeat run asks for 17 pixels in 4x4=16 tile) */
    {
        static const uint8_t bad[] = {0x90u, 1u};
        tile.stream = bad;
        tile.stream_len = sizeof(bad);
        ASSERT_EQ_U32(stage0_rle_decode_tile(&tile, dst, 16u, 4u), STAGE0_RLE_ERR_OVERFLOW);
    }

    /* Case D: Trailing garbage byte after exact 16 pixels */
    {
        static const uint8_t bad[] = {0x8Fu, 1u, 0x00u};
        tile.stream = bad;
        tile.stream_len = sizeof(bad);
        ASSERT_EQ_U32(stage0_rle_decode_tile(&tile, dst, 16u, 4u), STAGE0_RLE_ERR_OVERFLOW);
    }

    /* Case E: Out-of-range palette index (idx 2 when palette_count == 2) */
    {
        static const uint8_t bad[] = {0x8Fu, 2u};
        tile.stream = bad;
        tile.stream_len = sizeof(bad);
        ASSERT_EQ_U32(stage0_rle_decode_tile(&tile, dst, 16u, 4u), STAGE0_RLE_ERR_BAD_PALETTE);
    }

    /* Case F: Destination buffer too small */
    {
        static const uint8_t good[] = {0x8Fu, 1u};
        tile.stream = good;
        tile.stream_len = sizeof(good);
        ASSERT_EQ_U32(stage0_rle_decode_tile(&tile, dst, 15u, 4u), STAGE0_RLE_ERR_BUF_TOO_SMALL);
    }

    /* Guard canaries must remain intact across every failure path */
    ASSERT_EQ_U32(guarded[0], 0xDEADBEEFu);
    ASSERT_EQ_U32(guarded[17], 0xDEADBEEFu);
    return true;
}

/* 23. RLE blit rejects out-of-bounds coordinates, 32-bit wraparound, and invalid dims. */
static bool test_rle_blit_rejects_oob_coords_and_integer_overflow(void) {
    static const uint32_t palette[2] = {0x00000000u, 0x00112233u};
    static const uint8_t good4x4[] = {0x8Fu, 1u};
    uint32_t fb[8 * 8];
    stage0_rle_tile_t tile;

    memset(fb, 0, sizeof(fb));
    tile.width = 4u;
    tile.height = 4u;
    tile.palette_count = 2u;
    tile.palette = palette;
    tile.stream = good4x4;
    tile.stream_len = sizeof(good4x4);

    /* Right edge overflow: dst_x=5 + w=4 = 9 > 8 */
    ASSERT_EQ_U32(stage0_rle_blit_tile(&tile, fb, 8u, 8u, 8u, 5u, 0u, false),
                  STAGE0_RLE_ERR_OUT_OF_BOUNDS);
    /* Bottom edge overflow: dst_y=5 + h=4 = 9 > 8 */
    ASSERT_EQ_U32(stage0_rle_blit_tile(&tile, fb, 8u, 8u, 8u, 0u, 5u, false),
                  STAGE0_RLE_ERR_OUT_OF_BOUNDS);
    /* 32-bit integer wraparound attempt: UINT32_MAX - 1 + 4 */
    ASSERT_EQ_U32(stage0_rle_blit_tile(&tile, fb, 8u, 8u, 8u, UINT32_MAX - 1u, 0u, false),
                  STAGE0_RLE_ERR_OUT_OF_BOUNDS);
    /* Invalid stride (< fb_width) */
    ASSERT_EQ_U32(stage0_rle_blit_tile(&tile, fb, 8u, 8u, 4u, 0u, 0u, false),
                  STAGE0_RLE_ERR_INVALID_ARG);
    /* Oversized tile dimension (> STAGE0_RLE_MAX_TILE_DIM) */
    tile.width = STAGE0_RLE_MAX_TILE_DIM + 1u;
    ASSERT_EQ_U32(stage0_rle_blit_tile(&tile, fb, 2048u, 2048u, 2048u, 0u, 0u, false),
                  STAGE0_RLE_ERR_INVALID_ARG);
    /* Zero tile dimension */
    tile.width = 0u;
    ASSERT_EQ_U32(stage0_rle_blit_tile(&tile, fb, 8u, 8u, 8u, 0u, 0u, false),
                  STAGE0_RLE_ERR_INVALID_ARG);
    return true;
}

/* 24. tick(0) is a no-op and tick(UINT32_MAX) executes in O(1) without exhausting touch retries. */
static bool test_tick_zero_and_uint32_max_no_infinite_loop(void) {
    stage0_picker_config_t cfg;
    stage0_picker_t p;
    test_harness_t h;
    stage0_picker_callbacks_t cb;
    uint32_t pets_before;
    uint32_t redraws_before;
    uint32_t probes_before;

    harness_reset(&h);
    h.probe_succeed_on_attempt = 0u; /* Always fail */
    cb = make_callbacks(&h);
    cb.probe_touch = on_probe_touch;

    stage0_picker_default_config(&cfg);
    cfg.touch.available = true;
    cfg.touch.require_reinit = true;
    cfg.touch.reinit_max_retries = 4u;
    cfg.touch.reinit_interval_ms = 100u;
    cfg.touch.reinit_timeout_ms = 0u; /* Bounded only by reinit_max_retries */

    ASSERT_TRUE(stage0_picker_init(&p, &cfg, &cb));
    /* Cancel auto-boot countdown so menu stays open across UINT32_MAX tick */
    press_and_release_key(&p, STAGE0_KEY_VOL_DOWN, 75u);

    pets_before = h.pet_count;
    redraws_before = h.redraw_count;
    probes_before = h.probe_calls;
    ASSERT_EQ_U32(stage0_picker_tick(&p, 0u), STAGE0_ACTION_NONE);
    ASSERT_EQ_U32(h.pet_count, pets_before);
    ASSERT_EQ_U32(h.redraw_count, redraws_before);
    ASSERT_EQ_U32(h.probe_calls, probes_before);

    /* Large jump: must pet watchdog once at now_ms and trigger at most one touch probe */
    ASSERT_EQ_U32(stage0_picker_tick(&p, UINT32_MAX), STAGE0_ACTION_NONE);
    ASSERT_EQ_U32(stage0_picker_get_state(&p), STAGE0_STATE_MENU);
    ASSERT_EQ_U32(h.pet_count, pets_before + 1u);
    ASSERT_EQ_U64(h.last_pet_ms, p.now_ms);
    ASSERT_EQ_U32(h.probe_calls, probes_before + 1u);
    ASSERT_EQ_U32(stage0_picker_get_touch_init_state(&p), STAGE0_TOUCH_INIT_PROBING);
    ASSERT_EQ_U64(p.touch_reinit_next_probe_ms, p.now_ms + 100u);
    return true;
}

/* 25. report_load_failure() edge cases: double-call, BOOT_ANDROID, and held-key latch reset. */
static bool test_load_failure_edge_cases_and_debounce_reset(void) {
    stage0_picker_config_t cfg;
    stage0_picker_t p;
    test_harness_t h;
    stage0_picker_callbacks_t cb;
    uint32_t redraws_after_first;

    /* Case A: report_load_failure() on BOOT_ANDROID is ignored */
    harness_reset(&h);
    cb = make_callbacks(&h);
    stage0_picker_default_config(&cfg);
    ASSERT_TRUE(stage0_picker_init(&p, &cfg, &cb));
    press_and_release_key(&p, STAGE0_KEY_POWER, 75u);
    ASSERT_EQ_U32(stage0_picker_get_action(&p), STAGE0_ACTION_BOOT_ANDROID);
    ASSERT_EQ_U32(stage0_picker_report_load_failure(&p, -99), STAGE0_ACTION_BOOT_ANDROID);
    ASSERT_EQ_U32(stage0_picker_get_state(&p), STAGE0_STATE_DECIDED);

    /* Case B: Double report_load_failure() and held POWER key across failback entry */
    harness_reset(&h);
    cb = make_callbacks(&h);
    stage0_picker_default_config(&cfg);
    cfg.failback_timeout_ms = 3000u;
    ASSERT_TRUE(stage0_picker_init(&p, &cfg, &cb));
    press_and_release_key(&p, STAGE0_KEY_VOL_DOWN, 75u);

    /* Press and hold POWER to confirm macOS, without releasing yet */
    (void)stage0_picker_set_key_state(&p, STAGE0_KEY_POWER);
    advance_ms(&p, 75u, 25u);
    ASSERT_EQ_U32(stage0_picker_get_action(&p), STAGE0_ACTION_BOOT_MACOS);

    /* Enter failback while POWER is still held */
    ASSERT_EQ_U32(stage0_picker_report_load_failure(&p, -11), STAGE0_ACTION_NONE);
    ASSERT_EQ_U32(stage0_picker_get_state(&p), STAGE0_STATE_FAILBACK_WAIT);
    ASSERT_TRUE(p.key_latched);
    ASSERT_EQ_U32(p.candidate_key_mask, STAGE0_KEY_NONE);
    ASSERT_EQ_U32(p.candidate_stable_ms, 0u);
    redraws_after_first = h.redraw_count;

    /* Advance 500ms while POWER remains held -> must NOT prematurely confirm failback */
    advance_ms(&p, 500u, 50u);
    ASSERT_EQ_U32(stage0_picker_get_state(&p), STAGE0_STATE_FAILBACK_WAIT);
    ASSERT_EQ_U32(stage0_picker_get_action(&p), STAGE0_ACTION_NONE);

    /* Second report_load_failure() while already in FAILBACK_WAIT is ignored */
    ASSERT_EQ_U32(stage0_picker_report_load_failure(&p, -22), STAGE0_ACTION_NONE);
    ASSERT_EQ_U32(p.last_error_code, -11);
    ASSERT_EQ_U32(p.failback_remaining_ms, 2500u);
    ASSERT_EQ_U32(h.redraw_count, redraws_after_first);
    return true;
}

/* 26. STAGE0_PICKER_TARGET_FASTBOOT aligns with stage0.h value 2u and dispatches cleanly. */
static bool test_fastboot_target_alignment_and_confirm(void) {
    stage0_picker_config_t cfg;
    stage0_picker_t p;
    test_harness_t h;
    stage0_picker_callbacks_t cb;

    ASSERT_EQ_U32((uint32_t)STAGE0_PICKER_TARGET_ANDROID, 0u);
    ASSERT_EQ_U32((uint32_t)STAGE0_PICKER_TARGET_MACOS, 1u);
    ASSERT_EQ_U32((uint32_t)STAGE0_PICKER_TARGET_FASTBOOT, 2u);

    harness_reset(&h);
    cb = make_callbacks(&h);
    stage0_picker_default_config(&cfg);
    cfg.items[2].target = STAGE0_PICKER_TARGET_FASTBOOT;

    ASSERT_TRUE(stage0_picker_init(&p, &cfg, &cb));
    press_and_release_key(&p, STAGE0_KEY_VOL_UP, 75u);
    ASSERT_EQ_U32(stage0_picker_get_selected_target(&p), STAGE0_PICKER_TARGET_FASTBOOT);
    press_and_release_key(&p, STAGE0_KEY_POWER, 75u);
    ASSERT_EQ_U32(stage0_picker_get_action(&p), STAGE0_ACTION_BOOT_FASTBOOT);
    return true;
}

/* 27. RLE blit supports fb_stride > fb_width and corrupt streams never dirty dst buffer. */
static bool test_rle_blit_padded_stride_and_corrupt_stream_no_dirty_write(void) {
    static const uint32_t palette[3] = {0x00000000u, 0x00AA5500u, 0x00FFFFFFu};
    /* Valid 2x2 tile: [1, 2; 0, 1] -> LIT(4: 1, 2, 0, 1) */
    static const uint8_t valid_2x2[] = {0x03u, 1u, 2u, 0u, 1u};
    /* Corrupt 4x4 tile: first run is valid (4 pixels of idx 1), second run has bad palette idx 9 */
    static const uint8_t corrupt_bad_pal[] = {0x83u, 1u, 0x8Bu, 9u};
    /* Corrupt 4x4 tile: first run is valid (4 pixels of idx 1), then stream truncates */
    static const uint8_t corrupt_trunc[] = {0x83u, 1u};
    uint32_t fb[8 * 12]; /* fb_width=8, fb_height=8, fb_stride=12 (4 padding pixels per row) */
    stage0_rle_tile_t tile;
    size_t i;

    for (i = 0u; i < 8u * 12u; ++i) {
        fb[i] = 0x55667788u;
    }

    tile.width = 2u;
    tile.height = 2u;
    tile.palette_count = 3u;
    tile.palette = palette;
    tile.stream = valid_2x2;
    tile.stream_len = sizeof(valid_2x2);

    /* Blit at (6, 2) with fb_width=8, fb_height=8, fb_stride=12 */
    ASSERT_EQ_U32(stage0_rle_blit_tile(&tile, fb, 8u, 8u, 12u, 6u, 2u, true), STAGE0_RLE_OK);
    ASSERT_EQ_U32(fb[2 * 12 + 6], 0x00AA5500u);
    ASSERT_EQ_U32(fb[2 * 12 + 7], 0x00FFFFFFu);
    ASSERT_EQ_U32(fb[2 * 12 + 8], 0x55667788u); /* stride padding untouched */
    ASSERT_EQ_U32(fb[3 * 12 + 6], 0x55667788u); /* idx 0 transparent preserved */
    ASSERT_EQ_U32(fb[3 * 12 + 7], 0x00AA5500u);
    ASSERT_EQ_U32(fb[3 * 12 + 8], 0x55667788u); /* stride padding untouched */

    /* Reset fb and verify corrupt streams leave every single pixel untouched */
    for (i = 0u; i < 8u * 12u; ++i) {
        fb[i] = 0xDEADBEEFu;
    }

    tile.width = 4u;
    tile.height = 4u;
    tile.stream = corrupt_bad_pal;
    tile.stream_len = sizeof(corrupt_bad_pal);
    ASSERT_EQ_U32(stage0_rle_blit_tile(&tile, fb, 8u, 8u, 12u, 0u, 0u, false),
                  STAGE0_RLE_ERR_BAD_PALETTE);
    for (i = 0u; i < 8u * 12u; ++i) {
        ASSERT_EQ_U32(fb[i], 0xDEADBEEFu);
    }

    tile.stream = corrupt_trunc;
    tile.stream_len = sizeof(corrupt_trunc);
    ASSERT_EQ_U32(stage0_rle_decode_tile(&tile, fb, 8u * 12u, 12u),
                  STAGE0_RLE_ERR_TRUNCATED);
    for (i = 0u; i < 8u * 12u; ++i) {
        ASSERT_EQ_U32(fb[i], 0xDEADBEEFu);
    }
    return true;
}

typedef struct test_case {
    const char *name;
    bool (*fn)(void);
} test_case_t;

int main(void) {
    static const test_case_t cases[] = {
        {"cold_boot_5s_timeout_boots_android", test_cold_boot_5s_timeout_boots_android},
        {"custom_15s_timeout_variant", test_custom_15s_timeout_variant},
        {"volume_keys_navigation_and_wraparound", test_volume_keys_navigation_and_wraparound},
        {"any_valid_key_cancels_auto_countdown", test_any_valid_key_cancels_auto_countdown},
        {"key_debounce_ignores_short_glitch", test_key_debounce_ignores_short_glitch},
        {"long_press_prevents_repeat_trigger", test_long_press_prevents_repeat_trigger},
        {"power_key_confirms_macos", test_power_key_confirms_macos},
        {"optional_recovery_and_bootloader_targets", test_optional_recovery_and_bootloader_targets},
        {"touch_valid_hit_and_out_of_bounds_ignored", test_touch_valid_hit_and_out_of_bounds_ignored},
        {"touch_unavailable_falls_back_to_physical_keys", test_touch_unavailable_falls_back_to_physical_keys},
        {"macos_load_failure_failback_to_android", test_macos_load_failure_failback_to_android},
        {"failback_early_confirm_with_power_key", test_failback_early_confirm_with_power_key},
        {"watchdog_periodic_pet_within_30s", test_watchdog_periodic_pet_within_30s},
        {"invalid_or_corrupted_config_falls_back_to_android", test_invalid_or_corrupted_config_falls_back_to_android},
        {"touch_reinit_succeeds_after_warm_reboot_retries", test_touch_reinit_succeeds_after_warm_reboot_retries},
        {"touch_reinit_exhausts_retries_and_falls_back_to_keys", test_touch_reinit_exhausts_retries_and_falls_back_to_keys},
        {"touch_reinit_timeout_budget_caps_retry_window", test_touch_reinit_timeout_budget_caps_retry_window},
        {"touch_sticky_held_at_boot_is_blocked_until_release", test_touch_sticky_held_at_boot_is_blocked_until_release},
        {"touch_press_release_confirms_and_hold_no_repeat", test_touch_press_release_confirms_and_hold_no_repeat},
        {"touch_drag_off_button_or_oob_release_cancels_tap", test_touch_drag_off_button_or_oob_release_cancels_tap},
        {"rle_tile_decode_and_transparent_blit_checkmark", test_rle_tile_decode_and_transparent_blit_checkmark},
        {"rle_tile_rejects_malicious_truncated_and_overflow_streams", test_rle_tile_rejects_malicious_truncated_and_overflow_streams},
        {"rle_blit_rejects_oob_coords_and_integer_overflow", test_rle_blit_rejects_oob_coords_and_integer_overflow},
        {"tick_zero_and_uint32_max_no_infinite_loop", test_tick_zero_and_uint32_max_no_infinite_loop},
        {"load_failure_edge_cases_and_debounce_reset", test_load_failure_edge_cases_and_debounce_reset},
        {"fastboot_target_alignment_and_confirm", test_fastboot_target_alignment_and_confirm},
        {"rle_blit_padded_stride_and_corrupt_stream_no_dirty_write", test_rle_blit_padded_stride_and_corrupt_stream_no_dirty_write}
    };

    size_t i;
    size_t total = sizeof(cases) / sizeof(cases[0]);
    size_t passed = 0u;

    printf("Running TB375FC Stage 0 Picker Unit Tests (%zu cases)...\n", total);
    for (i = 0u; i < total; ++i) {
        bool ok = cases[i].fn();
        printf("[%s] %02zu/%02zu %s\n", ok ? "PASS" : "FAIL", i + 1u, total, cases[i].name);
        if (ok) {
            passed += 1u;
        }
    }

    printf("Summary: %zu/%zu passed\n", passed, total);
    return (passed == total) ? 0 : 1;
}
