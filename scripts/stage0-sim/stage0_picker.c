/*
 * TB375FC Stage 0 Dual-Boot Picker State Machine & Zero-Malloc RLE Tile Implementation
 *
 * Pure C99, zero dynamic allocation, freestanding-compatible.
 */

#include "stage0_picker.h"

static void zero_bytes(void *dst, size_t len) {
    volatile uint8_t *p = (volatile uint8_t *)dst;
    size_t i;
    for (i = 0u; i < len; ++i) {
        p[i] = 0u;
    }
}

static void copy_bytes(void *dst, const void *src, size_t len) {
    volatile uint8_t *d = (volatile uint8_t *)dst;
    const volatile uint8_t *s = (const volatile uint8_t *)src;
    size_t i;
    for (i = 0u; i < len; ++i) {
        d[i] = s[i];
    }
}

static bool target_is_valid(stage0_target_t target) {
    return target == STAGE0_PICKER_TARGET_ANDROID ||
           target == STAGE0_PICKER_TARGET_MACOS ||
           target == STAGE0_PICKER_TARGET_FASTBOOT ||
           target == STAGE0_PICKER_TARGET_RECOVERY ||
           target == STAGE0_PICKER_TARGET_BOOTLOADER;
}

static stage0_action_t target_to_action(stage0_target_t target) {
    switch (target) {
    case STAGE0_PICKER_TARGET_ANDROID:
        return STAGE0_ACTION_BOOT_ANDROID;
    case STAGE0_PICKER_TARGET_MACOS:
        return STAGE0_ACTION_BOOT_MACOS;
    case STAGE0_PICKER_TARGET_FASTBOOT:
        return STAGE0_ACTION_BOOT_FASTBOOT;
    case STAGE0_PICKER_TARGET_RECOVERY:
        return STAGE0_ACTION_BOOT_RECOVERY;
    case STAGE0_PICKER_TARGET_BOOTLOADER:
        return STAGE0_ACTION_BOOT_BOOTLOADER;
    default:
        return STAGE0_ACTION_BOOT_ANDROID;
    }
}

static uint32_t ms_to_display_sec(uint32_t ms) {
    if (ms == 0u) {
        return 0u;
    }
    return (ms + 999u) / 1000u;
}

static bool is_single_key_bit(uint32_t mask) {
    return mask != 0u && ((mask & (mask - 1u)) == 0u);
}

static uint32_t saturating_add_u32(uint32_t a, uint32_t b) {
    if (a > UINT32_MAX - b) {
        return UINT32_MAX;
    }
    return a + b;
}

static void emit_pet_watchdog(stage0_picker_t *picker, uint64_t at_ms) {
    picker->last_watchdog_ms = at_ms;
    picker->watchdog_pet_count += 1u;
    if (picker->callbacks.pet_watchdog != NULL) {
        picker->callbacks.pet_watchdog(picker->callbacks.user_ctx, at_ms);
    }
}

static void emit_redraw(stage0_picker_t *picker, stage0_redraw_reason_t reason) {
    stage0_view_model_t view;
    stage0_picker_get_view_model(picker, reason, &view);
    picker->redraw_count += 1u;
    if (picker->callbacks.redraw != NULL) {
        picker->callbacks.redraw(picker->callbacks.user_ctx, &view);
    }
}

static void decide_target(stage0_picker_t *picker,
                          stage0_target_t target,
                          stage0_decision_reason_t reason) {
    picker->state = STAGE0_STATE_DECIDED;
    picker->action = target_to_action(target);
    picker->reason = reason;
    picker->countdown_active = false;
    picker->countdown_remaining_ms = 0u;
}

static bool find_target_index(const stage0_picker_config_t *cfg,
                              stage0_target_t target,
                              uint32_t *out_index) {
    uint32_t i;
    for (i = 0u; i < cfg->item_count; ++i) {
        if (cfg->items[i].target == target) {
            if (out_index != NULL) {
                *out_index = i;
            }
            return true;
        }
    }
    return false;
}

static void reset_touch_gesture_state(stage0_picker_t *picker) {
    picker->touch_seen_sample = false;
    picker->touch_sticky_blocked = false;
    picker->touch_is_down = false;
    picker->touch_drag_cancelled = false;
    picker->touch_down_item = -1;
}

static void apply_touch_probe_outcome(stage0_picker_t *picker,
                                      bool probe_ok,
                                      bool allow_redraw) {
    if (picker->touch_init_state != STAGE0_TOUCH_INIT_PROBING) {
        return;
    }

    picker->touch_probe_attempts += 1u;

    if (probe_ok) {
        picker->touch_init_state = STAGE0_TOUCH_INIT_READY;
        reset_touch_gesture_state(picker);
        if (allow_redraw && picker->state == STAGE0_STATE_MENU) {
            emit_redraw(picker, STAGE0_REDRAW_TOUCH_READY);
        }
        return;
    }

    if (picker->touch_probe_attempts >= picker->config.touch.reinit_max_retries) {
        picker->touch_init_state = STAGE0_TOUCH_INIT_FALLBACK_KEYS;
        reset_touch_gesture_state(picker);
        if (allow_redraw && picker->state == STAGE0_STATE_MENU) {
            emit_redraw(picker, STAGE0_REDRAW_TOUCH_FALLBACK);
        }
        return;
    }

    picker->touch_reinit_next_probe_ms =
        picker->now_ms + (uint64_t)picker->config.touch.reinit_interval_ms;
}

static void service_touch_reinit(stage0_picker_t *picker, uint32_t delta_ms) {
    if (picker->touch_init_state != STAGE0_TOUCH_INIT_PROBING) {
        return;
    }

    picker->touch_reinit_elapsed_ms =
        saturating_add_u32(picker->touch_reinit_elapsed_ms, delta_ms);

    if (picker->config.touch.reinit_timeout_ms > 0u &&
        picker->touch_reinit_elapsed_ms >= picker->config.touch.reinit_timeout_ms) {
        picker->touch_init_state = STAGE0_TOUCH_INIT_FALLBACK_KEYS;
        reset_touch_gesture_state(picker);
        if (picker->state == STAGE0_STATE_MENU) {
            emit_redraw(picker, STAGE0_REDRAW_TOUCH_FALLBACK);
        }
        return;
    }

    if (picker->callbacks.probe_touch == NULL) {
        return;
    }

    if (picker->touch_init_state == STAGE0_TOUCH_INIT_PROBING &&
        picker->now_ms >= picker->touch_reinit_next_probe_ms) {
        bool ok = picker->callbacks.probe_touch(picker->callbacks.user_ctx,
                                                picker->touch_probe_attempts);
        apply_touch_probe_outcome(picker, ok, true);
    }
}

void stage0_picker_default_config(stage0_picker_config_t *cfg) {
    if (cfg == NULL) {
        return;
    }
    zero_bytes(cfg, sizeof(*cfg));

    cfg->default_target = STAGE0_PICKER_TARGET_ANDROID;
    cfg->timeout_ms = 5000u;
    cfg->watchdog_interval_ms = 1000u;
    cfg->debounce_ms = 50u;
    cfg->failback_timeout_ms = 3000u;

    cfg->item_count = 3u;
    cfg->items[0].target = STAGE0_PICKER_TARGET_ANDROID;
    cfg->items[0].touch_rect.x = 200;
    cfg->items[0].touch_rect.y = 400;
    cfg->items[0].touch_rect.width = 1200;
    cfg->items[0].touch_rect.height = 180;

    cfg->items[1].target = STAGE0_PICKER_TARGET_MACOS;
    cfg->items[1].touch_rect.x = 200;
    cfg->items[1].touch_rect.y = 640;
    cfg->items[1].touch_rect.width = 1200;
    cfg->items[1].touch_rect.height = 180;

    cfg->items[2].target = STAGE0_PICKER_TARGET_BOOTLOADER;
    cfg->items[2].touch_rect.x = 200;
    cfg->items[2].touch_rect.y = 880;
    cfg->items[2].touch_rect.width = 1200;
    cfg->items[2].touch_rect.height = 180;

    cfg->touch.available = false;
    cfg->touch.tap_selected_confirms = false;
    cfg->touch.screen_width = 2944;
    cfg->touch.screen_height = 1840;
    cfg->touch.origin_offset_x = 0;
    cfg->touch.origin_offset_y = 0;
    cfg->touch.require_reinit = false;
    cfg->touch.reinit_max_retries = 4u;
    cfg->touch.reinit_interval_ms = 150u;
    cfg->touch.reinit_timeout_ms = 1000u;
    cfg->touch.ignore_initial_held_touch = true;
}

bool stage0_picker_config_is_valid(const stage0_picker_config_t *cfg) {
    uint32_t i;
    uint32_t j;
    bool has_android = false;
    bool has_default = false;

    if (cfg == NULL) {
        return false;
    }
    if (!target_is_valid(cfg->default_target)) {
        return false;
    }
    if (cfg->timeout_ms == 0u || cfg->timeout_ms > STAGE0_PICKER_MAX_TIMEOUT_MS) {
        return false;
    }
    if (cfg->watchdog_interval_ms == 0u ||
        cfg->watchdog_interval_ms > STAGE0_PICKER_MAX_WATCHDOG_INTERVAL_MS) {
        return false;
    }
    if (cfg->debounce_ms > STAGE0_PICKER_MAX_DEBOUNCE_MS) {
        return false;
    }
    if (cfg->failback_timeout_ms == 0u ||
        cfg->failback_timeout_ms > STAGE0_PICKER_MAX_FAILBACK_MS) {
        return false;
    }
    if (cfg->item_count < 2u || cfg->item_count > STAGE0_PICKER_MAX_ITEMS) {
        return false;
    }

    for (i = 0u; i < cfg->item_count; ++i) {
        if (!target_is_valid(cfg->items[i].target)) {
            return false;
        }
        if (cfg->items[i].target == STAGE0_PICKER_TARGET_ANDROID) {
            has_android = true;
        }
        if (cfg->items[i].target == cfg->default_target) {
            has_default = true;
        }
        for (j = i + 1u; j < cfg->item_count; ++j) {
            if (cfg->items[i].target == cfg->items[j].target) {
                return false;
            }
        }
    }

    if (!has_android || !has_default) {
        return false;
    }

    if (cfg->touch.available) {
        if (cfg->touch.screen_width <= 0 || cfg->touch.screen_height <= 0) {
            return false;
        }
        if (cfg->touch.require_reinit) {
            if (cfg->touch.reinit_max_retries == 0u ||
                cfg->touch.reinit_max_retries > STAGE0_TOUCH_MAX_REINIT_RETRIES) {
                return false;
            }
            if (cfg->touch.reinit_interval_ms == 0u ||
                cfg->touch.reinit_interval_ms > STAGE0_TOUCH_MAX_REINIT_INTERVAL_MS) {
                return false;
            }
            if (cfg->touch.reinit_timeout_ms > STAGE0_TOUCH_MAX_REINIT_TIMEOUT_MS) {
                return false;
            }
        }
    }

    return true;
}

bool stage0_picker_init(stage0_picker_t *picker,
                        const stage0_picker_config_t *cfg,
                        const stage0_picker_callbacks_t *callbacks) {
    uint32_t default_idx = 0u;

    if (picker == NULL) {
        return false;
    }

    zero_bytes(picker, sizeof(*picker));
    reset_touch_gesture_state(picker);
    if (callbacks != NULL) {
        copy_bytes(&picker->callbacks, callbacks, sizeof(picker->callbacks));
    }

    if (!stage0_picker_config_is_valid(cfg)) {
        /* Fail-safe: immediately fall back to stock Android without drawing menu. */
        stage0_picker_default_config(&picker->config);
        picker->selected_index = 0u;
        picker->touch_init_state = STAGE0_TOUCH_INIT_DISABLED;
        emit_pet_watchdog(picker, 0u);
        decide_target(picker, STAGE0_PICKER_TARGET_ANDROID, STAGE0_REASON_CONFIG_INVALID);
        return false;
    }

    copy_bytes(&picker->config, cfg, sizeof(picker->config));
    (void)find_target_index(&picker->config, picker->config.default_target, &default_idx);
    picker->selected_index = default_idx;

    picker->state = STAGE0_STATE_MENU;
    picker->action = STAGE0_ACTION_NONE;
    picker->reason = STAGE0_REASON_NONE;

    picker->countdown_active = true;
    picker->countdown_remaining_ms = picker->config.timeout_ms;
    picker->last_drawn_countdown_sec = ms_to_display_sec(picker->countdown_remaining_ms);

    if (!picker->config.touch.available) {
        picker->touch_init_state = STAGE0_TOUCH_INIT_DISABLED;
    } else if (!picker->config.touch.require_reinit) {
        picker->touch_init_state = STAGE0_TOUCH_INIT_READY;
    } else {
        picker->touch_init_state = STAGE0_TOUCH_INIT_PROBING;
        picker->touch_probe_attempts = 0u;
        picker->touch_reinit_elapsed_ms = 0u;
        picker->touch_reinit_next_probe_ms = 0u;
        if (picker->callbacks.probe_touch != NULL) {
            bool ok = picker->callbacks.probe_touch(picker->callbacks.user_ctx, 0u);
            apply_touch_probe_outcome(picker, ok, false);
        }
    }

    /* Pet TOPRGU watchdog immediately upon entering Stage 0 menu, then draw initial UI. */
    emit_pet_watchdog(picker, 0u);
    emit_redraw(picker, STAGE0_REDRAW_INIT);
    return true;
}

static void apply_valid_key(stage0_picker_t *picker, uint32_t key_mask) {
    if (picker->state == STAGE0_STATE_FAILBACK_WAIT) {
        if (key_mask == STAGE0_KEY_POWER) {
            picker->failback_remaining_ms = 0u;
            decide_target(picker,
                          STAGE0_PICKER_TARGET_ANDROID,
                          STAGE0_REASON_FAILBACK_USER_CONFIRM);
        }
        return;
    }

    if (picker->state != STAGE0_STATE_MENU) {
        return;
    }

    /* Any valid physical key cancels the auto-boot countdown. */
    if (picker->countdown_active) {
        picker->countdown_active = false;
        picker->countdown_remaining_ms = 0u;
    }

    if (key_mask == STAGE0_KEY_VOL_UP) {
        if (picker->selected_index == 0u) {
            picker->selected_index = picker->config.item_count - 1u;
        } else {
            picker->selected_index -= 1u;
        }
        emit_redraw(picker, STAGE0_REDRAW_SELECTION_CHANGED);
    } else if (key_mask == STAGE0_KEY_VOL_DOWN) {
        picker->selected_index = (picker->selected_index + 1u) % picker->config.item_count;
        emit_redraw(picker, STAGE0_REDRAW_SELECTION_CHANGED);
    } else if (key_mask == STAGE0_KEY_POWER) {
        stage0_target_t chosen = picker->config.items[picker->selected_index].target;
        decide_target(picker, chosen, STAGE0_REASON_USER_KEY_CONFIRM);
    }
}

static void evaluate_key_debounce(stage0_picker_t *picker) {
    if (picker->key_latched) {
        return;
    }
    if (picker->candidate_key_mask == STAGE0_KEY_NONE) {
        return;
    }
    if (!is_single_key_bit(picker->candidate_key_mask)) {
        /* Multi-key chord is ignored and latched until all keys are released. */
        picker->key_latched = true;
        return;
    }
    if (picker->candidate_stable_ms >= picker->config.debounce_ms) {
        uint32_t accepted = picker->candidate_key_mask;
        picker->key_latched = true;
        apply_valid_key(picker, accepted);
    }
}

static void handle_key_state(stage0_picker_t *picker, uint32_t raw_key_mask) {
    uint32_t masked = raw_key_mask & STAGE0_KEY_ALL_MASK;
    picker->current_key_mask = masked;

    if (masked == STAGE0_KEY_NONE) {
        picker->candidate_key_mask = STAGE0_KEY_NONE;
        picker->candidate_stable_ms = 0u;
        picker->key_latched = false;
        return;
    }

    if (picker->key_latched) {
        return;
    }

    if (masked != picker->candidate_key_mask) {
        picker->candidate_key_mask = masked;
        picker->candidate_stable_ms = 0u;
    }

    /* Support debounce_ms == 0 immediately when key state is set. */
    evaluate_key_debounce(picker);
}

static void service_watchdog(stage0_picker_t *picker) {
    uint32_t interval = picker->config.watchdog_interval_ms;
    if ((picker->now_ms - picker->last_watchdog_ms) >= (uint64_t)interval) {
        emit_pet_watchdog(picker, picker->now_ms);
    }
}

static void handle_tick(stage0_picker_t *picker, uint32_t delta_ms) {
    if (delta_ms == 0u || picker->state == STAGE0_STATE_DECIDED) {
        return;
    }

    picker->now_ms += (uint64_t)delta_ms;

    /* 1. Always keep TOPRGU watchdog fed while waiting in menu or failback. */
    service_watchdog(picker);

    /* 2. Advance warm-reboot touch re-initialization retries if probing. */
    if (picker->state == STAGE0_STATE_MENU) {
        service_touch_reinit(picker, delta_ms);
    }

    /* 3. Advance key debounce timer if a key is steadily held. */
    if (!picker->key_latched &&
        picker->candidate_key_mask != STAGE0_KEY_NONE &&
        picker->current_key_mask == picker->candidate_key_mask) {
        picker->candidate_stable_ms =
            saturating_add_u32(picker->candidate_stable_ms, delta_ms);
        evaluate_key_debounce(picker);
        if (picker->state == STAGE0_STATE_DECIDED) {
            return;
        }
    }

    /* 4. Advance active countdown or failback timer. */
    if (picker->state == STAGE0_STATE_MENU) {
        if (picker->countdown_active) {
            if (delta_ms >= picker->countdown_remaining_ms) {
                picker->countdown_remaining_ms = 0u;
                decide_target(picker,
                              picker->config.default_target,
                              STAGE0_REASON_TIMEOUT_DEFAULT);
            } else {
                uint32_t sec;
                picker->countdown_remaining_ms -= delta_ms;
                sec = ms_to_display_sec(picker->countdown_remaining_ms);
                if (sec != picker->last_drawn_countdown_sec) {
                    picker->last_drawn_countdown_sec = sec;
                    emit_redraw(picker, STAGE0_REDRAW_COUNTDOWN_TICK);
                }
            }
        }
    } else if (picker->state == STAGE0_STATE_FAILBACK_WAIT) {
        if (delta_ms >= picker->failback_remaining_ms) {
            picker->failback_remaining_ms = 0u;
            decide_target(picker,
                          STAGE0_PICKER_TARGET_ANDROID,
                          STAGE0_REASON_FAILBACK_TIMEOUT);
        } else {
            uint32_t sec;
            picker->failback_remaining_ms -= delta_ms;
            sec = ms_to_display_sec(picker->failback_remaining_ms);
            if (sec != picker->last_drawn_failback_sec) {
                picker->last_drawn_failback_sec = sec;
                emit_redraw(picker, STAGE0_REDRAW_FAILBACK_TICK);
            }
        }
    }
}

static bool point_in_rect(int32_t x, int32_t y, const stage0_rect_t *r) {
    int64_t right;
    int64_t bottom;

    if (r->width <= 0 || r->height <= 0) {
        return false;
    }
    right = (int64_t)r->x + (int64_t)r->width;
    bottom = (int64_t)r->y + (int64_t)r->height;
    return (int64_t)x >= (int64_t)r->x &&
           (int64_t)y >= (int64_t)r->y &&
           (int64_t)x < right &&
           (int64_t)y < bottom;
}

static int32_t touch_hit_item(const stage0_picker_t *picker,
                              int32_t raw_x,
                              int32_t raw_y) {
    int64_t adj_x64;
    int64_t adj_y64;
    int32_t adj_x;
    int32_t adj_y;
    uint32_t i;

    adj_x64 = (int64_t)raw_x - (int64_t)picker->config.touch.origin_offset_x;
    adj_y64 = (int64_t)raw_y - (int64_t)picker->config.touch.origin_offset_y;

    if (adj_x64 < 0 || adj_y64 < 0 ||
        adj_x64 >= (int64_t)picker->config.touch.screen_width ||
        adj_y64 >= (int64_t)picker->config.touch.screen_height) {
        return -1;
    }

    adj_x = (int32_t)adj_x64;
    adj_y = (int32_t)adj_y64;

    for (i = 0u; i < picker->config.item_count; ++i) {
        if (point_in_rect(adj_x, adj_y, &picker->config.items[i].touch_rect)) {
            return (int32_t)i;
        }
    }
    return -1;
}

static void apply_touch_item_activation(stage0_picker_t *picker, uint32_t item_index) {
    bool was_countdown_active = picker->countdown_active;
    picker->countdown_active = false;
    picker->countdown_remaining_ms = 0u;

    if (item_index == picker->selected_index) {
        if (picker->config.touch.tap_selected_confirms) {
            decide_target(picker,
                          picker->config.items[item_index].target,
                          STAGE0_REASON_USER_TOUCH_CONFIRM);
        } else if (was_countdown_active) {
            emit_redraw(picker, STAGE0_REDRAW_COUNTDOWN_CANCELLED);
        }
    } else {
        picker->selected_index = item_index;
        emit_redraw(picker, STAGE0_REDRAW_SELECTION_CHANGED);
    }
}

static bool touch_input_is_ready(const stage0_picker_t *picker) {
    return picker->config.touch.available &&
           picker->touch_init_state == STAGE0_TOUCH_INIT_READY;
}

static void handle_touch_tap(stage0_picker_t *picker, int32_t raw_x, int32_t raw_y) {
    int32_t hit;

    if (picker->state != STAGE0_STATE_MENU) {
        return;
    }
    if (!touch_input_is_ready(picker)) {
        /* Touch disabled, still probing, or degraded to physical keys. */
        return;
    }

    hit = touch_hit_item(picker, raw_x, raw_y);
    if (hit < 0) {
        return;
    }
    apply_touch_item_activation(picker, (uint32_t)hit);
}

static void handle_touch_state(stage0_picker_t *picker,
                               bool pressed,
                               int32_t raw_x,
                               int32_t raw_y) {
    int32_t hit;

    if (picker->state != STAGE0_STATE_MENU) {
        return;
    }
    if (!touch_input_is_ready(picker)) {
        return;
    }

    if (!picker->touch_seen_sample) {
        picker->touch_seen_sample = true;
        if (pressed && picker->config.touch.ignore_initial_held_touch) {
            picker->touch_sticky_blocked = true;
            return;
        }
    }

    if (picker->touch_sticky_blocked) {
        if (!pressed) {
            picker->touch_sticky_blocked = false;
            picker->touch_is_down = false;
            picker->touch_drag_cancelled = false;
            picker->touch_down_item = -1;
        }
        return;
    }

    hit = touch_hit_item(picker, raw_x, raw_y);

    if (pressed) {
        if (!picker->touch_is_down) {
            /* Clean press edge: latch down item, do not activate until release. */
            picker->touch_is_down = true;
            picker->touch_down_item = hit;
            picker->touch_drag_cancelled = (hit < 0);
        } else {
            /* Continuous hold: cancel gesture if finger leaves original button. */
            if (!picker->touch_drag_cancelled && hit != picker->touch_down_item) {
                picker->touch_drag_cancelled = true;
            }
        }
        return;
    }

    /* Release edge */
    if (picker->touch_is_down) {
        int32_t down_item = picker->touch_down_item;
        bool cancelled = picker->touch_drag_cancelled;

        picker->touch_is_down = false;
        picker->touch_down_item = -1;
        picker->touch_drag_cancelled = false;

        if (!cancelled && down_item >= 0 && hit == down_item) {
            apply_touch_item_activation(picker, (uint32_t)down_item);
        }
    }
}

static void handle_load_failed(stage0_picker_t *picker, int32_t error_code) {
    if (picker->state != STAGE0_STATE_DECIDED) {
        return;
    }
    /* Android itself is the ultimate fallback; only non-Android loads enter failback wait. */
    if (picker->action == STAGE0_ACTION_BOOT_ANDROID ||
        picker->action == STAGE0_ACTION_NONE) {
        return;
    }

    picker->state = STAGE0_STATE_FAILBACK_WAIT;
    picker->action = STAGE0_ACTION_NONE;
    picker->reason = STAGE0_REASON_NONE;
    picker->last_error_code = error_code;
    picker->failback_remaining_ms = picker->config.failback_timeout_ms;
    picker->last_drawn_failback_sec = ms_to_display_sec(picker->failback_remaining_ms);

    /* Clear stale key debounce state and latch if any key is currently held. */
    picker->candidate_key_mask = STAGE0_KEY_NONE;
    picker->candidate_stable_ms = 0u;
    if (picker->current_key_mask != STAGE0_KEY_NONE) {
        picker->key_latched = true;
    }

    /* Ensure watchdog is fresh before entering failback wait screen. */
    emit_pet_watchdog(picker, picker->now_ms);
    emit_redraw(picker, STAGE0_REDRAW_FAILBACK_ENTERED);
}

stage0_action_t stage0_picker_handle_event(stage0_picker_t *picker,
                                           const stage0_event_t *event) {
    if (picker == NULL) {
        return STAGE0_ACTION_BOOT_ANDROID;
    }
    if (event == NULL) {
        return picker->action;
    }

    switch (event->type) {
    case STAGE0_EVENT_TICK:
        handle_tick(picker, event->data.delta_ms);
        break;
    case STAGE0_EVENT_KEY_STATE:
        handle_key_state(picker, event->data.key_mask);
        break;
    case STAGE0_EVENT_TOUCH_TAP:
        handle_touch_tap(picker, event->data.touch.raw_x, event->data.touch.raw_y);
        break;
    case STAGE0_EVENT_TOUCH_STATE:
        handle_touch_state(picker,
                           event->data.touch_state.pressed,
                           event->data.touch_state.raw_x,
                           event->data.touch_state.raw_y);
        break;
    case STAGE0_EVENT_TOUCH_PROBE_RESULT:
        apply_touch_probe_outcome(picker, event->data.touch_probe_ok, true);
        break;
    case STAGE0_EVENT_LOAD_FAILED:
        handle_load_failed(picker, event->data.error_code);
        break;
    default:
        break;
    }

    return picker->action;
}

stage0_action_t stage0_picker_tick(stage0_picker_t *picker, uint32_t delta_ms) {
    stage0_event_t ev;
    ev.type = STAGE0_EVENT_TICK;
    ev.data.delta_ms = delta_ms;
    return stage0_picker_handle_event(picker, &ev);
}

stage0_action_t stage0_picker_set_key_state(stage0_picker_t *picker, uint32_t key_mask) {
    stage0_event_t ev;
    ev.type = STAGE0_EVENT_KEY_STATE;
    ev.data.key_mask = key_mask;
    return stage0_picker_handle_event(picker, &ev);
}

stage0_action_t stage0_picker_touch_tap(stage0_picker_t *picker, int32_t raw_x, int32_t raw_y) {
    stage0_event_t ev;
    ev.type = STAGE0_EVENT_TOUCH_TAP;
    ev.data.touch.raw_x = raw_x;
    ev.data.touch.raw_y = raw_y;
    return stage0_picker_handle_event(picker, &ev);
}

stage0_action_t stage0_picker_set_touch_state(stage0_picker_t *picker,
                                              bool pressed,
                                              int32_t raw_x,
                                              int32_t raw_y) {
    stage0_event_t ev;
    ev.type = STAGE0_EVENT_TOUCH_STATE;
    ev.data.touch_state.pressed = pressed;
    ev.data.touch_state.raw_x = raw_x;
    ev.data.touch_state.raw_y = raw_y;
    return stage0_picker_handle_event(picker, &ev);
}

stage0_action_t stage0_picker_report_touch_probe(stage0_picker_t *picker, bool probe_ok) {
    stage0_event_t ev;
    ev.type = STAGE0_EVENT_TOUCH_PROBE_RESULT;
    ev.data.touch_probe_ok = probe_ok;
    return stage0_picker_handle_event(picker, &ev);
}

stage0_action_t stage0_picker_report_load_failure(stage0_picker_t *picker, int32_t error_code) {
    stage0_event_t ev;
    ev.type = STAGE0_EVENT_LOAD_FAILED;
    ev.data.error_code = error_code;
    return stage0_picker_handle_event(picker, &ev);
}

void stage0_picker_prime_touch_state(stage0_picker_t *picker, bool initially_pressed) {
    if (picker == NULL) {
        return;
    }
    picker->touch_seen_sample = true;
    picker->touch_sticky_blocked = initially_pressed;
    picker->touch_is_down = false;
    picker->touch_drag_cancelled = false;
    picker->touch_down_item = -1;
}

stage0_action_t stage0_picker_get_action(const stage0_picker_t *picker) {
    if (picker == NULL) {
        return STAGE0_ACTION_BOOT_ANDROID;
    }
    return picker->action;
}

stage0_state_t stage0_picker_get_state(const stage0_picker_t *picker) {
    if (picker == NULL) {
        return STAGE0_STATE_DECIDED;
    }
    return picker->state;
}

stage0_target_t stage0_picker_get_selected_target(const stage0_picker_t *picker) {
    if (picker == NULL || picker->selected_index >= picker->config.item_count) {
        return STAGE0_PICKER_TARGET_ANDROID;
    }
    return picker->config.items[picker->selected_index].target;
}

stage0_touch_init_state_t stage0_picker_get_touch_init_state(const stage0_picker_t *picker) {
    if (picker == NULL) {
        return STAGE0_TOUCH_INIT_DISABLED;
    }
    return picker->touch_init_state;
}

void stage0_picker_get_view_model(const stage0_picker_t *picker,
                                  stage0_redraw_reason_t reason,
                                  stage0_view_model_t *out_view) {
    if (out_view == NULL) {
        return;
    }
    zero_bytes(out_view, sizeof(*out_view));
    if (picker == NULL) {
        out_view->state = STAGE0_STATE_DECIDED;
        out_view->selected_target = STAGE0_PICKER_TARGET_ANDROID;
        out_view->touch_init_state = STAGE0_TOUCH_INIT_DISABLED;
        return;
    }

    out_view->state = picker->state;
    out_view->reason = reason;
    out_view->selected_index = picker->selected_index;
    out_view->selected_target = stage0_picker_get_selected_target(picker);
    out_view->item_count = picker->config.item_count;
    out_view->countdown_active = picker->countdown_active;
    out_view->countdown_remaining_ms = picker->countdown_remaining_ms;
    out_view->countdown_remaining_sec = ms_to_display_sec(picker->countdown_remaining_ms);
    out_view->failback_remaining_ms = picker->failback_remaining_ms;
    out_view->failback_remaining_sec = ms_to_display_sec(picker->failback_remaining_ms);
    out_view->last_error_code = picker->last_error_code;
    out_view->touch_init_state = picker->touch_init_state;
}

/* ============================================================================
 * Zero-Malloc Palette-Indexed RLE Tile Decoder Primitives (STAGE0_RLE_V1)
 * ============================================================================ */

static stage0_rle_status_t rle_validate_tile_header(const stage0_rle_tile_t *tile) {
    if (tile == NULL || tile->palette == NULL || tile->stream == NULL) {
        return STAGE0_RLE_ERR_INVALID_ARG;
    }
    if (tile->width == 0u || tile->height == 0u ||
        tile->width > STAGE0_RLE_MAX_TILE_DIM ||
        tile->height > STAGE0_RLE_MAX_TILE_DIM) {
        return STAGE0_RLE_ERR_INVALID_ARG;
    }
    if (tile->palette_count == 0u || tile->palette_count > STAGE0_RLE_MAX_PALETTE) {
        return STAGE0_RLE_ERR_INVALID_ARG;
    }
    if (tile->stream_len == 0u) {
        return STAGE0_RLE_ERR_TRUNCATED;
    }
    return STAGE0_RLE_OK;
}

static stage0_rle_status_t rle_validate_stream(const stage0_rle_tile_t *tile) {
    size_t pos = 0u;
    size_t total_pixels = (size_t)tile->width * (size_t)tile->height;
    size_t produced = 0u;

    while (produced < total_pixels) {
        uint8_t ctrl;
        size_t count;

        if (pos >= tile->stream_len) {
            return STAGE0_RLE_ERR_TRUNCATED;
        }
        ctrl = tile->stream[pos++];
        count = (size_t)(ctrl & 0x7Fu) + 1u;

        if (count > total_pixels - produced) {
            return STAGE0_RLE_ERR_OVERFLOW;
        }

        if ((ctrl & 0x80u) != 0u) {
            uint8_t idx;
            if (pos >= tile->stream_len) {
                return STAGE0_RLE_ERR_TRUNCATED;
            }
            idx = tile->stream[pos++];
            if ((uint32_t)idx >= tile->palette_count) {
                return STAGE0_RLE_ERR_BAD_PALETTE;
            }
        } else {
            size_t k;
            if (count > tile->stream_len - pos) {
                return STAGE0_RLE_ERR_TRUNCATED;
            }
            for (k = 0u; k < count; ++k) {
                uint8_t idx = tile->stream[pos++];
                if ((uint32_t)idx >= tile->palette_count) {
                    return STAGE0_RLE_ERR_BAD_PALETTE;
                }
            }
        }

        produced += count;
    }

    if (pos != tile->stream_len) {
        return STAGE0_RLE_ERR_OVERFLOW;
    }

    return STAGE0_RLE_OK;
}

static stage0_rle_status_t rle_decode_internal(const stage0_rle_tile_t *tile,
                                               uint32_t *dst_origin,
                                               uint32_t dst_stride_pixels,
                                               bool transparent_index0) {
    stage0_rle_status_t status;
    size_t pos = 0u;
    size_t total_pixels = (size_t)tile->width * (size_t)tile->height;
    size_t produced = 0u;
    uint32_t x = 0u;
    uint32_t y = 0u;

    /* Pre-validate entire stream with zero memory so corrupt payloads never dirty dst_origin. */
    status = rle_validate_stream(tile);
    if (status != STAGE0_RLE_OK) {
        return status;
    }

    while (produced < total_pixels) {
        uint8_t ctrl = tile->stream[pos++];
        size_t count = (size_t)(ctrl & 0x7Fu) + 1u;

        if ((ctrl & 0x80u) != 0u) {
            uint8_t idx = tile->stream[pos++];
            uint32_t color = tile->palette[idx];
            size_t k;

            for (k = 0u; k < count; ++k) {
                if (!transparent_index0 || idx != 0u) {
                    dst_origin[(size_t)y * (size_t)dst_stride_pixels + (size_t)x] = color;
                }
                x += 1u;
                if (x == tile->width) {
                    x = 0u;
                    y += 1u;
                }
            }
        } else {
            size_t k;

            for (k = 0u; k < count; ++k) {
                uint8_t idx = tile->stream[pos++];
                if (!transparent_index0 || idx != 0u) {
                    dst_origin[(size_t)y * (size_t)dst_stride_pixels + (size_t)x] =
                        tile->palette[idx];
                }
                x += 1u;
                if (x == tile->width) {
                    x = 0u;
                    y += 1u;
                }
            }
        }

        produced += count;
    }

    return STAGE0_RLE_OK;
}

stage0_rle_status_t stage0_rle_decode_tile(const stage0_rle_tile_t *tile,
                                           uint32_t *dst_fb,
                                           size_t dst_capacity_pixels,
                                           uint32_t dst_stride_pixels) {
    stage0_rle_status_t status;
    size_t required_pixels;

    if (dst_fb == NULL) {
        return STAGE0_RLE_ERR_INVALID_ARG;
    }
    status = rle_validate_tile_header(tile);
    if (status != STAGE0_RLE_OK) {
        return status;
    }
    if (dst_stride_pixels < tile->width) {
        return STAGE0_RLE_ERR_INVALID_ARG;
    }
    if ((size_t)tile->height > SIZE_MAX / (size_t)dst_stride_pixels) {
        return STAGE0_RLE_ERR_BUF_TOO_SMALL;
    }
    required_pixels = (size_t)tile->height * (size_t)dst_stride_pixels;
    if (dst_capacity_pixels < required_pixels) {
        return STAGE0_RLE_ERR_BUF_TOO_SMALL;
    }

    return rle_decode_internal(tile, dst_fb, dst_stride_pixels, false);
}

stage0_rle_status_t stage0_rle_blit_tile(const stage0_rle_tile_t *tile,
                                         uint32_t *dst_fb,
                                         uint32_t fb_width,
                                         uint32_t fb_height,
                                         uint32_t fb_stride_pixels,
                                         uint32_t dst_x,
                                         uint32_t dst_y,
                                         bool transparent_index0) {
    stage0_rle_status_t status;
    uint64_t end_y64;
    uint64_t stride64;
    uint64_t origin_off64;
    size_t origin_offset;

    if (dst_fb == NULL || fb_width == 0u || fb_height == 0u || fb_stride_pixels < fb_width) {
        return STAGE0_RLE_ERR_INVALID_ARG;
    }
    status = rle_validate_tile_header(tile);
    if (status != STAGE0_RLE_OK) {
        return status;
    }
    if (dst_x > fb_width || tile->width > fb_width - dst_x ||
        dst_y > fb_height || tile->height > fb_height - dst_y) {
        return STAGE0_RLE_ERR_OUT_OF_BOUNDS;
    }

    end_y64 = (uint64_t)dst_y + (uint64_t)tile->height;
    stride64 = (uint64_t)fb_stride_pixels;
    if (end_y64 > (uint64_t)SIZE_MAX / stride64) {
        return STAGE0_RLE_ERR_OUT_OF_BOUNDS;
    }
    origin_off64 = (uint64_t)dst_y * stride64 + (uint64_t)dst_x;
    if (origin_off64 > (uint64_t)SIZE_MAX) {
        return STAGE0_RLE_ERR_OUT_OF_BOUNDS;
    }
    origin_offset = (size_t)origin_off64;

    return rle_decode_internal(tile, dst_fb + origin_offset, fb_stride_pixels, transparent_index0);
}
