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
    APP_LED_ERROR,
} app_led_state_t;

void app_set_led_state(app_led_state_t state);

/* LILYGO T-Display-S3 RM67162 AMOLED live status & log UI */
void amoled_ui_init(void);
void amoled_ui_set_state(app_led_state_t state);
void amoled_ui_set_button(const char *btn_name);
void amoled_ui_set_opus_frames(uint32_t frames);
void amoled_ui_log(const char *fmt, ...);

/* Opus decoder + 16 kHz mono s16le PCM ring buffer */
void opus_bridge_init(void);
void opus_bridge_reset(void);
void opus_bridge_feed_opus(const uint8_t *opus_data, size_t opus_len);
size_t opus_bridge_read_pcm(uint8_t *out_buf, size_t max_bytes);

/* USB Composite Device (UAC2 16 kHz Mic + HID Keyboard/Consumer) */
void usb_device_init(void);
void usb_hid_handle_fire_report(uint8_t report_id, const uint8_t *data, size_t len);
void usb_hid_voice_state(bool active);
void usb_hid_release_all(void);

/* BLE NimBLE Central for Amazon Fire TV Voice Remote */
void ble_fire_remote_init(void);
void ble_fire_remote_clear_bonds_and_scan(void);

#ifdef __cplusplus
}
#endif
