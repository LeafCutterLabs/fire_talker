#include "app_state.h"

#include <string.h>
#include "esp_log.h"
#include "esp_opus_dec.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#include "freertos/queue.h"
#include "freertos/task.h"

static const char *TAG = "opus_bridge";

/* 16 kHz mono 16-bit PCM = 32 bytes/ms; 16 KB ring holds ~500 ms */
#define PCM_RING_SIZE       16384
#define MAX_PCM_FRAME_BYTES 4096
#define OPUS_QUEUE_LEN      32
#define OPUS_MAX_PKT_BYTES  128

typedef struct {
    uint16_t len;
    uint8_t data[OPUS_MAX_PKT_BYTES];
} opus_pkt_t;

static uint8_t s_ring[PCM_RING_SIZE];
static volatile size_t s_head = 0;
static volatile size_t s_tail = 0;
static portMUX_TYPE s_ring_mux = portMUX_INITIALIZER_UNLOCKED;

static esp_audio_dec_handle_t s_opus_dec = NULL;
static uint8_t s_pcm_scratch[MAX_PCM_FRAME_BYTES];
static QueueHandle_t s_opus_q = NULL;
static volatile bool s_need_reset = false;

static uint32_t s_rx_frames = 0;
static uint32_t s_ok_frames = 0;
static uint32_t s_err_frames = 0;

static void ring_push(const uint8_t *data, size_t len) {
    portENTER_CRITICAL(&s_ring_mux);
    for (size_t i = 0; i < len; i++) {
        size_t next = (s_head + 1) % PCM_RING_SIZE;
        if (next == s_tail) {
            s_tail = (s_tail + 1) % PCM_RING_SIZE;
        }
        s_ring[s_head] = data[i];
        s_head = next;
    }
    portEXIT_CRITICAL(&s_ring_mux);
}

size_t opus_bridge_read_pcm(uint8_t *out_buf, size_t max_bytes) {
    size_t count = 0;
    portENTER_CRITICAL(&s_ring_mux);
    while (count < max_bytes && s_tail != s_head) {
        out_buf[count++] = s_ring[s_tail];
        s_tail = (s_tail + 1) % PCM_RING_SIZE;
    }
    portEXIT_CRITICAL(&s_ring_mux);
    return count;
}

static void opus_decode_task(void *arg) {
    (void)arg;
    opus_pkt_t pkt;

    while (1) {
        if (xQueueReceive(s_opus_q, &pkt, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (s_need_reset) {
            s_need_reset = false;
            s_rx_frames = 0;
            s_ok_frames = 0;
            s_err_frames = 0;
            if (s_opus_dec) {
                esp_opus_dec_reset(s_opus_dec);
            }
        }
        if (!s_opus_dec || pkt.len == 0) {
            continue;
        }

        s_rx_frames++;
        esp_audio_dec_in_raw_t raw = {
            .buffer = pkt.data,
            .len = pkt.len,
        };
        esp_audio_dec_out_frame_t out = {
            .buffer = s_pcm_scratch,
            .len = sizeof(s_pcm_scratch),
            .decoded_size = 0,
        };
        esp_audio_dec_info_t dec_info = {0};
        esp_audio_err_t err = esp_opus_dec_decode(s_opus_dec, &raw, &out, &dec_info);
        if (err == ESP_AUDIO_ERR_OK && out.decoded_size > 0) {
            s_ok_frames++;
            ring_push(s_pcm_scratch, out.decoded_size);
            if (s_ok_frames == 1 || (s_ok_frames % 10) == 0) {
                amoled_ui_set_opus_frames(s_ok_frames);
            }
            if (s_ok_frames == 1 || (s_ok_frames % 50) == 0) {
                ESP_LOGI(TAG, "Opus ok=%lu len=%u -> pcm=%lu B",
                         (unsigned long)s_ok_frames, (unsigned)pkt.len, (unsigned long)out.decoded_size);
                amoled_ui_log("OPUS OK %lu (%luB)", (unsigned long)s_ok_frames, (unsigned long)out.decoded_size);
            }
        } else {
            s_err_frames++;
            if (s_err_frames <= 3) {
                ESP_LOGW(TAG, "Opus decode err=%d frame=%lu len=%u hdr=%02x %02x",
                         err, (unsigned long)s_rx_frames, (unsigned)pkt.len,
                         pkt.data[0], pkt.len > 1 ? pkt.data[1] : 0);
                amoled_ui_log("OPUS ERR %d LEN=%u", err, (unsigned)pkt.len);
            }
        }
    }
}

void opus_bridge_init(void) {
    esp_opus_dec_cfg_t cfg = ESP_OPUS_DEC_CONFIG_DEFAULT();
    cfg.sample_rate = 16000;
    cfg.channel = 1;
    cfg.frame_duration = ESP_OPUS_DEC_FRAME_DURATION_INVALID;
    cfg.self_delimited = false;
    cfg.enable_plc = false;

    esp_audio_err_t err = esp_opus_dec_open(&cfg, sizeof(cfg), &s_opus_dec);
    if (err != ESP_AUDIO_ERR_OK) {
        ESP_LOGE(TAG, "esp_opus_dec_open failed: %d", err);
        s_opus_dec = NULL;
    } else {
        ESP_LOGI(TAG, "Opus decoder initialized (16 kHz mono)");
    }

    s_opus_q = xQueueCreate(OPUS_QUEUE_LEN, sizeof(opus_pkt_t));
    /* Dedicated 24 KB stack on Core 1 so Opus CELT never overflows NimBLE host stack */
    xTaskCreatePinnedToCore(opus_decode_task, "opus_dec", 24576, NULL, 5, NULL, 1);
}

void opus_bridge_reset(void) {
    portENTER_CRITICAL(&s_ring_mux);
    s_head = 0;
    s_tail = 0;
    portEXIT_CRITICAL(&s_ring_mux);
    if (s_opus_q) {
        xQueueReset(s_opus_q);
    }
    s_need_reset = true;
}

void opus_bridge_feed_opus(const uint8_t *opus_data, size_t opus_len) {
    if (!s_opus_q || !opus_data || opus_len == 0 || opus_len > OPUS_MAX_PKT_BYTES) {
        return;
    }
    opus_pkt_t pkt;
    pkt.len = (uint16_t)opus_len;
    memcpy(pkt.data, opus_data, opus_len);
    xQueueSend(s_opus_q, &pkt, 0);
}
