#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    APP_LED_SCANNING = 0,
    APP_LED_CONNECTED,
    APP_LED_MIC_LIVE,
    APP_LED_MIC_LATCHED,
    APP_LED_ERROR,
} app_led_state_t;

void app_set_led_state(app_led_state_t state);

/* LILYGO T-Display-S3 RM67162 AMOLED live status & log UI */
void amoled_ui_init(void);
void amoled_ui_set_state(app_led_state_t state);
void amoled_ui_set_button(const char *btn_name);
void amoled_ui_set_opus_frames(uint32_t frames);
void amoled_ui_log(const char *fmt, ...);

/* Opus + ATVV IMA/DVI ADPCM decoders -> 16 kHz mono s16le PCM ring buffer */
void opus_bridge_init(void);
void opus_bridge_reset(void);
void opus_bridge_feed_opus(const uint8_t *opus_data, size_t opus_len);
void opus_bridge_adpcm_reset(int sample_rate_hz);
void opus_bridge_adpcm_sync(int16_t pred, uint8_t step_idx);
void opus_bridge_feed_adpcm_frame(const uint8_t *frame, size_t len, bool has_6byte_hdr);
size_t opus_bridge_read_pcm(uint8_t *out_buf, size_t max_bytes);

/* NVS-backed on-device button keymap */
typedef enum {
    FT_BTN_NONE = -1,
    FT_BTN_VOICE = 0,
    FT_BTN_UP,
    FT_BTN_DOWN,
    FT_BTN_LEFT,
    FT_BTN_RIGHT,
    FT_BTN_SELECT,
    FT_BTN_BACK,
    FT_BTN_HOME,
    FT_BTN_MENU,
    FT_BTN_REWIND,
    FT_BTN_PLAY_PAUSE,
    FT_BTN_FAST_FORWARD,
    FT_BTN_VOL_UP,
    FT_BTN_VOL_DOWN,
    FT_BTN_MUTE,
    FT_BTN_TV_GUIDE,
    FT_BTN_APP_PRIME,
    FT_BTN_APP_NETFLIX,
    FT_BTN_APP_DISNEY,
    FT_BTN_APP_PEACOCK,
    FT_BTN_POWER,
    FT_BTN_INPUT,
    FT_BTN_PROFILE,
    FT_BTN_COUNT
} ft_button_id_t;

typedef enum {
    FT_ACT_NONE = 0,
    FT_ACT_KBD = 1,
    FT_ACT_CONSUMER = 2,
    FT_ACT_KBD_SEQ = 3,
    FT_ACT_MIC_TOGGLE = 4,
} ft_action_type_t;

typedef struct {
    uint8_t  type;
    uint8_t  mod1;
    uint16_t key1; /* HID keycode (KBD/SEQ) or 16-bit Consumer usage (CONSUMER) */
    uint8_t  hold; /* 1 = hold while button pressed, 0 = tap once on press */
    uint8_t  mod2;
    uint8_t  key2;
} ft_binding_t;

void keymap_init(void);
bool keymap_save(void);
void keymap_reset_defaults(void);
const ft_binding_t *keymap_get(ft_button_id_t btn);
void keymap_set(ft_button_id_t btn, const ft_binding_t *binding);
const char *keymap_button_name(ft_button_id_t btn);
ft_button_id_t keymap_button_from_name(const char *name);

/* USB Composite Device (UAC1 16 kHz Mic + HID Keyboard/Consumer + CDC Config) */
void usb_device_init(void);
void usb_hid_handle_fire_report(uint8_t report_id, const uint8_t *data, size_t len);
void usb_hid_voice_state(bool active);
void usb_hid_release_all(void);
void usb_cdc_notify_remote_type(void);

/* BLE NimBLE Central for Amazon Fire TV & Google ATVV Voice Remotes */
void ble_fire_remote_init(void);
void ble_fire_remote_clear_bonds_and_scan(void);
void ble_fire_remote_toggle_mic_latch(void);
bool ble_fire_remote_is_mic_latched(void);
const char *ble_fire_remote_type_name(void);

#ifdef __cplusplus
}
#endif
