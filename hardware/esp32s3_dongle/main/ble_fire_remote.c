#include "app_state.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "store/config/ble_store_config.h"

extern void ble_store_config_init(void);

static const char *TAG = "ble_remote";

/* Standard BLE HID (HOGP) UUIDs */
#define UUID_HID_SVC        0x1812
#define UUID_HID_REPORT     0x2A4D
#define UUID_CCCD           0x2902
#define UUID_REPORT_REF     0x2908

/* Amazon Fire TV Voice Remote reports */
#define REPORT_CONSUMER     0x02
#define REPORT_AUDIO        0xF0
#define REPORT_MIC          0xF2
#define VOICE_USAGE_SEARCH  0x0221
#define VOICE_USAGE_CMD     0x00CF

/* Google ATVV (Android TV Voice over BLE) 128-bit UUIDs (little-endian for NimBLE)
 * Service: AB5E0001-5A21-4F05-BC7D-AF01F617B664
 * TX:      AB5E0002-5A21-4F05-BC7D-AF01F617B664 (Host -> Remote commands)
 * RX:      AB5E0003-5A21-4F05-BC7D-AF01F617B664 (Remote -> Host audio stream)
 * CTL:     AB5E0004-5A21-4F05-BC7D-AF01F617B664 (Remote -> Host control notify) */
static const ble_uuid128_t UUID_ATVV_SVC = BLE_UUID128_INIT(
    0x64, 0xB6, 0x17, 0xF6, 0x01, 0xAF, 0x7D, 0xBC,
    0x05, 0x4F, 0x21, 0x5A, 0x01, 0x00, 0x5E, 0xAB);
static const ble_uuid128_t UUID_ATVV_TX = BLE_UUID128_INIT(
    0x64, 0xB6, 0x17, 0xF6, 0x01, 0xAF, 0x7D, 0xBC,
    0x05, 0x4F, 0x21, 0x5A, 0x02, 0x00, 0x5E, 0xAB);
static const ble_uuid128_t UUID_ATVV_RX = BLE_UUID128_INIT(
    0x64, 0xB6, 0x17, 0xF6, 0x01, 0xAF, 0x7D, 0xBC,
    0x05, 0x4F, 0x21, 0x5A, 0x03, 0x00, 0x5E, 0xAB);
static const ble_uuid128_t UUID_ATVV_CTL = BLE_UUID128_INIT(
    0x64, 0xB6, 0x17, 0xF6, 0x01, 0xAF, 0x7D, 0xBC,
    0x05, 0x4F, 0x21, 0x5A, 0x04, 0x00, 0x5E, 0xAB);

/* ATVV control opcodes */
#define ATVV_CTL_AUDIO_STOP     0x00
#define ATVV_CTL_AUDIO_START    0x04
#define ATVV_CTL_START_SEARCH   0x08
#define ATVV_CTL_AUDIO_SYNC     0x0A
#define ATVV_CTL_CAPS_RESP      0x0B
#define ATVV_CTL_MIC_OPEN_ERR   0x0C

#define ATVV_CMD_GET_CAPS       0x0A
#define ATVV_CMD_MIC_OPEN       0x0C
#define ATVV_CMD_MIC_CLOSE      0x0D
#define ATVV_CMD_MIC_EXTEND     0x0E

#define ATVV_CODEC_ADPCM_8K     0x01
#define ATVV_CODEC_ADPCM_16K    0x02

#define MAX_REPORTS 16

typedef enum {
    REMOTE_MODE_NONE = 0,
    REMOTE_MODE_FIRE,
    REMOTE_MODE_ATVV,
} remote_mode_t;

typedef struct {
    uint16_t val_handle;
    uint16_t end_handle;
    uint16_t cccd_handle;
    uint16_t ref_handle;
    uint8_t report_id;
    uint8_t report_type;
    bool subscribed;
} hid_report_entry_t;

static uint16_t s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
static remote_mode_t s_remote_mode = REMOTE_MODE_NONE;

/* HID (0x1812) state */
static uint16_t s_hid_svc_start = 0;
static uint16_t s_hid_svc_end = 0;
static hid_report_entry_t s_reports[MAX_REPORTS];
static int s_report_count = 0;
static int s_disc_idx = 0;
static uint16_t s_mic_val_handle = 0;

/* ATVV (AB5E0001) state */
static uint16_t s_atvv_svc_start = 0;
static uint16_t s_atvv_svc_end = 0;
static uint16_t s_atvv_tx_handle = 0;
static uint16_t s_atvv_rx_handle = 0;
static uint16_t s_atvv_rx_end = 0;
static uint16_t s_atvv_rx_cccd = 0;
static uint16_t s_atvv_ctl_handle = 0;
static uint16_t s_atvv_ctl_end = 0;
static uint16_t s_atvv_ctl_cccd = 0;

static bool s_atvv_is_v1 = true;
static uint8_t s_atvv_codec = ATVV_CODEC_ADPCM_16K;
static int s_atvv_rate_hz = 16000;
static uint16_t s_atvv_frame_size = 0;
static bool s_atvv_has_hdr6 = false;
static uint8_t s_atvv_session_id = 0;
static bool s_atvv_audio_streaming = false;
static bool s_atvv_tried_8k = false;
static bool s_atvv_tried_v04_open = false;
static uint8_t s_atvv_frame_buf[256];
static size_t s_atvv_frame_pos = 0;
static uint32_t s_atvv_rx_log_count = 0;
static int64_t s_last_atvv_extend_us = 0;

/* Shared voice / latch state */
static bool s_voice_down = false;
static volatile bool s_mic_latched = false;
static bool s_suppress_voice_release = false;
static int64_t s_last_voice_down_us = 0;
static volatile int64_t s_last_audio_rx_us = 0;

#define DOUBLE_PRESS_WINDOW_US  450000  /* 450 ms double-tap window */
#define MIC_KEEPALIVE_IDLE_US   900000  /* Fire TV 0xF2 keepalive interval */
#define ATVV_EXTEND_INTERVAL_US 6000000 /* ATVV MIC_EXTEND every 6s */

static void start_scan(void);
static void discover_next_report_descriptors(void);
static void subscribe_next_report(void);
static void start_atvv_discovery(void);
static void finish_discovery(void);
static int gap_event_cb(struct ble_gap_event *event, void *arg);

static void log_hex(const char *prefix, const uint8_t *data, size_t len) {
    char hex[3 * 20 + 1];
    size_t n = len > 20 ? 20 : len;
    size_t pos = 0;
    for (size_t i = 0; i < n && pos + 3 < sizeof(hex); i++) {
        pos += (size_t)snprintf(hex + pos, sizeof(hex) - pos, "%02X ", data[i]);
    }
    hex[pos] = '\0';
    ESP_LOGI(TAG, "%s (len=%u): %s%s", prefix, (unsigned)len, hex, len > 20 ? "..." : "");
}

static void set_remote_mic(bool enable) {
    if (s_conn_handle == BLE_HS_CONN_HANDLE_NONE || s_mic_val_handle == 0) {
        return;
    }
    uint8_t val = enable ? 0x01 : 0x00;
    int rc = ble_gattc_write_no_rsp_flat(s_conn_handle, s_mic_val_handle, &val, 1);
    ESP_LOGI(TAG, "Set Fire remote mic 0xF2=%d (handle=0x%04x rc=%d)", val, s_mic_val_handle, rc);
}

static void atvv_send_cmd(const uint8_t *cmd, size_t len) {
    if (s_conn_handle == BLE_HS_CONN_HANDLE_NONE || s_atvv_tx_handle == 0) {
        return;
    }
    log_hex("ATVV TX", cmd, len);
    int rc = ble_gattc_write_no_rsp_flat(s_conn_handle, s_atvv_tx_handle, cmd, (uint16_t)len);
    if (rc != 0) {
        rc = ble_gattc_write_flat(s_conn_handle, s_atvv_tx_handle, cmd, (uint16_t)len, NULL, NULL);
    }
    if (rc != 0) {
        ESP_LOGW(TAG, "ATVV TX write failed rc=%d", rc);
    }
}

static void atvv_send_get_caps(void) {
    /* Request ATVV v1.0, codecs 8k+16k (0x03), both hold-to-talk & PTT (0x03) */
    const uint8_t cmd[] = {ATVV_CMD_GET_CAPS, 0x01, 0x00, 0x00, 0x03, 0x03};
    atvv_send_cmd(cmd, sizeof(cmd));
    amoled_ui_log("ATVV GET_CAPS");
}

static void atvv_send_mic_open(void) {
    s_atvv_frame_pos = 0;
    s_atvv_rx_log_count = 0;
    s_last_atvv_extend_us = esp_timer_get_time();
    if (s_atvv_is_v1 && !s_atvv_tried_v04_open) {
        /* ATVV v1.0: [MIC_OPEN, audio_mode=0x00 (on-request)] */
        const uint8_t cmd[] = {ATVV_CMD_MIC_OPEN, 0x00};
        atvv_send_cmd(cmd, sizeof(cmd));
    } else {
        /* ATVV v0.4: [MIC_OPEN, codec_hi=0x00, codec_lo] (big-endian) */
        const uint8_t cmd[] = {ATVV_CMD_MIC_OPEN, 0x00, s_atvv_codec};
        atvv_send_cmd(cmd, sizeof(cmd));
    }
    amoled_ui_log("ATVV MIC_OPEN C=%d", s_atvv_codec);
}

static void atvv_send_mic_close(void) {
    if (s_atvv_is_v1) {
        const uint8_t cmd[] = {ATVV_CMD_MIC_CLOSE, s_atvv_session_id};
        atvv_send_cmd(cmd, sizeof(cmd));
    } else {
        const uint8_t cmd[] = {ATVV_CMD_MIC_CLOSE};
        atvv_send_cmd(cmd, sizeof(cmd));
    }
    s_atvv_audio_streaming = false;
    s_atvv_frame_pos = 0;
}

static void atvv_send_mic_extend(void) {
    if (!s_atvv_is_v1) {
        return;
    }
    const uint8_t cmd[] = {ATVV_CMD_MIC_EXTEND, s_atvv_session_id};
    atvv_send_cmd(cmd, sizeof(cmd));
}

static void voice_button_down(bool from_atvv) {
    int64_t now = esp_timer_get_time();
    if (s_voice_down) {
        return;
    }
    s_voice_down = true;

    /* If already latched hands-free, tapping Voice turns latch OFF */
    if (s_mic_latched) {
        s_mic_latched = false;
        s_suppress_voice_release = true;
        if (from_atvv) {
            atvv_send_mic_close();
        } else {
            set_remote_mic(false);
        }
        amoled_ui_set_button("VOICE");
        amoled_ui_log("MIC LATCH OFF");
        app_set_led_state(APP_LED_CONNECTED);
        usb_hid_voice_state(false);
        s_last_voice_down_us = 0;
        return;
    }

    /* Double-press Voice within 450 ms -> latch mic ON hands-free (no Alt+Win) */
    if (s_last_voice_down_us > 0 && (now - s_last_voice_down_us) < DOUBLE_PRESS_WINDOW_US) {
        s_mic_latched = true;
        s_suppress_voice_release = true;
        s_last_voice_down_us = 0;
        s_last_audio_rx_us = now;
        if (from_atvv) {
            opus_bridge_adpcm_reset(s_atvv_rate_hz);
            atvv_send_mic_open();
        } else {
            opus_bridge_reset();
            set_remote_mic(true);
        }
        amoled_ui_set_button("VOICE");
        amoled_ui_log("MIC LATCHED (LIVE)");
        app_set_led_state(APP_LED_MIC_LATCHED);
        usb_hid_voice_state(false);
        return;
    }

    /* Normal single press & hold (push-to-talk) */
    s_last_voice_down_us = now;
    s_suppress_voice_release = false;
    s_last_audio_rx_us = now;
    if (from_atvv) {
        opus_bridge_adpcm_reset(s_atvv_rate_hz);
        atvv_send_mic_open();
        amoled_ui_log("ATVV VOICE DOWN");
    } else {
        opus_bridge_reset();
        set_remote_mic(true);
        amoled_ui_log("VOICE DOWN (0XF2=1)");
    }
    amoled_ui_set_button("VOICE");
    app_set_led_state(APP_LED_MIC_LIVE);
    usb_hid_voice_state(true);
}

static void voice_button_up(bool from_atvv) {
    if (!s_voice_down) {
        return;
    }
    s_voice_down = false;
    if (s_suppress_voice_release) {
        s_suppress_voice_release = false;
        return;
    }
    if (!s_mic_latched) {
        if (from_atvv) {
            atvv_send_mic_close();
            amoled_ui_log("ATVV VOICE UP");
        } else {
            set_remote_mic(false);
            amoled_ui_log("VOICE UP (0XF2=0)");
        }
        app_set_led_state(APP_LED_CONNECTED);
        usb_hid_voice_state(false);
    }
}

static void atvv_handle_ctl(const uint8_t *data, size_t len) {
    if (len == 0) {
        return;
    }
    log_hex("ATVV CTL", data, len);
    uint8_t op = data[0];

    switch (op) {
        case ATVV_CTL_CAPS_RESP: {
            if (len >= 4) {
                uint16_t ver = (uint16_t)(((uint16_t)data[1] << 8) | data[2]);
                s_atvv_is_v1 = (ver >= 0x0100);
                uint8_t codecs = data[3];
                if (s_atvv_is_v1 && len >= 5) {
                    /* v1.0 layout may put codecs in byte 3 or byte 4 depending on vendor */
                    if ((codecs & 0x03) == 0 && (data[4] & 0x03) != 0) {
                        codecs = data[4];
                    }
                }
                if (codecs & ATVV_CODEC_ADPCM_16K) {
                    s_atvv_codec = ATVV_CODEC_ADPCM_16K;
                    s_atvv_rate_hz = 16000;
                } else if (codecs & ATVV_CODEC_ADPCM_8K) {
                    s_atvv_codec = ATVV_CODEC_ADPCM_8K;
                    s_atvv_rate_hz = 8000;
                }
                s_atvv_frame_size = 0;
                if (!s_atvv_is_v1 && len >= 6) {
                    s_atvv_frame_size = (uint16_t)(((uint16_t)data[4] << 8) | data[5]);
                } else if (s_atvv_is_v1 && len >= 7) {
                    s_atvv_frame_size = (uint16_t)(((uint16_t)data[5] << 8) | data[6]);
                }
                /* v0.4 frames (typically 134/126/166 B) carry a 6-byte [seq_hi, seq_lo, 0, pred_hi, pred_lo, step] hdr */
                s_atvv_has_hdr6 = (!s_atvv_is_v1 && s_atvv_frame_size >= 64);
                s_atvv_tried_8k = false;
                s_atvv_tried_v04_open = false;

                ESP_LOGI(TAG, "ATVV CAPS: ver=0x%04X (%s) codecs=0x%02X pick=%dHz frame=%u hdr6=%d",
                         ver, s_atvv_is_v1 ? "v1.0+" : "v0.4", codecs,
                         s_atvv_rate_hz, s_atvv_frame_size, s_atvv_has_hdr6 ? 1 : 0);
                amoled_ui_log("ATVV V%X.%X %dHZ F=%u",
                              ver >> 8, ver & 0xFF, s_atvv_rate_hz, s_atvv_frame_size);
            }
            break;
        }

        case ATVV_CTL_START_SEARCH:
            s_atvv_audio_streaming = false;
            voice_button_down(true);
            break;

        case ATVV_CTL_AUDIO_START:
            s_atvv_audio_streaming = true;
            s_last_audio_rx_us = esp_timer_get_time();
            s_last_atvv_extend_us = s_last_audio_rx_us;
            if (len >= 4) {
                if (data[2] == ATVV_CODEC_ADPCM_8K) {
                    s_atvv_rate_hz = 8000;
                } else if (data[2] == ATVV_CODEC_ADPCM_16K) {
                    s_atvv_rate_hz = 16000;
                }
                s_atvv_session_id = data[3];
                ESP_LOGI(TAG, "ATVV AUDIO_START mode=%u codec=%u sess=%u",
                         data[1], data[2], s_atvv_session_id);
            }
            opus_bridge_adpcm_reset(s_atvv_rate_hz);
            s_atvv_frame_pos = 0;
            amoled_ui_log("ATVV AUDIO %dHZ", s_atvv_rate_hz);
            if (!s_voice_down && !s_mic_latched) {
                s_voice_down = true;
                app_set_led_state(APP_LED_MIC_LIVE);
                usb_hid_voice_state(true);
            }
            break;

        case ATVV_CTL_AUDIO_SYNC:
            if (len >= 6) {
                int16_t pred = (int16_t)(((uint16_t)data[3] << 8) | data[4]);
                uint8_t step = data[5];
                opus_bridge_adpcm_sync(pred, step);
            } else if (len == 4) {
                int16_t pred = (int16_t)(((uint16_t)data[1] << 8) | data[2]);
                uint8_t step = data[3];
                opus_bridge_adpcm_sync(pred, step);
            }
            break;

        case ATVV_CTL_AUDIO_STOP:
            s_atvv_audio_streaming = false;
            if (s_mic_latched) {
                ESP_LOGI(TAG, "ATVV AUDIO_STOP while latched -> keepalive re-open");
            } else {
                voice_button_up(true);
            }
            break;

        case ATVV_CTL_MIC_OPEN_ERR:
            ESP_LOGW(TAG, "ATVV MIC_OPEN_ERROR (len=%u)", (unsigned)len);
            amoled_ui_log("ATVV OPEN ERR");
            if (s_atvv_is_v1 && !s_atvv_tried_v04_open) {
                s_atvv_tried_v04_open = true;
                ESP_LOGW(TAG, "Retrying MIC_OPEN with 3-byte BE codec=%u...", s_atvv_codec);
                const uint8_t cmd[] = {ATVV_CMD_MIC_OPEN, 0x00, s_atvv_codec};
                atvv_send_cmd(cmd, sizeof(cmd));
            } else if (s_atvv_codec == ATVV_CODEC_ADPCM_16K && !s_atvv_tried_8k) {
                s_atvv_tried_8k = true;
                s_atvv_codec = ATVV_CODEC_ADPCM_8K;
                s_atvv_rate_hz = 8000;
                ESP_LOGW(TAG, "Retrying MIC_OPEN with 8 kHz ADPCM...");
                opus_bridge_adpcm_reset(8000);
                atvv_send_mic_open();
            }
            break;

        default:
            break;
    }
}

static void atvv_handle_audio(const uint8_t *data, size_t len) {
    if (!data || len == 0) {
        return;
    }
    s_last_audio_rx_us = esp_timer_get_time();

    /* Log first 3 packets to confirm frame size / header format during testing */
    if (s_atvv_rx_log_count < 3) {
        s_atvv_rx_log_count++;
        log_hex("ATVV RX", data, len);
    }

    if (!s_voice_down && !s_mic_latched) {
        return;
    }

    if (s_atvv_has_hdr6 && s_atvv_frame_size > 6 && s_atvv_frame_size <= sizeof(s_atvv_frame_buf)) {
        size_t offset = 0;
        while (offset < len) {
            size_t take = s_atvv_frame_size - s_atvv_frame_pos;
            if (take > (len - offset)) {
                take = len - offset;
            }
            memcpy(s_atvv_frame_buf + s_atvv_frame_pos, data + offset, take);
            s_atvv_frame_pos += take;
            offset += take;
            if (s_atvv_frame_pos == s_atvv_frame_size) {
                opus_bridge_feed_adpcm_frame(s_atvv_frame_buf, s_atvv_frame_size, true);
                s_atvv_frame_pos = 0;
            }
        }
        return;
    }

    /* Auto-detect standalone 134-byte headered v0.4 packet even if CAPS_RESP was ambiguous */
    if (len == 134 && data[2] == 0x00 && data[5] <= 88) {
        s_atvv_has_hdr6 = true;
        s_atvv_frame_size = 134;
        opus_bridge_feed_adpcm_frame(data, len, true);
        return;
    }

    opus_bridge_feed_adpcm_frame(data, len, false);
}

/* --- GATT Discovery: ATVV (AB5E0001) --- */
static int on_atvv_cccd_written(uint16_t conn_handle, const struct ble_gatt_error *error,
                                struct ble_gatt_attr *attr, void *arg) {
    (void)conn_handle; (void)attr;
    uintptr_t which = (uintptr_t)arg;
    if (error->status != 0) {
        ESP_LOGW(TAG, "ATVV CCCD write failed (%u) status=%d", (unsigned)which, error->status);
    } else {
        ESP_LOGI(TAG, "ATVV %s subscribed", which == 1 ? "CTL" : "RX");
    }

    if (which == 1 && s_atvv_rx_cccd != 0) {
        uint8_t val[2] = {0x01, 0x00};
        if (ble_gattc_write_flat(s_conn_handle, s_atvv_rx_cccd, val, sizeof(val),
                                 on_atvv_cccd_written, (void *)(uintptr_t)2) == 0) {
            return 0;
        }
    }

    s_remote_mode = REMOTE_MODE_ATVV;
    atvv_send_get_caps();
    finish_discovery();
    return 0;
}

static int on_atvv_dsc_disc(uint16_t conn_handle, const struct ble_gatt_error *error,
                            uint16_t chr_val_handle, const struct ble_gatt_dsc *dsc, void *arg) {
    (void)conn_handle; (void)chr_val_handle;
    uintptr_t which = (uintptr_t)arg;
    if (error->status == 0 && dsc) {
        if (ble_uuid_u16(&dsc->uuid.u) == UUID_CCCD) {
            if (which == 1) {
                s_atvv_ctl_cccd = dsc->handle;
            } else {
                s_atvv_rx_cccd = dsc->handle;
            }
        }
        return 0;
    }

    if (which == 1 && s_atvv_rx_handle != 0 && s_atvv_rx_handle <= s_atvv_rx_end) {
        if (ble_gattc_disc_all_dscs(s_conn_handle, s_atvv_rx_handle, s_atvv_rx_end,
                                    on_atvv_dsc_disc, (void *)(uintptr_t)2) == 0) {
            return 0;
        }
    }

    /* Subscribe CTL first, then RX */
    if (s_atvv_ctl_cccd != 0) {
        uint8_t val[2] = {0x01, 0x00};
        if (ble_gattc_write_flat(s_conn_handle, s_atvv_ctl_cccd, val, sizeof(val),
                                 on_atvv_cccd_written, (void *)(uintptr_t)1) == 0) {
            return 0;
        }
    }
    if (s_atvv_rx_cccd != 0) {
        uint8_t val[2] = {0x01, 0x00};
        if (ble_gattc_write_flat(s_conn_handle, s_atvv_rx_cccd, val, sizeof(val),
                                 on_atvv_cccd_written, (void *)(uintptr_t)2) == 0) {
            return 0;
        }
    }
    finish_discovery();
    return 0;
}

static int on_atvv_chr_disc(uint16_t conn_handle, const struct ble_gatt_error *error,
                            const struct ble_gatt_chr *chr, void *arg) {
    (void)conn_handle; (void)arg;
    if (error->status == 0 && chr) {
        if (s_atvv_rx_handle != 0 && s_atvv_rx_end == s_atvv_svc_end && chr->def_handle > s_atvv_rx_handle) {
            s_atvv_rx_end = chr->def_handle - 1;
        }
        if (s_atvv_ctl_handle != 0 && s_atvv_ctl_end == s_atvv_svc_end && chr->def_handle > s_atvv_ctl_handle) {
            s_atvv_ctl_end = chr->def_handle - 1;
        }
        if (ble_uuid_cmp(&chr->uuid.u, &UUID_ATVV_TX.u) == 0) {
            s_atvv_tx_handle = chr->val_handle;
            ESP_LOGI(TAG, "ATVV TX handle=0x%04X", s_atvv_tx_handle);
        } else if (ble_uuid_cmp(&chr->uuid.u, &UUID_ATVV_RX.u) == 0) {
            s_atvv_rx_handle = chr->val_handle;
            s_atvv_rx_end = s_atvv_svc_end;
            ESP_LOGI(TAG, "ATVV RX handle=0x%04X", s_atvv_rx_handle);
        } else if (ble_uuid_cmp(&chr->uuid.u, &UUID_ATVV_CTL.u) == 0) {
            s_atvv_ctl_handle = chr->val_handle;
            s_atvv_ctl_end = s_atvv_svc_end;
            ESP_LOGI(TAG, "ATVV CTL handle=0x%04X", s_atvv_ctl_handle);
        }
        return 0;
    }

    if (s_atvv_ctl_handle != 0 && s_atvv_ctl_handle <= s_atvv_ctl_end) {
        if (ble_gattc_disc_all_dscs(s_conn_handle, s_atvv_ctl_handle, s_atvv_ctl_end,
                                    on_atvv_dsc_disc, (void *)(uintptr_t)1) == 0) {
            return 0;
        }
    }
    if (s_atvv_rx_handle != 0 && s_atvv_rx_handle <= s_atvv_rx_end) {
        if (ble_gattc_disc_all_dscs(s_conn_handle, s_atvv_rx_handle, s_atvv_rx_end,
                                    on_atvv_dsc_disc, (void *)(uintptr_t)2) == 0) {
            return 0;
        }
    }
    finish_discovery();
    return 0;
}

static void start_atvv_discovery(void) {
    s_atvv_tx_handle = 0;
    s_atvv_rx_handle = 0;
    s_atvv_rx_end = 0;
    s_atvv_rx_cccd = 0;
    s_atvv_ctl_handle = 0;
    s_atvv_ctl_end = 0;
    s_atvv_ctl_cccd = 0;
    int rc = ble_gattc_disc_all_chrs(s_conn_handle, s_atvv_svc_start, s_atvv_svc_end,
                                     on_atvv_chr_disc, NULL);
    if (rc != 0) {
        ESP_LOGW(TAG, "ATVV chr disc failed rc=%d", rc);
        finish_discovery();
    }
}

static void finish_discovery(void) {
    if (s_remote_mode == REMOTE_MODE_ATVV) {
        ESP_LOGI(TAG, "ATVV remote ready! (tx=0x%04X rx=0x%04X ctl=0x%04X)",
                 s_atvv_tx_handle, s_atvv_rx_handle, s_atvv_ctl_handle);
        amoled_ui_log("ATVV REMOTE READY");
    } else {
        s_remote_mode = REMOTE_MODE_FIRE;
        ESP_LOGI(TAG, "Fire TV remote ready! (mic handle=0x%04X)", s_mic_val_handle);
        amoled_ui_log("REMOTE READY MIC=0X%02X", s_mic_val_handle & 0xFF);
    }
    app_set_led_state(APP_LED_CONNECTED);
    usb_cdc_notify_remote_type();
}

/* --- GATT Discovery: HID (0x1812) --- */
static int on_cccd_written(uint16_t conn_handle, const struct ble_gatt_error *error,
                           struct ble_gatt_attr *attr, void *arg) {
    (void)conn_handle; (void)attr;
    int idx = (int)(intptr_t)arg;
    if (error->status == 0) {
        s_reports[idx].subscribed = true;
        ESP_LOGI(TAG, "Subscribed report 0x%02X (val=0x%04X)",
                 s_reports[idx].report_id, s_reports[idx].val_handle);
    } else {
        ESP_LOGW(TAG, "CCCD write failed for idx=%d status=%d", idx, error->status);
    }
    s_disc_idx++;
    subscribe_next_report();
    return 0;
}

static void subscribe_next_report(void) {
    while (s_disc_idx < s_report_count) {
        hid_report_entry_t *r = &s_reports[s_disc_idx];
        if (r->report_type == 1 && r->cccd_handle != 0) {
            uint8_t val[2] = {0x01, 0x00};
            int rc = ble_gattc_write_flat(s_conn_handle, r->cccd_handle, val, sizeof(val),
                                          on_cccd_written, (void *)(intptr_t)s_disc_idx);
            if (rc == 0) {
                return;
            }
        }
        s_disc_idx++;
    }
    if (s_atvv_svc_start != 0) {
        start_atvv_discovery();
    } else {
        finish_discovery();
    }
}

static int on_report_ref_read(uint16_t conn_handle, const struct ble_gatt_error *error,
                              struct ble_gatt_attr *attr, void *arg) {
    (void)conn_handle;
    int idx = (int)(intptr_t)arg;
    if (error->status == 0 && attr && attr->om && OS_MBUF_PKTLEN(attr->om) >= 2) {
        uint8_t buf[2];
        os_mbuf_copydata(attr->om, 0, 2, buf);
        s_reports[idx].report_id = buf[0];
        s_reports[idx].report_type = buf[1];
        ESP_LOGI(TAG, "Report idx=%d val=0x%04X id=0x%02X type=%d cccd=0x%04X",
                 idx, s_reports[idx].val_handle, buf[0], buf[1], s_reports[idx].cccd_handle);
        if (buf[0] == REPORT_MIC && buf[1] == 2) {
            s_mic_val_handle = s_reports[idx].val_handle;
        }
    }
    s_disc_idx++;
    discover_next_report_descriptors();
    return 0;
}

static int on_desc_disc(uint16_t conn_handle, const struct ble_gatt_error *error,
                        uint16_t chr_val_handle, const struct ble_gatt_dsc *dsc, void *arg) {
    (void)conn_handle; (void)chr_val_handle;
    int idx = (int)(intptr_t)arg;
    if (error->status == 0 && dsc) {
        uint16_t u16 = ble_uuid_u16(&dsc->uuid.u);
        if (u16 == UUID_CCCD) {
            s_reports[idx].cccd_handle = dsc->handle;
        } else if (u16 == UUID_REPORT_REF) {
            s_reports[idx].ref_handle = dsc->handle;
        }
        return 0;
    }
    if (s_reports[idx].ref_handle != 0) {
        int rc = ble_gattc_read(s_conn_handle, s_reports[idx].ref_handle,
                                on_report_ref_read, (void *)(intptr_t)idx);
        if (rc == 0) {
            return 0;
        }
    }
    s_disc_idx++;
    discover_next_report_descriptors();
    return 0;
}

static void discover_next_report_descriptors(void) {
    if (s_disc_idx >= s_report_count) {
        s_disc_idx = 0;
        subscribe_next_report();
        return;
    }
    hid_report_entry_t *r = &s_reports[s_disc_idx];
    if (r->val_handle > r->end_handle) {
        s_disc_idx++;
        discover_next_report_descriptors();
        return;
    }
    int rc = ble_gattc_disc_all_dscs(s_conn_handle, r->val_handle, r->end_handle,
                                     on_desc_disc, (void *)(intptr_t)s_disc_idx);
    if (rc != 0) {
        s_disc_idx++;
        discover_next_report_descriptors();
    }
}

static int on_chr_disc(uint16_t conn_handle, const struct ble_gatt_error *error,
                       const struct ble_gatt_chr *chr, void *arg) {
    (void)conn_handle; (void)arg;
    if (error->status == 0 && chr) {
        if (s_report_count > 0 && s_reports[s_report_count - 1].end_handle == s_hid_svc_end) {
            s_reports[s_report_count - 1].end_handle = chr->def_handle - 1;
        }
        if (ble_uuid_u16(&chr->uuid.u) == UUID_HID_REPORT && s_report_count < MAX_REPORTS) {
            hid_report_entry_t *r = &s_reports[s_report_count++];
            memset(r, 0, sizeof(*r));
            r->val_handle = chr->val_handle;
            r->end_handle = s_hid_svc_end;
        }
        return 0;
    }
    ESP_LOGI(TAG, "Found %d HID report characteristics", s_report_count);
    s_disc_idx = 0;
    discover_next_report_descriptors();
    return 0;
}

static int on_all_svcs_disc(uint16_t conn_handle, const struct ble_gatt_error *error,
                            const struct ble_gatt_svc *service, void *arg) {
    (void)conn_handle; (void)arg;
    if (error->status == 0 && service) {
        if (service->uuid.u.type == BLE_UUID_TYPE_16 &&
            ble_uuid_u16(&service->uuid.u) == UUID_HID_SVC) {
            s_hid_svc_start = service->start_handle;
            s_hid_svc_end = service->end_handle;
            ESP_LOGI(TAG, "Found 0x1812 HID service [0x%04X..0x%04X]",
                     s_hid_svc_start, s_hid_svc_end);
        } else if (ble_uuid_cmp(&service->uuid.u, &UUID_ATVV_SVC.u) == 0) {
            s_atvv_svc_start = service->start_handle;
            s_atvv_svc_end = service->end_handle;
            ESP_LOGI(TAG, "Found ATVV AB5E0001 service [0x%04X..0x%04X]",
                     s_atvv_svc_start, s_atvv_svc_end);
            amoled_ui_log("FOUND ATVV SVC");
        }
        return 0;
    }

    if (s_hid_svc_start != 0) {
        s_report_count = 0;
        s_mic_val_handle = 0;
        ble_gattc_disc_all_chrs(s_conn_handle, s_hid_svc_start, s_hid_svc_end, on_chr_disc, NULL);
    } else if (s_atvv_svc_start != 0) {
        start_atvv_discovery();
    } else {
        ESP_LOGW(TAG, "Neither HID (0x1812) nor ATVV (AB5E0001) found");
        amoled_ui_log("NO HID/ATVV SVC");
    }
    return 0;
}

static void start_discovery(void) {
    s_remote_mode = REMOTE_MODE_NONE;
    s_hid_svc_start = 0;
    s_hid_svc_end = 0;
    s_atvv_svc_start = 0;
    s_atvv_svc_end = 0;
    ble_gattc_disc_all_svcs(s_conn_handle, on_all_svcs_disc, NULL);
}

static int on_mtu_exchanged(uint16_t conn_handle, const struct ble_gatt_error *error,
                            uint16_t mtu, void *arg) {
    (void)conn_handle; (void)arg;
    ESP_LOGI(TAG, "ATT MTU negotiated: %u (status=%d)", mtu, error->status);
    start_discovery();
    return 0;
}

static bool is_bonded_peer(const ble_addr_t *addr) {
    ble_addr_t peers[4];
    int num_peers = 0;
    if (ble_store_util_bonded_peers(peers, &num_peers, 4) != 0) {
        return false;
    }
    for (int i = 0; i < num_peers; i++) {
        if (ble_addr_cmp(&peers[i], addr) == 0) {
            return true;
        }
    }
    return false;
}

static bool name_starts_ci(const uint8_t *name, uint8_t name_len, const char *prefix) {
    size_t plen = strlen(prefix);
    if (name_len < plen) {
        return false;
    }
    for (size_t i = 0; i < plen; i++) {
        if (tolower((unsigned char)name[i]) != tolower((unsigned char)prefix[i])) {
            return false;
        }
    }
    return true;
}

static bool adv_is_supported_remote(const struct ble_gap_disc_desc *disc) {
    /* Reconnect immediately to an already-bonded remote even on directed/empty wake-up advs */
    if (is_bonded_peer(&disc->addr)) {
        return true;
    }
    if (disc->length_data == 0 || disc->data == NULL) {
        return false;
    }
    struct ble_hs_adv_fields fields;
    if (ble_hs_adv_parse_fields(&fields, disc->data, disc->length_data) != 0) {
        return false;
    }
    if (fields.name != NULL && fields.name_len > 0) {
        if ((fields.name_len == 2 && memcmp(fields.name, "AR", 2) == 0) ||
            name_starts_ci(fields.name, fields.name_len, "Amazon") ||
            name_starts_ci(fields.name, fields.name_len, "Fire") ||
            name_starts_ci(fields.name, fields.name_len, "onn") ||
            name_starts_ci(fields.name, fields.name_len, "Google") ||
            name_starts_ci(fields.name, fields.name_len, "Chromecast") ||
            name_starts_ci(fields.name, fields.name_len, "XMRM") ||
            name_starts_ci(fields.name, fields.name_len, "Xiaomi") ||
            name_starts_ci(fields.name, fields.name_len, "MI RC")) {
            return true;
        }
    }
    for (int i = 0; i < fields.num_uuids16; i++) {
        if (ble_uuid_u16(&fields.uuids16[i].u) == UUID_HID_SVC) {
            return true;
        }
    }
    for (int i = 0; i < fields.num_uuids128; i++) {
        if (ble_uuid_cmp(&fields.uuids128[i].u, &UUID_ATVV_SVC.u) == 0) {
            return true;
        }
    }
    return false;
}

static bool consumer_is_voice(uint16_t u) {
    return (u == VOICE_USAGE_SEARCH || u == VOICE_USAGE_CMD);
}

static void handle_notify(uint16_t attr_handle, const uint8_t *data, size_t len) {
    if (s_atvv_ctl_handle != 0 && attr_handle == s_atvv_ctl_handle) {
        atvv_handle_ctl(data, len);
        return;
    }
    if (s_atvv_rx_handle != 0 && attr_handle == s_atvv_rx_handle) {
        atvv_handle_audio(data, len);
        return;
    }

    uint8_t report_id = 0;
    for (int i = 0; i < s_report_count; i++) {
        if (s_reports[i].val_handle == attr_handle) {
            report_id = s_reports[i].report_id;
            break;
        }
    }
    if (report_id == 0) {
        /* Silence periodic 1-byte battery notifications while keeping debug access */
        ESP_LOGD(TAG, "Unknown notify handle=0x%04X len=%u", attr_handle, (unsigned)len);
        return;
    }

    if (report_id == REPORT_AUDIO) {
        if (s_voice_down || s_mic_latched) {
            s_last_audio_rx_us = esp_timer_get_time();
            opus_bridge_feed_opus(data, len);
        }
        return;
    }

    if (report_id == REPORT_CONSUMER && len >= 2) {
        uint16_t s0 = (uint16_t)(data[0] | ((uint16_t)data[1] << 8));
        uint16_t s1 = (len >= 4) ? (uint16_t)(data[2] | ((uint16_t)data[3] << 8)) : 0;
        bool voice_pressed = consumer_is_voice(s0) || consumer_is_voice(s1);
        bool is_atvv = (s_remote_mode == REMOTE_MODE_ATVV);

        if (voice_pressed && !s_voice_down) {
            voice_button_down(is_atvv);
            return;
        }
        if (!voice_pressed && s_voice_down && s0 == 0x0000 && s1 == 0x0000) {
            voice_button_up(is_atvv);
            return;
        }
        if (voice_pressed && s_voice_down) {
            return;
        }
    }

    usb_hid_handle_fire_report(report_id, data, len);
}

static int gap_event_cb(struct ble_gap_event *event, void *arg) {
    (void)arg;
    switch (event->type) {
        case BLE_GAP_EVENT_DISC:
            if (adv_is_supported_remote(&event->disc)) {
                ESP_LOGI(TAG, "Found BLE voice remote, connecting...");
                ble_gap_disc_cancel();
                ble_gap_connect(BLE_OWN_ADDR_PUBLIC, &event->disc.addr, 15000,
                                NULL, gap_event_cb, NULL);
            }
            break;

        case BLE_GAP_EVENT_CONNECT:
            if (event->connect.status == 0) {
                s_conn_handle = event->connect.conn_handle;
                ESP_LOGI(TAG, "Connected! handle=%u, initiating encryption...", s_conn_handle);
                amoled_ui_log("BLE CONNECTED");
                ble_gap_security_initiate(s_conn_handle);
            } else {
                ESP_LOGW(TAG, "Connect failed status=%d, rescanning", event->connect.status);
                start_scan();
            }
            break;

        case BLE_GAP_EVENT_ENC_CHANGE:
            ESP_LOGI(TAG, "Encryption change status=%d", event->enc_change.status);
            if (event->enc_change.status == 0) {
                if (ble_gattc_exchange_mtu(s_conn_handle, on_mtu_exchanged, NULL) != 0) {
                    start_discovery();
                }
            } else {
                ble_gap_terminate(s_conn_handle, BLE_ERR_REM_USER_CONN_TERM);
            }
            break;

        case BLE_GAP_EVENT_NOTIFY_RX: {
            uint8_t buf[256];
            uint16_t len = OS_MBUF_PKTLEN(event->notify_rx.om);
            if (len > sizeof(buf)) {
                len = sizeof(buf);
            }
            os_mbuf_copydata(event->notify_rx.om, 0, len, buf);
            handle_notify(event->notify_rx.attr_handle, buf, len);
            break;
        }

        case BLE_GAP_EVENT_DISCONNECT:
            ESP_LOGI(TAG, "Disconnected (reason=%d), rescanning...", event->disconnect.reason);
            amoled_ui_log("BLE DISCONN (%d)", event->disconnect.reason);
            s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
            s_remote_mode = REMOTE_MODE_NONE;
            s_voice_down = false;
            s_mic_latched = false;
            s_suppress_voice_release = false;
            s_atvv_audio_streaming = false;
            s_atvv_frame_pos = 0;
            usb_hid_release_all();
            usb_cdc_notify_remote_type();
            app_set_led_state(APP_LED_SCANNING);
            start_scan();
            break;

        case BLE_GAP_EVENT_DISC_COMPLETE:
            if (s_conn_handle == BLE_HS_CONN_HANDLE_NONE) {
                start_scan();
            }
            break;

        default:
            break;
    }
    return 0;
}

static void start_scan(void) {
    struct ble_gap_disc_params params = {
        .itvl = 0x0030,
        .window = 0x0030,
        .filter_duplicates = 0,
        .passive = 0,
    };
    int rc = ble_gap_disc(BLE_OWN_ADDR_PUBLIC, BLE_HS_FOREVER, &params, gap_event_cb, NULL);
    if (rc != 0 && rc != BLE_HS_EALREADY) {
        ESP_LOGW(TAG, "ble_gap_disc rc=%d", rc);
    }
}

static void on_sync(void) {
    ble_hs_util_ensure_addr(0);
    app_set_led_state(APP_LED_SCANNING);
    start_scan();
}

static void nimble_host_task(void *param) {
    (void)param;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

void ble_fire_remote_clear_bonds_and_scan(void) {
    ESP_LOGW(TAG, "Clearing all BLE bonds and restarting scan...");
    ble_store_clear();
    if (s_conn_handle != BLE_HS_CONN_HANDLE_NONE) {
        ble_gap_terminate(s_conn_handle, BLE_ERR_REM_USER_CONN_TERM);
    } else {
        ble_gap_disc_cancel();
        start_scan();
    }
}

static void mic_keepalive_task(void *param) {
    (void)param;
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(300));
        if (s_conn_handle == BLE_HS_CONN_HANDLE_NONE) {
            continue;
        }
        int64_t now = esp_timer_get_time();

        if (s_remote_mode == REMOTE_MODE_ATVV) {
            if (s_mic_latched) {
                if (!s_atvv_audio_streaming && (now - s_last_audio_rx_us) > MIC_KEEPALIVE_IDLE_US) {
                    s_last_audio_rx_us = now;
                    ESP_LOGI(TAG, "ATVV latch keepalive: re-sending MIC_OPEN");
                    atvv_send_mic_open();
                } else if (s_atvv_is_v1 && (now - s_last_atvv_extend_us) > ATVV_EXTEND_INTERVAL_US) {
                    s_last_atvv_extend_us = now;
                    atvv_send_mic_extend();
                }
            } else if (s_voice_down && s_atvv_is_v1 && (now - s_last_atvv_extend_us) > ATVV_EXTEND_INTERVAL_US) {
                s_last_atvv_extend_us = now;
                atvv_send_mic_extend();
            }
            continue;
        }

        if (s_mic_latched && s_mic_val_handle != 0) {
            if ((now - s_last_audio_rx_us) > MIC_KEEPALIVE_IDLE_US) {
                s_last_audio_rx_us = now;
                ESP_LOGI(TAG, "Mic latch keepalive: re-sending 0xF2=1");
                set_remote_mic(true);
            }
        }
    }
}

bool ble_fire_remote_is_mic_latched(void) {
    return s_mic_latched;
}

const char *ble_fire_remote_type_name(void) {
    if (s_conn_handle == BLE_HS_CONN_HANDLE_NONE) {
        return "NONE";
    }
    if (s_remote_mode == REMOTE_MODE_ATVV) {
        return "ATVV";
    }
    if (s_remote_mode == REMOTE_MODE_FIRE) {
        return "FIRE";
    }
    return "NONE";
}

void ble_fire_remote_toggle_mic_latch(void) {
    if (s_conn_handle == BLE_HS_CONN_HANDLE_NONE) {
        return;
    }
    bool is_atvv = (s_remote_mode == REMOTE_MODE_ATVV);
    if (s_mic_latched) {
        s_mic_latched = false;
        if (is_atvv) {
            atvv_send_mic_close();
        } else {
            set_remote_mic(false);
        }
        amoled_ui_log("MIC LATCH OFF");
        app_set_led_state(APP_LED_CONNECTED);
    } else {
        s_mic_latched = true;
        s_last_audio_rx_us = esp_timer_get_time();
        if (is_atvv) {
            opus_bridge_adpcm_reset(s_atvv_rate_hz);
            atvv_send_mic_open();
        } else {
            opus_bridge_reset();
            set_remote_mic(true);
        }
        amoled_ui_log("MIC LATCHED (LIVE)");
        app_set_led_state(APP_LED_MIC_LATCHED);
    }
}

void ble_fire_remote_init(void) {
    ESP_ERROR_CHECK(nimble_port_init());
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_NO_IO;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_store_config_init();
    ble_svc_gap_init();
    nimble_port_freertos_init(nimble_host_task);
    xTaskCreate(mic_keepalive_task, "mic_keep", 3072, NULL, 2, NULL);
}
