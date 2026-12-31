#include "app_state.h"

#include <string.h>
#include "class/hid/hid.h"
#include "esp_log.h"
#include "nvs.h"

static const char *TAG = "keymap";

#define KEYMAP_NVS_NS    "ft_keymap"
#define KEYMAP_NVS_KEY   "v1"
#define KEYMAP_MAGIC     0x46544B4Du /* 'FTKM' */
#define KEYMAP_VERSION   2
#define KEYMAP_V1_COUNT  20

typedef struct {
    uint32_t magic;
    uint32_t version;
    ft_binding_t entries[FT_BTN_COUNT];
} ft_keymap_blob_t;

typedef struct {
    uint32_t magic;
    uint32_t version;
    ft_binding_t entries[KEYMAP_V1_COUNT];
} ft_keymap_blob_v1_t;

static const char *const s_btn_names[FT_BTN_COUNT] = {
    [FT_BTN_VOICE]        = "VOICE",
    [FT_BTN_UP]           = "UP",
    [FT_BTN_DOWN]         = "DOWN",
    [FT_BTN_LEFT]         = "LEFT",
    [FT_BTN_RIGHT]        = "RIGHT",
    [FT_BTN_SELECT]       = "SELECT",
    [FT_BTN_BACK]         = "BACK",
    [FT_BTN_HOME]         = "HOME",
    [FT_BTN_MENU]         = "MENU",
    [FT_BTN_REWIND]       = "REWIND",
    [FT_BTN_PLAY_PAUSE]   = "PLAY_PAUSE",
    [FT_BTN_FAST_FORWARD] = "FAST_FORWARD",
    [FT_BTN_VOL_UP]       = "VOL_UP",
    [FT_BTN_VOL_DOWN]     = "VOL_DOWN",
    [FT_BTN_MUTE]         = "MUTE",
    [FT_BTN_TV_GUIDE]     = "TV_GUIDE",
    [FT_BTN_APP_PRIME]    = "APP_PRIME",
    [FT_BTN_APP_NETFLIX]  = "APP_NETFLIX",
    [FT_BTN_APP_DISNEY]   = "APP_DISNEY",
    [FT_BTN_APP_PEACOCK]  = "APP_PEACOCK",
    [FT_BTN_POWER]        = "POWER",
    [FT_BTN_INPUT]        = "INPUT",
    [FT_BTN_PROFILE]      = "PROFILE",
};

static ft_binding_t s_map[FT_BTN_COUNT];

static void load_defaults(void) {
    memset(s_map, 0, sizeof(s_map));

    /* Voice button holds Alt+Win while pressed so speed_speek records from FireTalker Remote Mic */
    s_map[FT_BTN_VOICE]        = (ft_binding_t){FT_ACT_KBD, KEYBOARD_MODIFIER_LEFTALT | KEYBOARD_MODIFIER_LEFTGUI, 0, 1, 0, 0};

    /* Navigation (hold while pressed) */
    s_map[FT_BTN_UP]           = (ft_binding_t){FT_ACT_KBD, 0, HID_KEY_ARROW_UP,    1, 0, 0};
    s_map[FT_BTN_DOWN]         = (ft_binding_t){FT_ACT_KBD, 0, HID_KEY_ARROW_DOWN,  1, 0, 0};
    s_map[FT_BTN_LEFT]         = (ft_binding_t){FT_ACT_KBD, 0, HID_KEY_ARROW_LEFT,  1, 0, 0};
    s_map[FT_BTN_RIGHT]        = (ft_binding_t){FT_ACT_KBD, 0, HID_KEY_ARROW_RIGHT, 1, 0, 0};
    s_map[FT_BTN_SELECT]       = (ft_binding_t){FT_ACT_KBD, 0, HID_KEY_ENTER,       1, 0, 0};
    s_map[FT_BTN_BACK]         = (ft_binding_t){FT_ACT_KBD, 0, HID_KEY_BACKSPACE,   1, 0, 0};

    /* Media (USB HID Consumer Control) */
    s_map[FT_BTN_PLAY_PAUSE]   = (ft_binding_t){FT_ACT_CONSUMER, 0, 0x00CD, 0, 0, 0};
    s_map[FT_BTN_MUTE]         = (ft_binding_t){FT_ACT_CONSUMER, 0, 0x00E2, 0, 0, 0};
    s_map[FT_BTN_VOL_UP]       = (ft_binding_t){FT_ACT_CONSUMER, 0, 0x00E9, 0, 0, 0};
    s_map[FT_BTN_VOL_DOWN]     = (ft_binding_t){FT_ACT_CONSUMER, 0, 0x00EA, 0, 0, 0};

    /* Shortcuts */
    s_map[FT_BTN_REWIND]       = (ft_binding_t){FT_ACT_KBD, KEYBOARD_MODIFIER_LEFTCTRL, HID_KEY_Z, 0, 0, 0};
    s_map[FT_BTN_FAST_FORWARD] = (ft_binding_t){FT_ACT_KBD, KEYBOARD_MODIFIER_LEFTCTRL, HID_KEY_Y, 0, 0, 0};
    s_map[FT_BTN_TV_GUIDE]     = (ft_binding_t){FT_ACT_KBD, KEYBOARD_MODIFIER_LEFTALT,  HID_KEY_TAB, 0, 0, 0};
    s_map[FT_BTN_HOME]         = (ft_binding_t){FT_ACT_KBD_SEQ, KEYBOARD_MODIFIER_LEFTCTRL, HID_KEY_A, 0, KEYBOARD_MODIFIER_LEFTCTRL, HID_KEY_C};
    s_map[FT_BTN_MENU]         = (ft_binding_t){FT_ACT_KBD, 0, HID_KEY_APPLICATION, 0, 0, 0};

    /* App buttons */
    s_map[FT_BTN_APP_PRIME]    = (ft_binding_t){FT_ACT_KBD, KEYBOARD_MODIFIER_LEFTCTRL, HID_KEY_C, 0, 0, 0};
    s_map[FT_BTN_APP_NETFLIX]  = (ft_binding_t){FT_ACT_KBD, KEYBOARD_MODIFIER_LEFTCTRL, HID_KEY_A, 0, 0, 0};
    s_map[FT_BTN_APP_DISNEY]   = (ft_binding_t){FT_ACT_KBD, KEYBOARD_MODIFIER_LEFTCTRL, HID_KEY_V, 0, 0, 0};
    s_map[FT_BTN_APP_PEACOCK]  = (ft_binding_t){FT_ACT_KBD, 0, HID_KEY_ESCAPE, 0, 0, 0};

    /* Dedicated onn. Google TV buttons (disabled until remapped) */
    s_map[FT_BTN_POWER]        = (ft_binding_t){FT_ACT_NONE, 0, 0, 0, 0, 0};
    s_map[FT_BTN_INPUT]        = (ft_binding_t){FT_ACT_NONE, 0, 0, 0, 0, 0};
    s_map[FT_BTN_PROFILE]      = (ft_binding_t){FT_ACT_NONE, 0, 0, 0, 0, 0};
}

void keymap_init(void) {
    load_defaults();

    nvs_handle_t h = 0;
    if (nvs_open(KEYMAP_NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        ESP_LOGI(TAG, "No saved keymap in NVS; using factory defaults");
        return;
    }

    ft_keymap_blob_t blob;
    size_t sz = sizeof(blob);
    esp_err_t err = nvs_get_blob(h, KEYMAP_NVS_KEY, &blob, &sz);
    nvs_close(h);

    if (err == ESP_OK && sz == sizeof(blob) &&
        blob.magic == KEYMAP_MAGIC && blob.version == KEYMAP_VERSION) {
        memcpy(s_map, blob.entries, sizeof(s_map));
        ESP_LOGI(TAG, "Loaded saved keymap from NVS (%d buttons)", FT_BTN_COUNT);
    } else if (err == ESP_OK && sz == sizeof(ft_keymap_blob_v1_t) &&
               blob.magic == KEYMAP_MAGIC && blob.version == 1) {
        memcpy(s_map, blob.entries, sizeof(ft_binding_t) * KEYMAP_V1_COUNT);
        ESP_LOGI(TAG, "Migrated v1 keymap (%d -> %d buttons)", KEYMAP_V1_COUNT, FT_BTN_COUNT);
    } else {
        ESP_LOGI(TAG, "NVS keymap missing/outdated; using factory defaults");
    }
}

bool keymap_save(void) {
    nvs_handle_t h = 0;
    if (nvs_open(KEYMAP_NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to open NVS namespace for write");
        return false;
    }

    ft_keymap_blob_t blob;
    blob.magic = KEYMAP_MAGIC;
    blob.version = KEYMAP_VERSION;
    memcpy(blob.entries, s_map, sizeof(s_map));

    esp_err_t err = nvs_set_blob(h, KEYMAP_NVS_KEY, &blob, sizeof(blob));
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);

    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Saved keymap to NVS flash");
        return true;
    }
    ESP_LOGE(TAG, "Failed to save keymap to NVS (err=0x%x)", err);
    return false;
}

void keymap_reset_defaults(void) {
    load_defaults();
    keymap_save();
}

const ft_binding_t *keymap_get(ft_button_id_t btn) {
    if (btn < 0 || btn >= FT_BTN_COUNT) {
        return NULL;
    }
    return &s_map[btn];
}

void keymap_set(ft_button_id_t btn, const ft_binding_t *binding) {
    if (btn < 0 || btn >= FT_BTN_COUNT || !binding) {
        return;
    }
    s_map[btn] = *binding;
}

const char *keymap_button_name(ft_button_id_t btn) {
    if (btn < 0 || btn >= FT_BTN_COUNT) {
        return "UNKNOWN";
    }
    return s_btn_names[btn];
}

ft_button_id_t keymap_button_from_name(const char *name) {
    if (!name) {
        return FT_BTN_NONE;
    }
    for (int i = 0; i < FT_BTN_COUNT; i++) {
        if (strcmp(s_btn_names[i], name) == 0) {
            return (ft_button_id_t)i;
        }
    }
    return FT_BTN_NONE;
}
