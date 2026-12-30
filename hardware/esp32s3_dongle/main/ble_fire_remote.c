#include "app_state.h"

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

static const char *TAG = "ble_fire";

#define UUID_HID_SVC        0x1812
#define UUID_HID_REPORT     0x2A4D
#define UUID_CCCD           0x2902
#define UUID_REPORT_REF     0x2908

#define REPORT_CONSUMER     0x02
#define REPORT_AUDIO        0xF0
#define REPORT_MIC          0xF2
#define VOICE_USAGE         0x0221

#define MAX_REPORTS 12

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
static uint16_t s_hid_svc_start = 0;
static uint16_t s_hid_svc_end = 0;
static hid_report_entry_t s_reports[MAX_REPORTS];
static int s_report_count = 0;
static int s_disc_idx = 0;
static uint16_t s_mic_val_handle = 0;
static bool s_voice_down = false;
static volatile bool s_mic_latched = false;
static bool s_suppress_voice_release = false;
static int64_t s_last_voice_down_us = 0;
static volatile int64_t s_last_audio_rx_us = 0;

#define DOUBLE_PRESS_WINDOW_US 450000 /* 450 ms double-tap window */
#define MIC_KEEPALIVE_IDLE_US  900000 /* Re-enable 0xF2 if Opus pauses >900 ms while latched */

static void start_scan(void);
static void discover_next_report_descriptors(void);
static void subscribe_next_report(void);

static int gap_event_cb(struct ble_gap_event *event, void *arg);

static void set_remote_mic(bool enable) {
    if (s_conn_handle == BLE_HS_CONN_HANDLE_NONE || s_mic_val_handle == 0) {
        return;
    }
    uint8_t val = enable ? 0x01 : 0x00;
    int rc = ble_gattc_write_no_rsp_flat(s_conn_handle, s_mic_val_handle, &val, 1);
    ESP_LOGI(TAG, "Set remote mic 0xF2=%d (handle=0x%04x rc=%d)", val, s_mic_val_handle, rc);
}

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
    ESP_LOGI(TAG, "Fire TV remote ready! (mic handle=0x%04X)", s_mic_val_handle);
    amoled_ui_log("REMOTE READY MIC=0X%02X", s_mic_val_handle & 0xFF);
    app_set_led_state(APP_LED_CONNECTED);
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
    /* Descriptor discovery done for this characteristic */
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

static int on_svc_disc(uint16_t conn_handle, const struct ble_gatt_error *error,
                       const struct ble_gatt_svc *service, void *arg) {
    (void)conn_handle; (void)arg;
    if (error->status == 0 && service) {
        s_hid_svc_start = service->start_handle;
        s_hid_svc_end = service->end_handle;
        ESP_LOGI(TAG, "Found 0x1812 HID service [0x%04X..0x%04X]", s_hid_svc_start, s_hid_svc_end);
        return 0;
    }
    if (s_hid_svc_start != 0) {
        s_report_count = 0;
        s_mic_val_handle = 0;
        ble_gattc_disc_all_chrs(s_conn_handle, s_hid_svc_start, s_hid_svc_end, on_chr_disc, NULL);
    }
    return 0;
}

static void start_discovery(void) {
    const ble_uuid16_t hid_uuid = BLE_UUID16_INIT(UUID_HID_SVC);
    ble_gattc_disc_svc_by_uuid(s_conn_handle, &hid_uuid.u, on_svc_disc, NULL);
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

static bool adv_is_fire_remote(const struct ble_gap_disc_desc *disc) {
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
            (fields.name_len >= 6 && memcmp(fields.name, "Amazon", 6) == 0) ||
            (fields.name_len >= 4 && memcmp(fields.name, "Fire", 4) == 0)) {
            return true;
        }
    }
    for (int i = 0; i < fields.num_uuids16; i++) {
        if (ble_uuid_u16(&fields.uuids16[i].u) == UUID_HID_SVC) {
            return true;
        }
    }
    return false;
}

static void handle_notify(uint16_t attr_handle, const uint8_t *data, size_t len) {
    uint8_t report_id = 0;
    for (int i = 0; i < s_report_count; i++) {
        if (s_reports[i].val_handle == attr_handle) {
            report_id = s_reports[i].report_id;
            break;
        }
    }
    if (report_id == 0) {
        return;
    }

    if (report_id == REPORT_AUDIO) {
        if (s_voice_down || s_mic_latched) {
            s_last_audio_rx_us = esp_timer_get_time();
            opus_bridge_feed_opus(data, len);
        }
        return;
    }

    if (report_id == REPORT_CONSUMER && len >= 4) {
        uint16_t s0 = (uint16_t)(data[0] | ((uint16_t)data[1] << 8));
        uint16_t s1 = (uint16_t)(data[2] | ((uint16_t)data[3] << 8));
        bool voice_pressed = (s0 == VOICE_USAGE || s1 == VOICE_USAGE);
        if (voice_pressed && !s_voice_down) {
            s_voice_down = true;
            int64_t now = esp_timer_get_time();

            /* If already latched hands-free, tapping Voice turns latch OFF */
            if (s_mic_latched) {
                s_mic_latched = false;
                s_suppress_voice_release = true;
                set_remote_mic(false);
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
                opus_bridge_reset();
                set_remote_mic(true);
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
            opus_bridge_reset();
            set_remote_mic(true);
            amoled_ui_set_button("VOICE");
            amoled_ui_log("VOICE DOWN (0XF2=1)");
            app_set_led_state(APP_LED_MIC_LIVE);
            usb_hid_voice_state(true);
            return;
        }
        if (!voice_pressed && s_voice_down) {
            s_voice_down = false;
            if (s_suppress_voice_release) {
                s_suppress_voice_release = false;
                return;
            }
            if (!s_mic_latched) {
                set_remote_mic(false);
                amoled_ui_log("VOICE UP (0XF2=0)");
                app_set_led_state(APP_LED_CONNECTED);
                usb_hid_voice_state(false);
            }
            return;
        }
    }

    usb_hid_handle_fire_report(report_id, data, len);
}

static int gap_event_cb(struct ble_gap_event *event, void *arg) {
    (void)arg;
    switch (event->type) {
        case BLE_GAP_EVENT_DISC:
            if (adv_is_fire_remote(&event->disc)) {
                ESP_LOGI(TAG, "Found Fire TV remote, connecting...");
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
            uint8_t buf[128];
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
            s_voice_down = false;
            s_mic_latched = false;
            s_suppress_voice_release = false;
            usb_hid_release_all();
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
        if (s_mic_latched && s_conn_handle != BLE_HS_CONN_HANDLE_NONE && s_mic_val_handle != 0) {
            int64_t now = esp_timer_get_time();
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

void ble_fire_remote_toggle_mic_latch(void) {
    if (s_conn_handle == BLE_HS_CONN_HANDLE_NONE) {
        return;
    }
    if (s_mic_latched) {
        s_mic_latched = false;
        set_remote_mic(false);
        amoled_ui_log("MIC LATCH OFF");
        app_set_led_state(APP_LED_CONNECTED);
    } else {
        s_mic_latched = true;
        s_last_audio_rx_us = esp_timer_get_time();
        opus_bridge_reset();
        set_remote_mic(true);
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
    xTaskCreate(mic_keepalive_task, "mic_keep", 2560, NULL, 2, NULL);
}
