#include "app_state.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "led_strip.h"
#include "nvs_flash.h"

static const char *TAG = "main";

/* On LILYGO T-Display-S3 AMOLED Touch, GPIO21 is CST816 Touch IRQ (no WS2812 LED).
 * Define BOARD_S3_ZERO to enable WS2812 status LED on GPIO21. */
#define BOOT_GPIO 0

#ifdef BOARD_S3_ZERO
#define LED_GPIO  21
static led_strip_handle_t s_led = NULL;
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
            if (hold_ticks == 20) { /* ~2 seconds */
                ble_fire_remote_clear_bonds_and_scan();
            }
        } else {
            hold_ticks = 0;
        }

#ifdef BOARD_S3_ZERO
        if (s_led) {
            uint8_t r = 0, g = 0, b = 0;
            switch (s_led_state) {
                case APP_LED_SCANNING:
                    b = (phase % 2 == 0) ? 24 : 4;
                    break;
                case APP_LED_CONNECTED:
                    g = 12;
                    break;
                case APP_LED_MIC_LIVE:
                    r = 48;
                    break;
                case APP_LED_ERROR:
                    r = 32;
                    b = 16;
                    break;
            }
            led_strip_set_pixel(s_led, 0, r, g, b);
            led_strip_refresh(s_led);
        }
        phase++;
#endif
        vTaskDelay(pdMS_TO_TICKS(100));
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
    /* Configure onboard WS2812 RGB LED (GPIO21) */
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

    amoled_ui_init();
    opus_bridge_init();
    usb_device_init();
    ble_fire_remote_init();

    xTaskCreate(led_and_button_task, "led_btn", 3072, NULL, 2, NULL);
    ESP_LOGI(TAG, "FireTalker ESP32-S3 bridge booted!");
}
