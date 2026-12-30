#include "app_state.h"

#include <string.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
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
    "FireTalker Debug Log",        /* 6: CDC Debug Console */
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

void usb_hid_release_all(void) {
    send_kbd(0, 0);
    send_consumer(0);
}

void usb_hid_voice_state(bool active) {
    /* Hold Alt+Win while Voice button is held so speed_speek records from FireTalker Remote Mic! */
    if (active) {
        send_kbd(KEYBOARD_MODIFIER_LEFTALT | KEYBOARD_MODIFIER_LEFTGUI, 0);
    } else {
        send_kbd(0, 0);
    }
}

void usb_hid_handle_fire_report(uint8_t report_id, const uint8_t *data, size_t len) {
    if (!data || len == 0) {
        return;
    }

    if (report_id == 0x01) {
        uint8_t k = data[0];
        if (k == 0x00) {
            send_kbd(0, 0);
            return;
        }
        switch (k) {
            case 0x52: amoled_ui_set_button("UP"); send_kbd(0, HID_KEY_ARROW_UP); break;
            case 0x51: amoled_ui_set_button("DOWN"); send_kbd(0, HID_KEY_ARROW_DOWN); break;
            case 0x50: amoled_ui_set_button("LEFT"); send_kbd(0, HID_KEY_ARROW_LEFT); break;
            case 0x4F: amoled_ui_set_button("RIGHT"); send_kbd(0, HID_KEY_ARROW_RIGHT); break;
            case 0x58: /* Center (Select) on B0CJZFM5NB */
            case 0x28: amoled_ui_set_button("SELECT"); send_kbd(0, HID_KEY_ENTER); break;
            case 0xF1: /* Back on B0CJZFM5NB */
            case 0x29: amoled_ui_set_button("BACK"); send_kbd(0, HID_KEY_BACKSPACE); break;
            default: break;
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
        switch (usage) {
            case 0x00CD: /* Play/Pause */
            case 0x00E2: /* Mute */
            case 0x00E9: /* Vol+ */
            case 0x00EA: /* Vol- */
                send_consumer(usage);
                break;
            case 0x00B4: /* Rewind -> Ctrl+Z */
                send_kbd_tap(KEYBOARD_MODIFIER_LEFTCTRL, HID_KEY_Z);
                break;
            case 0x00B3: /* Fast-Forward -> Ctrl+Y */
                send_kbd_tap(KEYBOARD_MODIFIER_LEFTCTRL, HID_KEY_Y);
                break;
            case 0x008D: /* TV Icon -> Alt+Tab */
                send_kbd_tap(KEYBOARD_MODIFIER_LEFTALT, HID_KEY_TAB);
                break;
            case 0x0223: /* Home -> Ctrl+A, Ctrl+C */
                send_kbd_tap(KEYBOARD_MODIFIER_LEFTCTRL, HID_KEY_A);
                vTaskDelay(pdMS_TO_TICKS(30));
                send_kbd_tap(KEYBOARD_MODIFIER_LEFTCTRL, HID_KEY_C);
                break;
            default:
                break;
        }
        return;
    }

    if (report_id == 0xEF && len >= 1) {
        switch (data[0]) {
            case 0xA1: /* Prime -> Ctrl+C */
                send_kbd_tap(KEYBOARD_MODIFIER_LEFTCTRL, HID_KEY_C);
                break;
            case 0xA2: /* Netflix -> Ctrl+A */
                send_kbd_tap(KEYBOARD_MODIFIER_LEFTCTRL, HID_KEY_A);
                break;
            case 0xA3: /* Disney+ -> Ctrl+V */
                send_kbd_tap(KEYBOARD_MODIFIER_LEFTCTRL, HID_KEY_V);
                break;
            case 0xA4: /* Peacock -> Esc */
                send_kbd_tap(0, HID_KEY_ESCAPE);
                break;
            default:
                break;
        }
    }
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
    tinyusb_config_cdcacm_t acm_cfg = {
        .usb_dev = TINYUSB_USBDEV_0,
        .cdc_port = TINYUSB_CDC_ACM_0,
        .rx_unread_buf_sz = 64,
    };
    if (tusb_cdc_acm_init(&acm_cfg) == ESP_OK) {
        esp_tusb_init_console(TINYUSB_CDC_ACM_0);
    }
    xTaskCreatePinnedToCore(uac_audio_pump_task, "uac_mic", 3072, NULL, 6, NULL, 1);
    ESP_LOGI(TAG, "TinyUSB composite UAC1 Mic (16 kHz) + HID + CDC initialized");
}
