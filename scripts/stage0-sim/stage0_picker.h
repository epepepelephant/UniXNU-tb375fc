/*
 * TB375FC Stage 0 Dual-Boot Picker State Machine & Zero-Malloc RLE Tile Primitives
 *
 * Pure C99, freestanding-compatible (no dynamic allocation, no libc I/O).
 * Designed to run identically in bare-metal AArch64 Stage 0 and Linux host tests.
 */

#ifndef STAGE0_PICKER_H
#define STAGE0_PICKER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define STAGE0_PICKER_MAX_ITEMS 4u
#define STAGE0_PICKER_MAX_TIMEOUT_MS 300000u
#define STAGE0_PICKER_MAX_WATCHDOG_INTERVAL_MS 25000u
#define STAGE0_PICKER_MAX_DEBOUNCE_MS 1000u
#define STAGE0_PICKER_MAX_FAILBACK_MS 60000u

/* Warm-reboot touch re-initialization bounds */
#define STAGE0_TOUCH_MAX_REINIT_RETRIES 16u
#define STAGE0_TOUCH_MAX_REINIT_INTERVAL_MS 5000u
#define STAGE0_TOUCH_MAX_REINIT_TIMEOUT_MS 15000u

/* Zero-malloc palette-indexed RLE tile bounds */
#define STAGE0_RLE_MAX_TILE_DIM 1024u
#define STAGE0_RLE_MAX_PALETTE 256u

/* Physical key bitmask (active-high logical representation after HAL read) */
#ifndef STAGE0_KEY_NONE
#define STAGE0_KEY_NONE     0x00u
#endif
#ifndef STAGE0_KEY_VOL_UP
#define STAGE0_KEY_VOL_UP   (1u << 0)
#endif
#ifndef STAGE0_KEY_VOL_DOWN
#define STAGE0_KEY_VOL_DOWN (1u << 1)
#endif
#ifndef STAGE0_KEY_POWER
#define STAGE0_KEY_POWER    (1u << 2)
#endif
#ifndef STAGE0_KEY_ALL_MASK
#define STAGE0_KEY_ALL_MASK (STAGE0_KEY_VOL_UP | STAGE0_KEY_VOL_DOWN | STAGE0_KEY_POWER)
#endif

typedef enum stage0_picker_target {
    STAGE0_PICKER_TARGET_ANDROID = 0,
    STAGE0_PICKER_TARGET_MACOS = 1,
    STAGE0_PICKER_TARGET_FASTBOOT = 2,
    STAGE0_PICKER_TARGET_RECOVERY = 3,
    STAGE0_PICKER_TARGET_BOOTLOADER = 4
} stage0_target_t;

typedef enum stage0_action {
    STAGE0_ACTION_NONE = 0,
    STAGE0_ACTION_BOOT_ANDROID = 1,
    STAGE0_ACTION_BOOT_MACOS = 2,
    STAGE0_ACTION_BOOT_FASTBOOT = 3,
    STAGE0_ACTION_BOOT_RECOVERY = 4,
    STAGE0_ACTION_BOOT_BOOTLOADER = 5
} stage0_action_t;

typedef enum stage0_state {
    STAGE0_STATE_MENU = 0,
    STAGE0_STATE_DECIDED = 1,
    STAGE0_STATE_FAILBACK_WAIT = 2
} stage0_state_t;

typedef enum stage0_decision_reason {
    STAGE0_REASON_NONE = 0,
    STAGE0_REASON_TIMEOUT_DEFAULT = 1,
    STAGE0_REASON_USER_KEY_CONFIRM = 2,
    STAGE0_REASON_USER_TOUCH_CONFIRM = 3,
    STAGE0_REASON_FAILBACK_TIMEOUT = 4,
    STAGE0_REASON_FAILBACK_USER_CONFIRM = 5,
    STAGE0_REASON_CONFIG_INVALID = 6
} stage0_decision_reason_t;

typedef enum stage0_redraw_reason {
    STAGE0_REDRAW_INIT = 0,
    STAGE0_REDRAW_SELECTION_CHANGED = 1,
    STAGE0_REDRAW_COUNTDOWN_TICK = 2,
    STAGE0_REDRAW_COUNTDOWN_CANCELLED = 3,
    STAGE0_REDRAW_FAILBACK_ENTERED = 4,
    STAGE0_REDRAW_FAILBACK_TICK = 5,
    STAGE0_REDRAW_TOUCH_READY = 6,
    STAGE0_REDRAW_TOUCH_FALLBACK = 7
} stage0_redraw_reason_t;

typedef enum stage0_touch_init_state {
    STAGE0_TOUCH_INIT_DISABLED = 0,
    STAGE0_TOUCH_INIT_PROBING = 1,
    STAGE0_TOUCH_INIT_READY = 2,
    STAGE0_TOUCH_INIT_FALLBACK_KEYS = 3
} stage0_touch_init_state_t;

typedef struct stage0_rect {
    int32_t x;
    int32_t y;
    int32_t width;
    int32_t height;
} stage0_rect_t;

typedef struct stage0_menu_item {
    stage0_target_t target;
    stage0_rect_t touch_rect;
} stage0_menu_item_t;

typedef struct stage0_touch_config {
    bool available;
    bool tap_selected_confirms;
    int32_t screen_width;
    int32_t screen_height;
    int32_t origin_offset_x;
    int32_t origin_offset_y;

    /* Warm-reboot non-blocking touch re-initialization settings */
    bool require_reinit;
    uint32_t reinit_max_retries;
    uint32_t reinit_interval_ms;
    uint32_t reinit_timeout_ms; /* 0 = bounded only by reinit_max_retries */

    /* Suppress sticky/already-pressed touch contact observed at boot */
    bool ignore_initial_held_touch;
} stage0_touch_config_t;

typedef struct stage0_picker_config {
    stage0_target_t default_target;
    uint32_t timeout_ms;
    uint32_t watchdog_interval_ms;
    uint32_t debounce_ms;
    uint32_t failback_timeout_ms;
    uint32_t item_count;
    stage0_menu_item_t items[STAGE0_PICKER_MAX_ITEMS];
    stage0_touch_config_t touch;
} stage0_picker_config_t;

typedef struct stage0_view_model {
    stage0_state_t state;
    stage0_redraw_reason_t reason;
    uint32_t selected_index;
    stage0_target_t selected_target;
    uint32_t item_count;
    bool countdown_active;
    uint32_t countdown_remaining_ms;
    uint32_t countdown_remaining_sec;
    uint32_t failback_remaining_ms;
    uint32_t failback_remaining_sec;
    int32_t last_error_code;
    stage0_touch_init_state_t touch_init_state;
} stage0_view_model_t;

typedef void (*stage0_watchdog_cb_t)(void *user_ctx, uint64_t now_ms);
typedef void (*stage0_redraw_cb_t)(void *user_ctx, const stage0_view_model_t *view);
typedef bool (*stage0_touch_probe_cb_t)(void *user_ctx, uint32_t attempt_index);

typedef struct stage0_picker_callbacks {
    stage0_watchdog_cb_t pet_watchdog;
    stage0_redraw_cb_t redraw;
    stage0_touch_probe_cb_t probe_touch;
    void *user_ctx;
} stage0_picker_callbacks_t;

typedef enum stage0_event_type {
    STAGE0_EVENT_TICK = 0,
    STAGE0_EVENT_KEY_STATE = 1,
    STAGE0_EVENT_TOUCH_TAP = 2,
    STAGE0_EVENT_LOAD_FAILED = 3,
    STAGE0_EVENT_TOUCH_STATE = 4,
    STAGE0_EVENT_TOUCH_PROBE_RESULT = 5
} stage0_event_type_t;

typedef struct stage0_event {
    stage0_event_type_t type;
    union {
        uint32_t delta_ms;
        uint32_t key_mask;
        struct {
            int32_t raw_x;
            int32_t raw_y;
        } touch;
        struct {
            bool pressed;
            int32_t raw_x;
            int32_t raw_y;
        } touch_state;
        bool touch_probe_ok;
        int32_t error_code;
    } data;
} stage0_event_t;

typedef struct stage0_picker {
    stage0_picker_config_t config;
    stage0_picker_callbacks_t callbacks;

    stage0_state_t state;
    stage0_action_t action;
    stage0_decision_reason_t reason;

    uint32_t selected_index;
    uint64_t now_ms;
    uint64_t last_watchdog_ms;
    uint32_t watchdog_pet_count;
    uint32_t redraw_count;

    bool countdown_active;
    uint32_t countdown_remaining_ms;
    uint32_t last_drawn_countdown_sec;

    uint32_t failback_remaining_ms;
    uint32_t last_drawn_failback_sec;
    int32_t last_error_code;

    /* Key debounce and release-latch state */
    uint32_t current_key_mask;
    uint32_t candidate_key_mask;
    uint32_t candidate_stable_ms;
    bool key_latched;

    /* Warm-reboot touch re-initialization state */
    stage0_touch_init_state_t touch_init_state;
    uint32_t touch_probe_attempts;
    uint32_t touch_reinit_elapsed_ms;
    uint64_t touch_reinit_next_probe_ms;

    /* Touch press-hold-release & sticky-contact guard state */
    bool touch_seen_sample;
    bool touch_sticky_blocked;
    bool touch_is_down;
    bool touch_drag_cancelled;
    int32_t touch_down_item;
} stage0_picker_t;

/* Populate a valid default TB375FC Stage 0 configuration (Android default, 5s timeout). */
void stage0_picker_default_config(stage0_picker_config_t *cfg);

/* Validate configuration parameters without mutating state. */
bool stage0_picker_config_is_valid(const stage0_picker_config_t *cfg);

/*
 * Initialize the picker state machine.
 * If cfg is NULL or invalid, the picker enters STAGE0_STATE_DECIDED with
 * STAGE0_ACTION_BOOT_ANDROID and STAGE0_REASON_CONFIG_INVALID.
 * Returns true if cfg was valid, false if safe fallback was triggered.
 */
bool stage0_picker_init(stage0_picker_t *picker,
                        const stage0_picker_config_t *cfg,
                        const stage0_picker_callbacks_t *callbacks);

/* Feed an event into the state machine and return the resulting action. */
stage0_action_t stage0_picker_handle_event(stage0_picker_t *picker,
                                           const stage0_event_t *event);

/* Convenience wrappers for common events. */
stage0_action_t stage0_picker_tick(stage0_picker_t *picker, uint32_t delta_ms);
stage0_action_t stage0_picker_set_key_state(stage0_picker_t *picker, uint32_t key_mask);
stage0_action_t stage0_picker_touch_tap(stage0_picker_t *picker, int32_t raw_x, int32_t raw_y);
stage0_action_t stage0_picker_set_touch_state(stage0_picker_t *picker,
                                              bool pressed,
                                              int32_t raw_x,
                                              int32_t raw_y);
stage0_action_t stage0_picker_report_touch_probe(stage0_picker_t *picker, bool probe_ok);
stage0_action_t stage0_picker_report_load_failure(stage0_picker_t *picker, int32_t error_code);

/*
 * Prime initial hardware touch contact state (e.g., right after warm-reboot probe).
 * If initially_pressed is true, contact is suppressed until a clean release is observed.
 */
void stage0_picker_prime_touch_state(stage0_picker_t *picker, bool initially_pressed);

/* Read-only accessors. */
stage0_action_t stage0_picker_get_action(const stage0_picker_t *picker);
stage0_state_t stage0_picker_get_state(const stage0_picker_t *picker);
stage0_target_t stage0_picker_get_selected_target(const stage0_picker_t *picker);
stage0_touch_init_state_t stage0_picker_get_touch_init_state(const stage0_picker_t *picker);
void stage0_picker_get_view_model(const stage0_picker_t *picker,
                                  stage0_redraw_reason_t reason,
                                  stage0_view_model_t *out_view);

/*
 * Zero-malloc palette-indexed RLE tile decoder primitives (STAGE0_RLE_V1).
 *
 * Stream packet encoding:
 *   control byte C:
 *     bit 7 == 1: repeat run of ((C & 0x7F) + 1) pixels, followed by 1 palette index byte.
 *     bit 7 == 0: literal run of ((C & 0x7F) + 1) pixels, followed by that many index bytes.
 * Total decoded pixels must match width * height exactly with zero trailing bytes.
 */
typedef enum stage0_rle_status {
    STAGE0_RLE_OK = 0,
    STAGE0_RLE_ERR_INVALID_ARG = 1,
    STAGE0_RLE_ERR_BUF_TOO_SMALL = 2,
    STAGE0_RLE_ERR_TRUNCATED = 3,
    STAGE0_RLE_ERR_OVERFLOW = 4,
    STAGE0_RLE_ERR_BAD_PALETTE = 5,
    STAGE0_RLE_ERR_OUT_OF_BOUNDS = 6
} stage0_rle_status_t;

typedef struct stage0_rle_tile {
    uint32_t width;
    uint32_t height;
    uint32_t palette_count;
    const uint32_t *palette;
    const uint8_t *stream;
    size_t stream_len;
} stage0_rle_tile_t;

/* Decode an RLE tile into a caller-owned linear pixel buffer with given row stride. */
stage0_rle_status_t stage0_rle_decode_tile(const stage0_rle_tile_t *tile,
                                           uint32_t *dst_fb,
                                           size_t dst_capacity_pixels,
                                           uint32_t dst_stride_pixels);

/*
 * Stream-decode and blit an RLE tile directly into a framebuffer at (dst_x, dst_y)
 * with zero intermediate buffer. When transparent_index0 is true, palette index 0
 * pixels are skipped, preserving the underlying framebuffer content.
 */
stage0_rle_status_t stage0_rle_blit_tile(const stage0_rle_tile_t *tile,
                                         uint32_t *dst_fb,
                                         uint32_t fb_width,
                                         uint32_t fb_height,
                                         uint32_t fb_stride_pixels,
                                         uint32_t dst_x,
                                         uint32_t dst_y,
                                         bool transparent_index0);

#ifdef __cplusplus
}
#endif

#endif /* STAGE0_PICKER_H */
