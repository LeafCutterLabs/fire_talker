#include "app_state.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "tinyusb.h"
#include "tusb_cdc_acm.h"
#include "tusb_console.h"
#include "class/audio/audio_device.h"
#include "class/hid/hid_device.h"

static const char *TAG = "usb_dev";

/* Report IDs for our USB HID interface */
#define HID_RID_KEYBOARD 1
#define HID_RID_CONSUMER 2

/* 16 kHz mono 16-bit PCM = 32 bytes per 1 ms USB frame */
#define UAC_SAMPLE_RATE      16000
#define UAC_FRAME_BYTES      32
#define UAC_EP_SIZE          34

/* HID Report Descriptor: Standard Keyboard + Consumer Control */
static const uint8_t s_hid_report_desc[] = {
    TUD_HID_REPORT_DESC_KEYBOARD(HID_REPORT_ID(HID_RID_KEYBOARD)),
    TUD_HID_REPORT_DESC_CONSUMER(HID_REPORT_ID(HID_RID_CONSUMER)),
};

enum {
    ITF_NUM_AUDIO_CONTROL = 0,
    ITF_NUM_AUDIO_STREAMING,
    ITF_NUM_HID,
    ITF_NUM_CDC,
    ITF_NUM_CDC_DATA,
    ITF_NUM_TOTAL
};

#define EPNUM_AUDIO_IN  0x81
#define EPNUM_HID       0x82
#define EPNUM_CDC_NOTIF 0x83
#define EPNUM_CDC_OUT   0x04
#define EPNUM_CDC_IN    0x84

#define UAC1_IAD_LEN 8
#define CONFIG_TOTAL_LEN (TUD_CONFIG_DESC_LEN + UAC1_IAD_LEN + TUD_AUDIO10_MIC_ONE_CH_DESC_LEN(1) + TUD_HID_DESC_LEN + TUD_CDC_DESC_LEN)

static const uint8_t s_config_desc[] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_NUM_TOTAL, 0, CONFIG_TOTAL_LEN, 0x00, 100),
    /* IAD grouping Audio Control (ITF 0) + Audio Streaming (ITF 1) for composite Windows usbccgp */
    UAC1_IAD_LEN, TUSB_DESC_INTERFACE_ASSOCIATION, ITF_NUM_AUDIO_CONTROL, 2,
    TUSB_CLASS_AUDIO, AUDIO_SUBCLASS_CONTROL, 0x00, 5,
    TUD_AUDIO10_MIC_ONE_CH_DESCRIPTOR(
        ITF_NUM_AUDIO_CONTROL, 5, 2, 16, EPNUM_AUDIO_IN, UAC_EP_SIZE, UAC_SAMPLE_RATE),
    TUD_HID_DESCRIPTOR(
        ITF_NUM_HID, 4, HID_ITF_PROTOCOL_NONE, sizeof(s_hid_report_desc), EPNUM_HID, 16, 5),
    TUD_CDC_DESCRIPTOR(
        ITF_NUM_CDC, 6, EPNUM_CDC_NOTIF, 8, EPNUM_CDC_OUT, EPNUM_CDC_IN, 64),
};

static const char *s_string_desc[] = {
    (const char[]){0x09, 0x04},   /* 0: English (0x0409) */
    "FireTalker",                  /* 1: Manufacturer */
    "FireTalker Remote Bridge",    /* 2: Product */
    "FT-S3-0001",                  /* 3: Serial */
    "FireTalker HID",              /* 4: HID Interface */
    "FireTalker Remote Mic",       /* 5: UAC Microphone Interface */
    "FireTalker Config/Log",       /* 6: CDC Config + Debug Console */
};

/* --- UAC 1.0 Microphone State & Callbacks --- */
static bool s_mic_muted = false;
static int16_t s_mic_volume = 0; /* 0 dB */
static uint32_t s_mic_freq = UAC_SAMPLE_RATE;
static volatile bool s_uac_streaming = false;

bool tud_audio_set_itf_cb(uint8_t rhport, tusb_control_request_t const *p_request) {
    (void)rhport;
    uint8_t const itf = tu_u16_low(tu_le16toh(p_request->wIndex));
    uint8_t const alt = tu_u16_low(tu_le16toh(p_request->wValue));
    if (itf == ITF_NUM_AUDIO_STREAMING) {
        s_uac_streaming = (alt != 0);
        ESP_LOGI(TAG, "USB Mic streaming -> %s", s_uac_streaming ? "ON" : "OFF");
    }
    return true;
}

bool tud_audio_set_req_ep_cb(uint8_t rhport, tusb_control_request_t const *p_request, uint8_t *pBuff) {
    (void)rhport;
    uint8_t ctrl_sel = TU_U16_HIGH(p_request->wValue);
    if (ctrl_sel == AUDIO10_EP_CTRL_SAMPLING_FREQ && p_request->wLength >= 3) {
        s_mic_freq = (uint32_t)pBuff[0] | ((uint32_t)pBuff[1] << 8) | ((uint32_t)pBuff[2] << 16);
        return true;
    }
    return true;
}

bool tud_audio_get_req_ep_cb(uint8_t rhport, tusb_control_request_t const *p_request) {
    uint8_t ctrl_sel = TU_U16_HIGH(p_request->wValue);
    if (ctrl_sel == AUDIO10_EP_CTRL_SAMPLING_FREQ) {
        uint8_t freq[3] = {
            (uint8_t)(s_mic_freq & 0xFF),
            (uint8_t)((s_mic_freq >> 8) & 0xFF),
            (uint8_t)((s_mic_freq >> 16) & 0xFF),
        };
        return tud_audio_buffer_and_schedule_control_xfer(rhport, p_request, freq, sizeof(freq));
    }
    return false;
}

bool tud_audio_set_req_entity_cb(uint8_t rhport, tusb_control_request_t const *p_request, uint8_t *pBuff) {
    (void)rhport;
    uint8_t ctrl_sel = TU_U16_HIGH(p_request->wValue);
    uint8_t entity_id = TU_U16_HIGH(p_request->wIndex);
    if (entity_id == 0x02) { /* Feature Unit */
        if (ctrl_sel == AUDIO10_FU_CTRL_MUTE && p_request->wLength >= 1) {
            s_mic_muted = (pBuff[0] != 0);
            return true;
        }
        if (ctrl_sel == AUDIO10_FU_CTRL_VOLUME && p_request->wLength >= 2) {
            memcpy(&s_mic_volume, pBuff, sizeof(s_mic_volume));
            return true;
        }
    }
    return true;
}

bool tud_audio_get_req_entity_cb(uint8_t rhport, tusb_control_request_t const *p_request) {
    uint8_t ctrl_sel = TU_U16_HIGH(p_request->wValue);
    uint8_t entity_id = TU_U16_HIGH(p_request->wIndex);
    uint8_t req = p_request->bRequest;

    if (entity_id == 0x02) { /* Feature Unit */
        if (ctrl_sel == AUDIO10_FU_CTRL_MUTE) {
            uint8_t m = s_mic_muted ? 1 : 0;
            return tud_audio_buffer_and_schedule_control_xfer(rhport, p_request, &m, sizeof(m));
        }
        if (ctrl_sel == AUDIO10_FU_CTRL_VOLUME) {
            int16_t val = s_mic_volume;
            if (req == AUDIO10_CS_REQ_GET_MIN) val = -90 * 256;
            else if (req == AUDIO10_CS_REQ_GET_MAX) val = 0;
            else if (req == AUDIO10_CS_REQ_GET_RES) val = 256;
            return tud_audio_buffer_and_schedule_control_xfer(rhport, p_request, &val, sizeof(val));
        }
    }
    return false;
}

static void uac_audio_pump_task(void *arg) {
    (void)arg;
    uint8_t pcm[UAC_FRAME_BYTES];
    TickType_t last_wake = xTaskGetTickCount();

    while (1) {
        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(1));
        if (!tud_mounted() || !s_uac_streaming) {
            continue;
        }
        size_t got = opus_bridge_read_pcm(pcm, sizeof(pcm));
        if (got < sizeof(pcm)) {
            memset(pcm + got, 0, sizeof(pcm) - got);
        }
        if (s_mic_muted) {
            memset(pcm, 0, sizeof(pcm));
        }
        tud_audio_write(pcm, sizeof(pcm));
    }
}

/* --- TinyUSB HID Callbacks --- */
uint8_t const *tud_hid_descriptor_report_cb(uint8_t instance) {
    (void)instance;
    return s_hid_report_desc;
}

uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t report_id,
                               hid_report_type_t report_type,
                               uint8_t *buffer, uint16_t reqlen) {
    (void)instance; (void)report_id; (void)report_type; (void)buffer; (void)reqlen;
    return 0;
}

void tud_hid_set_report_cb(uint8_t instance, uint8_t report_id,
                           hid_report_type_t report_type,
                           uint8_t const *buffer, uint16_t bufsize) {
    (void)instance; (void)report_id; (void)report_type; (void)buffer; (void)bufsize;
}

static bool wait_hid_ready(int timeout_ms) {
    for (int i = 0; i < timeout_ms; i += 2) {
        if (!tud_mounted()) return false;
        if (tud_hid_ready()) return true;
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    return tud_mounted() && tud_hid_ready();
}

static void send_kbd(uint8_t modifier, uint8_t keycode) {
    if (!wait_hid_ready(40)) {
        return;
    }
    uint8_t keys[6] = {keycode, 0, 0, 0, 0, 0};
    tud_hid_keyboard_report(HID_RID_KEYBOARD, modifier, keys);
}

static void send_kbd_tap(uint8_t modifier, uint8_t keycode) {
    send_kbd(modifier, keycode);
    vTaskDelay(pdMS_TO_TICKS(18));
    send_kbd(0, 0);
}

static void send_consumer(uint16_t usage) {
    if (!wait_hid_ready(40)) {
        return;
    }
    tud_hid_report(HID_RID_CONSUMER, &usage, sizeof(usage));
}

/* --- USB CDC WebSerial Configurator Protocol (@FT: lines) --- */
#define CDC_LINE_MAX        128
#define CFG_MUTE_TIMEOUT_US 12000000LL /* Auto-unmute after 12s if browser tab closes unexpectedly */
static QueueHandle_t s_cdc_cmd_queue = NULL;
static char s_cdc_rx_line[CDC_LINE_MAX];
static size_t s_cdc_rx_len = 0;
static volatile bool s_cfg_mute = false;
static volatile int64_t s_cfg_mute_until_us = 0;

static bool cfg_mute_active(void) {
    if (!s_cfg_mute) {
        return false;
    }
    if (esp_timer_get_time() > s_cfg_mute_until_us) {
        s_cfg_mute = false;
        ESP_LOGI(TAG, "Config mute expired (no heartbeat); resuming HID output");
        return false;
    }
    return true;
}

static void cdc_send_line(const char *fmt, ...) {
    if (!tud_mounted()) {
        return;
    }
    char buf[160];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf) - 2, fmt, ap);
    va_end(ap);
    if (n <= 0) {
        return;
    }
    if (n > (int)(sizeof(buf) - 3)) {
        n = (int)(sizeof(buf) - 3);
    }
    buf[n++] = '\r';
    buf[n++] = '\n';
    tinyusb_cdcacm_write_queue(TINYUSB_CDC_ACM_0, (const uint8_t *)buf, (size_t)n);
    tinyusb_cdcacm_write_flush(TINYUSB_CDC_ACM_0, pdMS_TO_TICKS(20));
}

void usb_cdc_notify_remote_type(void) {
    cdc_send_line("@FT:REMOTE %s", ble_fire_remote_type_name());
}

static void cdc_send_full_map(void) {
    cdc_send_line("@FT:REMOTE %s", ble_fire_remote_type_name());
    cdc_send_line("@FT:MAP_BEGIN");
    for (int i = 0; i < FT_BTN_COUNT; i++) {
        const ft_binding_t *b = keymap_get((ft_button_id_t)i);
        if (!b) continue;
        cdc_send_line("@FT:BTN %s %u %u %u %u %u %u",
                      keymap_button_name((ft_button_id_t)i),
                      (unsigned)b->type,
                      (unsigned)b->mod1,
                      (unsigned)b->key1,
                      (unsigned)b->hold,
                      (unsigned)b->mod2,
                      (unsigned)b->key2);
    }
    cdc_send_line("@FT:MAP_END");
}

static void cdc_handle_cmd(const char *line) {
    if (strcmp(line, "PING") == 0) {
        cdc_send_line("@FT:PONG");
        return;
    }
    if (strcmp(line, "INFO") == 0) {
        usb_cdc_notify_remote_type();
        return;
    }
    if (strcmp(line, "CFG 1") == 0) {
        s_cfg_mute = true;
        s_cfg_mute_until_us = esp_timer_get_time() + CFG_MUTE_TIMEOUT_US;
        usb_hid_release_all();
        cdc_send_line("@FT:OK CFG 1");
        amoled_ui_log("CFG MUTE ON");
        return;
    }
    if (strcmp(line, "CFG 0") == 0) {
        s_cfg_mute = false;
        s_cfg_mute_until_us = 0;
        cdc_send_line("@FT:OK CFG 0");
        amoled_ui_log("CFG MUTE OFF");
        return;
    }
    if (strcmp(line, "KEEP") == 0) {
        if (s_cfg_mute) {
            s_cfg_mute_until_us = esp_timer_get_time() + CFG_MUTE_TIMEOUT_US;
        }
        return;
    }
    if (strcmp(line, "GET") == 0) {
        cdc_send_full_map();
        return;
    }
    if (strcmp(line, "SAVE") == 0) {
        bool ok = keymap_save();
        cdc_send_line(ok ? "@FT:OK SAVE" : "@FT:ERR SAVE");
        if (ok) {
            amoled_ui_log("KEYMAP SAVED");
        }
        return;
    }
    if (strcmp(line, "RESET") == 0) {
        keymap_reset_defaults();
        cdc_send_line("@FT:OK RESET");
        cdc_send_full_map();
        amoled_ui_log("KEYMAP RESET");
        return;
    }
    if (strncmp(line, "SET ", 4) == 0) {
        char name[32];
        unsigned type = 0, mod1 = 0, key1 = 0, hold = 0, mod2 = 0, key2 = 0;
        int parsed = sscanf(line + 4, "%31s %u %u %u %u %u %u",
                            name, &type, &mod1, &key1, &hold, &mod2, &key2);
        ft_button_id_t btn = keymap_button_from_name(name);
        if (parsed == 7 && btn != FT_BTN_NONE && type <= FT_ACT_MIC_TOGGLE) {
            ft_binding_t b = {
                .type = (uint8_t)type,
                .mod1 = (uint8_t)mod1,
                .key1 = (uint16_t)key1,
                .hold = (uint8_t)(hold ? 1 : 0),
                .mod2 = (uint8_t)mod2,
                .key2 = (uint8_t)key2,
            };
            keymap_set(btn, &b);
            cdc_send_line("@FT:OK SET %s", name);
        } else {
            cdc_send_line("@FT:ERR SET");
        }
        return;
    }
}

static void cdc_rx_cb(int itf, cdcacm_event_t *event) {
    (void)event;
    uint8_t buf[64];
    size_t rx_size = 0;
    while (tinyusb_cdcacm_read(itf, buf, sizeof(buf), &rx_size) == ESP_OK && rx_size > 0) {
        for (size_t i = 0; i < rx_size; i++) {
            char c = (char)buf[i];
            if (c == '\r' || c == '\n') {
                if (s_cdc_rx_len > 0) {
                    s_cdc_rx_line[s_cdc_rx_len] = '\0';
                    if (s_cdc_cmd_queue) {
                        xQueueSend(s_cdc_cmd_queue, s_cdc_rx_line, 0);
                    }
                    s_cdc_rx_len = 0;
                }
            } else if (s_cdc_rx_len < CDC_LINE_MAX - 1) {
                s_cdc_rx_line[s_cdc_rx_len++] = c;
            }
        }
    }
}

static void cdc_cfg_task(void *arg) {
    (void)arg;
    char line[CDC_LINE_MAX];
    while (1) {
        if (xQueueReceive(s_cdc_cmd_queue, line, portMAX_DELAY) == pdTRUE) {
            cdc_handle_cmd(line);
        }
    }
}

void usb_hid_release_all(void) {
    send_kbd(0, 0);
    send_consumer(0);
}

static void cdc_line_state_cb(int itf, cdcacm_event_t *event) {
    (void)itf;
    if (!event->line_state_changed_data.dtr && s_cfg_mute) {
        s_cfg_mute = false;
        s_cfg_mute_until_us = 0;
        ESP_LOGI(TAG, "CDC DTR dropped; auto-unmuting buttons");
    }
}

static void execute_binding_press(ft_button_id_t btn) {
    const char *name = keymap_button_name(btn);
    amoled_ui_set_button(name);
    cdc_send_line("@FT:PRESS %s", name);

    if (cfg_mute_active()) {
        return;
    }

    const ft_binding_t *b = keymap_get(btn);
    if (!b || b->type == FT_ACT_NONE) {
        return;
    }
    switch (b->type) {
        case FT_ACT_KBD:
            if (b->hold) {
                send_kbd(b->mod1, (uint8_t)b->key1);
            } else {
                send_kbd_tap(b->mod1, (uint8_t)b->key1);
            }
            break;
        case FT_ACT_CONSUMER:
            send_consumer(b->key1);
            break;
        case FT_ACT_KBD_SEQ:
            send_kbd_tap(b->mod1, (uint8_t)b->key1);
            if (b->mod2 || b->key2) {
                vTaskDelay(pdMS_TO_TICKS(30));
                send_kbd_tap(b->mod2, b->key2);
            }
            break;
        case FT_ACT_MIC_TOGGLE:
            ble_fire_remote_toggle_mic_latch();
            break;
        default:
            break;
    }
}

void usb_hid_voice_state(bool active) {
    if (active) {
        cdc_send_line("@FT:PRESS VOICE");
    }
    if (cfg_mute_active()) {
        return;
    }
    const ft_binding_t *b = keymap_get(FT_BTN_VOICE);
    if (active) {
        if (b && b->type == FT_ACT_KBD) {
            send_kbd(b->mod1, (uint8_t)b->key1);
        } else if (b && b->type == FT_ACT_CONSUMER) {
            send_consumer(b->key1);
        }
    } else {
        if (b && b->type == FT_ACT_CONSUMER) {
            send_consumer(0);
        } else {
            send_kbd(0, 0);
        }
    }
}

void usb_hid_handle_fire_report(uint8_t report_id, const uint8_t *data, size_t len) {
    if (!data || len == 0) {
        return;
    }

    if (report_id == 0x01) {
        uint8_t k = data[0];
        /* Standard 8-byte boot keyboard reports carry modifiers in byte 0 and keycode in byte 2 */
        if (len >= 3 && k == 0x00 && data[2] != 0x00) {
            k = data[2];
        }
        if (k == 0x00) {
            send_kbd(0, 0);
            send_consumer(0);
            return;
        }
        ft_button_id_t btn = FT_BTN_NONE;
        switch (k) {
            case 0x52: btn = FT_BTN_UP; break;
            case 0x51: btn = FT_BTN_DOWN; break;
            case 0x50: btn = FT_BTN_LEFT; break;
            case 0x4F: btn = FT_BTN_RIGHT; break;
            case 0x58: /* Center (Select) on B0CJZFM5NB */
            case 0x28: btn = FT_BTN_SELECT; break;
            case 0xF1: /* Back on B0CJZFM5NB */
            case 0x29: btn = FT_BTN_BACK; break;
            case 0x65: btn = FT_BTN_MENU; break;
            case 0x80: btn = FT_BTN_VOL_UP; break;   /* Vol + on onn. Google TV remote */
            case 0x81: btn = FT_BTN_VOL_DOWN; break; /* Vol - on onn. Google TV remote */
            default:
                ESP_LOGI(TAG, "Unmapped KBD rid=0x01 key=0x%02X len=%u", k, (unsigned)len);
                amoled_ui_log("KBD 0X%02X L=%u", k, (unsigned)len);
                break;
        }
        if (btn != FT_BTN_NONE) {
            execute_binding_press(btn);
        }
        return;
    }

    if (report_id == 0x02 && len >= 2) {
        uint16_t usage = (uint16_t)(data[0] | ((uint16_t)data[1] << 8));
        if (usage == 0x0000) {
            send_consumer(0);
            send_kbd(0, 0);
            return;
        }
        ft_button_id_t btn = FT_BTN_NONE;
        switch (usage) {
            case 0x0040: btn = FT_BTN_MENU; break;
            case 0x009F: btn = FT_BTN_MENU; break;         /* Settings gear on onn. Google TV remote */
            case 0x0041: btn = FT_BTN_SELECT; break;       /* Menu Pick (Google TV OK) */
            case 0x0042: btn = FT_BTN_UP; break;           /* Menu Up */
            case 0x0043: btn = FT_BTN_DOWN; break;         /* Menu Down */
            case 0x0044: btn = FT_BTN_LEFT; break;         /* Menu Left */
            case 0x0045: btn = FT_BTN_RIGHT; break;        /* Menu Right */
            case 0x00CD: btn = FT_BTN_PLAY_PAUSE; break;
            case 0x019C: btn = FT_BTN_PROFILE; break;      /* Profile on onn. Google TV remote */
            case 0x00E2: btn = FT_BTN_MUTE; break;
            case 0x00E9: btn = FT_BTN_VOL_UP; break;
            case 0x00EA: btn = FT_BTN_VOL_DOWN; break;
            case 0x00B4: btn = FT_BTN_REWIND; break;
            case 0x009D: btn = FT_BTN_REWIND; break;       /* Ch - on onn. Google TV remote */
            case 0x00B3: btn = FT_BTN_FAST_FORWARD; break;
            case 0x009C: btn = FT_BTN_FAST_FORWARD; break; /* Ch + on onn. Google TV remote */
            case 0x008D: btn = FT_BTN_TV_GUIDE; break;
            case 0x0223: btn = FT_BTN_HOME; break;
            case 0x0224: btn = FT_BTN_BACK; break;
            case 0x0077: btn = FT_BTN_APP_PRIME; break;    /* YouTube on onn. Google TV remote */
            case 0x0078: btn = FT_BTN_APP_NETFLIX; break;  /* Netflix on onn. Google TV remote */
            case 0x007A: btn = FT_BTN_APP_DISNEY; break;   /* Disney+ on onn. Google TV remote */
            case 0x0079: btn = FT_BTN_APP_PEACOCK; break;  /* Paramount+ on onn. Google TV remote */
            case 0x0030: btn = FT_BTN_POWER; break;        /* Power on onn. Google TV remote */
            case 0x01BB: btn = FT_BTN_INPUT; break;        /* Input on onn. Google TV remote */
            default:
                ESP_LOGI(TAG, "Unmapped CONSUMER rid=0x02 usage=0x%04X len=%u", usage, (unsigned)len);
                amoled_ui_log("CON 0X%04X", usage);
                break;
        }
        if (btn != FT_BTN_NONE) {
            execute_binding_press(btn);
        }
        return;
    }

    if (report_id == 0xEF && len >= 1) {
        ft_button_id_t btn = FT_BTN_NONE;
        switch (data[0]) {
            case 0xA1: btn = FT_BTN_APP_PRIME; break;
            case 0xA2: btn = FT_BTN_APP_NETFLIX; break;
            case 0xA3: btn = FT_BTN_APP_DISNEY; break;
            case 0xA4: btn = FT_BTN_APP_PEACOCK; break;
            default:
                ESP_LOGI(TAG, "Unmapped VENDOR rid=0xEF val=0x%02X len=%u", data[0], (unsigned)len);
                amoled_ui_log("EF 0X%02X", data[0]);
                break;
        }
        if (btn != FT_BTN_NONE) {
            execute_binding_press(btn);
        }
        return;
    }

    ESP_LOGI(TAG, "Unmapped HID rid=0x%02X len=%u d0=0x%02X d1=0x%02X",
             report_id, (unsigned)len, data[0], len > 1 ? data[1] : 0);
    amoled_ui_log("HID R%02X %02X%02X", report_id, data[0], len > 1 ? data[1] : 0);
}

void usb_device_init(void) {
    const tinyusb_config_t tusb_cfg = {
        .device_descriptor = NULL,
        .string_descriptor = s_string_desc,
        .string_descriptor_count = sizeof(s_string_desc) / sizeof(s_string_desc[0]),
        .external_phy = false,
        .configuration_descriptor = s_config_desc,
    };
    ESP_ERROR_CHECK(tinyusb_driver_install(&tusb_cfg));
    s_cdc_cmd_queue = xQueueCreate(8, CDC_LINE_MAX);
    xTaskCreate(cdc_cfg_task, "cdc_cfg", 4096, NULL, 3, NULL);
    tinyusb_config_cdcacm_t acm_cfg = {
        .usb_dev = TINYUSB_USBDEV_0,
        .cdc_port = TINYUSB_CDC_ACM_0,
        .rx_unread_buf_sz = 128,
        .callback_rx = &cdc_rx_cb,
        .callback_rx_wanted_char = NULL,
        .callback_line_state_changed = &cdc_line_state_cb,
        .callback_line_coding_changed = NULL,
    };
    if (tusb_cdc_acm_init(&acm_cfg) == ESP_OK) {
        esp_tusb_init_console(TINYUSB_CDC_ACM_0);
    }
    xTaskCreatePinnedToCore(uac_audio_pump_task, "uac_mic", 3072, NULL, 6, NULL, 1);
    ESP_LOGI(TAG, "TinyUSB composite UAC1 Mic (16 kHz) + HID + CDC Config initialized");
}
