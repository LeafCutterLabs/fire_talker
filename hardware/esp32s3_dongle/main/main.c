#include "app_state.h"

#include <stdarg.h>
#include <string.h>
#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "led_strip.h"
#include "nvs_flash.h"

static const char *TAG = "main";

/* BOOT button (GPIO0) on both LILYGO T-Display-S3 AMOLED and Waveshare ESP32-S3-Zero.
 * On Waveshare ESP32-S3-Zero, GPIO21 drives the onboard WS2812 RGB LED. */
#define BOOT_GPIO 0

#ifdef BOARD_S3_ZERO
#define LED_GPIO  21
static led_strip_handle_t s_led = NULL;
static volatile int s_flash_ticks = 0;
static volatile uint8_t s_flash_r = 0, s_flash_g = 0, s_flash_b = 0;

static void trigger_led_flash(uint8_t r, uint8_t g, uint8_t b, int ticks) {
    s_flash_r = r;
    s_flash_g = g;
    s_flash_b = b;
    s_flash_ticks = ticks;
}

/* Lightweight LED-backed replacements for AMOLED UI hooks on ESP32-S3-Zero */
void amoled_ui_init(void) {}
void amoled_ui_set_state(app_led_state_t state) { (void)state; }
void amoled_ui_set_opus_frames(uint32_t frames) { (void)frames; }
void amoled_ui_set_button(const char *btn_name) {
    if (btn_name && strcmp(btn_name, "VOICE") != 0) {
        /* Quick cyan flash (~150 ms) on button press */
        trigger_led_flash(0, 28, 36, 3);
    }
}
void amoled_ui_log(const char *fmt, ...) {
    if (fmt && (strstr(fmt, "KEYMAP SAVED") || strstr(fmt, "KEYMAP RESET"))) {
        /* Brief white flash (~300 ms) when keymap is saved/reset via WebSerial */
        trigger_led_flash(32, 32, 32, 6);
    }
}
#endif

static volatile app_led_state_t s_led_state = APP_LED_SCANNING;

void app_set_led_state(app_led_state_t state) {
    s_led_state = state;
    amoled_ui_set_state(state);
}

static void led_and_button_task(void *arg) {
    (void)arg;
    int hold_ticks = 0;
#ifdef BOARD_S3_ZERO
    int phase = 0;
#endif

    while (1) {
        if (gpio_get_level(BOOT_GPIO) == 0) {
            hold_ticks++;
            if (hold_ticks == 40) { /* ~2 seconds at 50 ms tick */
#ifdef BOARD_S3_ZERO
                trigger_led_flash(36, 0, 36, 12); /* Purple flash on bond clear */
#endif
                ble_fire_remote_clear_bonds_and_scan();
            }
        } else {
            hold_ticks = 0;
        }

#ifdef BOARD_S3_ZERO
        if (s_led) {
            uint8_t r = 0, g = 0, b = 0;
            if (s_flash_ticks > 0) {
                r = s_flash_r;
                g = s_flash_g;
                b = s_flash_b;
                s_flash_ticks--;
            } else {
                switch (s_led_state) {
                    case APP_LED_SCANNING: {
                        /* Smooth breathing blue while searching for remote */
                        int step = phase % 24;
                        int level = (step < 12) ? step : (24 - step);
                        b = (uint8_t)(4 + level * 3);
                        break;
                    }
                    case APP_LED_CONNECTED:
                        /* Solid dim green when connected & ready */
                        g = 16;
                        break;
                    case APP_LED_MIC_LIVE:
                        /* Bright red during active push-to-talk recording */
                        r = 56;
                        break;
                    case APP_LED_MIC_LATCHED: {
                        /* Pulsing red while hands-free mic is latched ON */
                        int step = phase % 16;
                        int level = (step < 8) ? step : (16 - step);
                        r = (uint8_t)(10 + level * 6);
                        break;
                    }
                    case APP_LED_ERROR:
                        /* Purple on error */
                        r = 32;
                        b = 32;
                        break;
                }
            }
            led_strip_set_pixel(s_led, 0, r, g, b);
            led_strip_refresh(s_led);
        }
        phase++;
#endif
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

void app_main(void) {
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    /* Configure BOOT button (GPIO0) */
    gpio_config_t btn_cfg = {
        .pin_bit_mask = 1ULL << BOOT_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&btn_cfg);

#ifdef BOARD_S3_ZERO
    /* Configure onboard WS2812 RGB LED (GPIO21 on Waveshare ESP32-S3-Zero) */
    led_strip_config_t strip_cfg = {
        .strip_gpio_num = LED_GPIO,
        .max_leds = 1,
        .led_pixel_format = LED_PIXEL_FORMAT_GRB,
        .led_model = LED_MODEL_WS2812,
    };
    led_strip_rmt_config_t rmt_cfg = {
        .resolution_hz = 10 * 1000 * 1000,
    };
    if (led_strip_new_rmt_device(&strip_cfg, &rmt_cfg, &s_led) != ESP_OK) {
        ESP_LOGW(TAG, "RGB LED init failed (continuing without LED)");
        s_led = NULL;
    }
#endif

    keymap_init();
    amoled_ui_init();
    opus_bridge_init();
    usb_device_init();
    ble_fire_remote_init();

    xTaskCreate(led_and_button_task, "led_btn", 3072, NULL, 2, NULL);
#ifdef BOARD_S3_ZERO
    ESP_LOGI(TAG, "FireTalker ESP32-S3-Zero bridge booted!");
#else
    ESP_LOGI(TAG, "FireTalker ESP32-S3 AMOLED bridge booted!");
#endif
}
