/* Minimal QSPI RM67162 240x536 AMOLED status & live log display for LILYGO T-Display-S3 AMOLED */

#include "app_state.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#include "freertos/task.h"

static const char *TAG = "amoled";

/* Verified LILYGO T-Display-S3 AMOLED Touch (H681) pins */
#define PIN_LCD_PWR_EN 38
#define PIN_LCD_CS     6
#define PIN_LCD_SCLK   47
#define PIN_LCD_D0     18
#define PIN_LCD_D1     7
#define PIN_LCD_D2     48
#define PIN_LCD_D3     5
#define PIN_LCD_RST    17

#define LCD_W 240
#define LCD_H 536

/* RGB565 colors (byte-swapped for RM67162 big-endian wire order) */
static inline uint16_t rgb565_be(uint8_t r, uint8_t g, uint8_t b) {
    uint16_t c = (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
    return (uint16_t)((c >> 8) | (c << 8));
}

/* Compact 5x7 uppercase/ASCII bitmap font (ASCII 32..95) */
static const uint8_t FONT5X7[64][5] = {
    {0x00,0x00,0x00,0x00,0x00}, /*   */
    {0x00,0x00,0x5F,0x00,0x00}, /* ! */
    {0x00,0x07,0x00,0x07,0x00}, /* " */
    {0x14,0x7F,0x14,0x7F,0x14}, /* # */
    {0x24,0x2A,0x7F,0x2A,0x12}, /* $ */
    {0x23,0x13,0x08,0x64,0x62}, /* % */
    {0x36,0x49,0x55,0x22,0x50}, /* & */
    {0x00,0x05,0x03,0x00,0x00}, /* ' */
    {0x00,0x1C,0x22,0x41,0x00}, /* ( */
    {0x00,0x41,0x22,0x1C,0x00}, /* ) */
    {0x14,0x08,0x3E,0x08,0x14}, /* * */
    {0x08,0x08,0x3E,0x08,0x08}, /* + */
    {0x00,0x50,0x30,0x00,0x00}, /* , */
    {0x08,0x08,0x08,0x08,0x08}, /* - */
    {0x00,0x60,0x60,0x00,0x00}, /* . */
    {0x20,0x10,0x08,0x04,0x02}, /* / */
    {0x3E,0x51,0x49,0x45,0x3E}, /* 0 */
    {0x00,0x42,0x7F,0x40,0x00}, /* 1 */
    {0x42,0x61,0x51,0x49,0x46}, /* 2 */
    {0x21,0x41,0x45,0x4B,0x31}, /* 3 */
    {0x18,0x14,0x12,0x7F,0x10}, /* 4 */
    {0x27,0x45,0x45,0x45,0x39}, /* 5 */
    {0x3C,0x4A,0x49,0x49,0x30}, /* 6 */
    {0x01,0x71,0x09,0x05,0x03}, /* 7 */
    {0x36,0x49,0x49,0x49,0x36}, /* 8 */
    {0x06,0x49,0x49,0x29,0x1E}, /* 9 */
    {0x00,0x36,0x36,0x00,0x00}, /* : */
    {0x00,0x56,0x36,0x00,0x00}, /* ; */
    {0x08,0x14,0x22,0x41,0x00}, /* < */
    {0x14,0x14,0x14,0x14,0x14}, /* = */
    {0x00,0x41,0x22,0x14,0x08}, /* > */
    {0x02,0x01,0x51,0x09,0x06}, /* ? */
    {0x32,0x49,0x79,0x41,0x3E}, /* @ */
    {0x7E,0x11,0x11,0x11,0x7E}, /* A */
    {0x7F,0x49,0x49,0x49,0x36}, /* B */
    {0x3E,0x41,0x41,0x41,0x22}, /* C */
    {0x7F,0x41,0x41,0x22,0x1C}, /* D */
    {0x7F,0x49,0x49,0x49,0x41}, /* E */
    {0x7F,0x09,0x09,0x09,0x01}, /* F */
    {0x3E,0x41,0x49,0x49,0x7A}, /* G */
    {0x7F,0x08,0x08,0x08,0x7F}, /* H */
    {0x00,0x41,0x7F,0x41,0x00}, /* I */
    {0x20,0x40,0x41,0x3F,0x01}, /* J */
    {0x7F,0x08,0x14,0x22,0x41}, /* K */
    {0x7F,0x40,0x40,0x40,0x40}, /* L */
    {0x7F,0x02,0x0C,0x02,0x7F}, /* M */
    {0x7F,0x04,0x08,0x10,0x7F}, /* N */
    {0x3E,0x41,0x41,0x41,0x3E}, /* O */
    {0x7F,0x09,0x09,0x09,0x06}, /* P */
    {0x3E,0x41,0x51,0x21,0x5E}, /* Q */
    {0x7F,0x09,0x19,0x29,0x46}, /* R */
    {0x46,0x49,0x49,0x49,0x31}, /* S */
    {0x01,0x01,0x7F,0x01,0x01}, /* T */
    {0x3F,0x40,0x40,0x40,0x3F}, /* U */
    {0x1F,0x20,0x40,0x20,0x1F}, /* V */
    {0x3F,0x40,0x38,0x40,0x3F}, /* W */
    {0x63,0x14,0x08,0x14,0x63}, /* X */
    {0x07,0x08,0x70,0x08,0x07}, /* Y */
    {0x61,0x51,0x49,0x45,0x43}, /* Z */
    {0x00,0x7F,0x41,0x41,0x00}, /* [ */
    {0x02,0x04,0x08,0x10,0x20}, /* \ */
    {0x00,0x41,0x41,0x7F,0x00}, /* ] */
    {0x04,0x02,0x01,0x02,0x04}, /* ^ */
    {0x40,0x40,0x40,0x40,0x40}, /* _ */
};

static spi_device_handle_t s_spi = NULL;
static uint16_t *s_fb = NULL; /* 240 * 536 * 2 = 257 KB */

#define LOG_LINES 14
#define LOG_COLS  28
static portMUX_TYPE s_ui_mux = portMUX_INITIALIZER_UNLOCKED;
static app_led_state_t s_state = APP_LED_SCANNING;
static char s_last_btn[24] = "NONE";
static uint32_t s_opus_frames = 0;
static char s_logs[LOG_LINES][LOG_COLS];
static int s_log_count = 0;
static volatile bool s_dirty = true;

static void lcd_send_cmd(uint8_t cmd, const uint8_t *data, size_t len) {
    spi_transaction_ext_t t = {0};
    t.base.flags = SPI_TRANS_VARIABLE_CMD | SPI_TRANS_VARIABLE_ADDR;
    t.command_bits = 8;
    t.address_bits = 24;
    t.base.cmd = 0x02;
    t.base.addr = ((uint32_t)cmd) << 8;
    t.base.length = len * 8;
    t.base.tx_buffer = data;
    spi_device_polling_transmit(s_spi, (spi_transaction_t *)&t);
}

static void lcd_flush(void) {
    if (!s_spi || !s_fb) return;

    uint8_t caset[4] = {0, 0, (LCD_W - 1) >> 8, (LCD_W - 1) & 0xFF};
    uint8_t raset[4] = {0, 0, (LCD_H - 1) >> 8, (LCD_H - 1) & 0xFF};
    lcd_send_cmd(0x2A, caset, 4);
    lcd_send_cmd(0x2B, raset, 4);

    /* Stream framebuffer in chunks over QSPI (0x32 0x00 0x2C 0x00 then 4-bit data) */
    const size_t total_bytes = LCD_W * LCD_H * 2;
    const size_t chunk_bytes = 32768;
    gpio_set_level(PIN_LCD_CS, 0);

    for (size_t offset = 0; offset < total_bytes; offset += chunk_bytes) {
        size_t n = total_bytes - offset;
        if (n > chunk_bytes) n = chunk_bytes;
        spi_transaction_ext_t t = {0};
        t.base.flags = SPI_TRANS_MODE_QIO | SPI_TRANS_VARIABLE_CMD | SPI_TRANS_VARIABLE_ADDR;
        if (offset == 0) {
            t.command_bits = 8;
            t.address_bits = 24;
            t.base.cmd = 0x32;
            t.base.addr = 0x002C00;
        } else {
            t.command_bits = 0;
            t.address_bits = 0;
        }
        t.base.length = n * 8;
        t.base.tx_buffer = ((const uint8_t *)s_fb) + offset;
        spi_device_polling_transmit(s_spi, (spi_transaction_t *)&t);
    }

    gpio_set_level(PIN_LCD_CS, 1);
}

static void fb_fill_rect(int x, int y, int w, int h, uint16_t color) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > LCD_W) w = LCD_W - x;
    if (y + h > LCD_H) h = LCD_H - y;
    for (int yy = y; yy < y + h; yy++) {
        uint16_t *row = s_fb + yy * LCD_W + x;
        for (int xx = 0; xx < w; xx++) row[xx] = color;
    }
}

static void fb_draw_char(int x, int y, char c, uint16_t color, int scale) {
    if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    if (c < 32 || c > 95) c = '?';
    const uint8_t *glyph = FONT5X7[c - 32];
    for (int col = 0; col < 5; col++) {
        uint8_t bits = glyph[col];
        for (int row = 0; row < 7; row++) {
            if (bits & (1 << row)) {
                fb_fill_rect(x + col * scale, y + row * scale, scale, scale, color);
            }
        }
    }
}

static void fb_draw_text(int x, int y, const char *s, uint16_t color, int scale) {
    while (*s && x + 6 * scale <= LCD_W) {
        fb_draw_char(x, y, *s++, color, scale);
        x += 6 * scale;
    }
}

static void render_ui(void) {
    app_led_state_t st;
    char btn[24];
    uint32_t frames;
    char logs[LOG_LINES][LOG_COLS];
    int lcount;

    portENTER_CRITICAL(&s_ui_mux);
    st = s_state;
    memcpy(btn, s_last_btn, sizeof(btn));
    frames = s_opus_frames;
    memcpy(logs, s_logs, sizeof(logs));
    lcount = s_log_count;
    s_dirty = false;
    portEXIT_CRITICAL(&s_ui_mux);

    uint16_t c_bg     = rgb565_be(12, 14, 20);
    uint16_t c_card   = rgb565_be(24, 28, 38);
    uint16_t c_cyan   = rgb565_be(56, 189, 248);
    uint16_t c_white  = rgb565_be(240, 244, 250);
    uint16_t c_muted  = rgb565_be(140, 152, 175);
    uint16_t c_banner = rgb565_be(30, 64, 175);
    const char *st_title = "SCANNING...";
    const char *st_sub   = "HOLD HOME 10S TO PAIR";

    if (st == APP_LED_CONNECTED) {
        c_banner = rgb565_be(16, 140, 95);
        st_title = "CONNECTED";
        st_sub   = "FIRE REMOTE READY";
    } else if (st == APP_LED_MIC_LIVE) {
        c_banner = rgb565_be(210, 35, 45);
        st_title = "MIC LIVE";
        st_sub   = "STREAMING 16KHZ USB";
    } else if (st == APP_LED_MIC_LATCHED) {
        c_banner = rgb565_be(190, 24, 93);
        st_title = "MIC LATCHED";
        st_sub   = "HANDS-FREE 16KHZ LIVE";
    } else if (st == APP_LED_ERROR) {
        c_banner = rgb565_be(180, 90, 20);
        st_title = "ERROR";
        st_sub   = "CHECK REMOTE / USB";
    }

    fb_fill_rect(0, 0, LCD_W, LCD_H, c_bg);

    /* Title */
    fb_draw_text(14, 14, "FIRETALKER", c_cyan, 3);
    fb_draw_text(14, 42, "USB MIC + HID BRIDGE", c_muted, 1);

    /* Status banner */
    fb_fill_rect(12, 62, LCD_W - 24, 68, c_banner);
    fb_draw_text(22, 74, st_title, c_white, 3);
    fb_draw_text(22, 108, st_sub, c_white, 1);

    /* Stats card */
    fb_fill_rect(12, 144, LCD_W - 24, 72, c_card);
    char line1[32], line2[32];
    snprintf(line1, sizeof(line1), "BTN: %.16s", btn);
    snprintf(line2, sizeof(line2), "OPUS: %lu FRM", (unsigned long)frames);
    fb_draw_text(22, 156, line1, c_white, 2);
    fb_draw_text(22, 184, line2, c_cyan, 2);

    /* Log console */
    fb_fill_rect(12, 230, LCD_W - 24, 294, c_card);
    fb_draw_text(20, 240, "LIVE LOG", c_muted, 1);
    fb_fill_rect(20, 252, LCD_W - 40, 1, c_muted);

    int y = 262;
    for (int i = 0; i < lcount && i < LOG_LINES; i++) {
        fb_draw_text(20, y, logs[i], c_white, 1);
        y += 18;
    }

    lcd_flush();
}

static void amoled_task(void *arg) {
    (void)arg;
    while (1) {
        if (s_dirty) {
            render_ui();
        }
        vTaskDelay(pdMS_TO_TICKS(60));
    }
}

void amoled_ui_log(const char *fmt, ...) {
    char msg[LOG_COLS];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    portENTER_CRITICAL(&s_ui_mux);
    if (s_log_count < LOG_LINES) {
        memcpy(s_logs[s_log_count++], msg, LOG_COLS);
    } else {
        memmove(s_logs[0], s_logs[1], sizeof(s_logs[0]) * (LOG_LINES - 1));
        memcpy(s_logs[LOG_LINES - 1], msg, LOG_COLS);
    }
    s_dirty = true;
    portEXIT_CRITICAL(&s_ui_mux);
}

void amoled_ui_set_state(app_led_state_t state) {
    portENTER_CRITICAL(&s_ui_mux);
    if (s_state != state) {
        s_state = state;
        s_dirty = true;
    }
    portEXIT_CRITICAL(&s_ui_mux);
}

void amoled_ui_set_button(const char *btn_name) {
    portENTER_CRITICAL(&s_ui_mux);
    snprintf(s_last_btn, sizeof(s_last_btn), "%s", btn_name ? btn_name : "NONE");
    s_dirty = true;
    portEXIT_CRITICAL(&s_ui_mux);
}

void amoled_ui_set_opus_frames(uint32_t frames) {
    portENTER_CRITICAL(&s_ui_mux);
    if (s_opus_frames != frames) {
        s_opus_frames = frames;
        s_dirty = true;
    }
    portEXIT_CRITICAL(&s_ui_mux);
}

void amoled_ui_init(void) {
    /* Power on AMOLED (GPIO38 HIGH) and reset (GPIO17) */
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << PIN_LCD_PWR_EN) | (1ULL << PIN_LCD_RST) | (1ULL << PIN_LCD_CS),
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&io);
    gpio_set_level(PIN_LCD_PWR_EN, 1);
    gpio_set_level(PIN_LCD_CS, 1);
    gpio_set_level(PIN_LCD_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(50));
    gpio_set_level(PIN_LCD_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(120));

    spi_bus_config_t buscfg = {
        .data0_io_num = PIN_LCD_D0,
        .data1_io_num = PIN_LCD_D1,
        .sclk_io_num  = PIN_LCD_SCLK,
        .data2_io_num = PIN_LCD_D2,
        .data3_io_num = PIN_LCD_D3,
        .max_transfer_sz = 32768 + 16,
        .flags = SPICOMMON_BUSFLAG_MASTER | SPICOMMON_BUSFLAG_QUAD,
    };
    if (spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO) != ESP_OK) {
        ESP_LOGE(TAG, "SPI2 init failed");
        return;
    }

    spi_device_interface_config_t devcfg = {
        .clock_speed_hz = 40 * 1000 * 1000,
        .mode = 0,
        .spics_io_num = -1, /* manual CS for multi-chunk QSPI */
        .queue_size = 1,
        .flags = SPI_DEVICE_HALFDUPLEX,
    };
    if (spi_bus_add_device(SPI2_HOST, &devcfg, &s_spi) != ESP_OK) {
        ESP_LOGE(TAG, "SPI2 add device failed");
        return;
    }

    /* RM67162 init sequence */
    gpio_set_level(PIN_LCD_CS, 0);
    lcd_send_cmd(0x11, NULL, 0); /* Sleep Out */
    gpio_set_level(PIN_LCD_CS, 1);
    vTaskDelay(pdMS_TO_TICKS(120));

    uint8_t colmod = 0x55; /* 16-bit RGB565 */
    uint8_t ctrl   = 0x20;
    uint8_t bright = 0xC8;
    gpio_set_level(PIN_LCD_CS, 0); lcd_send_cmd(0x3A, &colmod, 1); gpio_set_level(PIN_LCD_CS, 1);
    gpio_set_level(PIN_LCD_CS, 0); lcd_send_cmd(0x53, &ctrl, 1);   gpio_set_level(PIN_LCD_CS, 1);
    gpio_set_level(PIN_LCD_CS, 0); lcd_send_cmd(0x51, &bright, 1); gpio_set_level(PIN_LCD_CS, 1);
    gpio_set_level(PIN_LCD_CS, 0); lcd_send_cmd(0x29, NULL, 0);    gpio_set_level(PIN_LCD_CS, 1);

    /* Allocate framebuffer in PSRAM (fallback to internal RAM) */
    s_fb = heap_caps_malloc(LCD_W * LCD_H * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_fb) {
        s_fb = heap_caps_malloc(LCD_W * LCD_H * 2, MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
    }
    if (!s_fb) {
        ESP_LOGE(TAG, "Framebuffer alloc failed");
        return;
    }

    amoled_ui_log("BOOT OK");
    xTaskCreatePinnedToCore(amoled_task, "amoled_ui", 4096, NULL, 1, NULL, 0);
    ESP_LOGI(TAG, "RM67162 AMOLED 240x536 UI ready");
}
