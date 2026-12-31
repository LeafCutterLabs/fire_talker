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

/* IMA/DVI ADPCM state for Google ATVV remotes (onn. Google TV, Xiaomi, Chromecast, etc.) */
static const int8_t s_ima_index_table[16] = {
    -1, -1, -1, -1, 2, 4, 6, 8,
    -1, -1, -1, -1, 2, 4, 6, 8
};

static const int16_t s_ima_step_table[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17,
    19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
    50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
    130, 143, 157, 173, 190, 209, 230, 253, 279, 307,
    337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
    876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066,
    2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358,
    5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899,
    15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
};

static portMUX_TYPE s_adpcm_mux = portMUX_INITIALIZER_UNLOCKED;
static int32_t s_adpcm_pred = 0;
static int32_t s_adpcm_step_idx = 0;
static int32_t s_adpcm_prev_sample = 0;
static int s_adpcm_rate_hz = 16000;
static bool s_adpcm_have_prev = false;
static uint32_t s_adpcm_frames = 0;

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

static inline void push_sample_i16(int16_t s) {
    uint8_t b[2] = {(uint8_t)(s & 0xFF), (uint8_t)(((uint16_t)s >> 8) & 0xFF)};
    ring_push(b, 2);
}

static inline void adpcm_emit_sample(int16_t cur) {
    if (s_adpcm_rate_hz == 8000) {
        int16_t mid = s_adpcm_have_prev
            ? (int16_t)((s_adpcm_prev_sample + (int32_t)cur) >> 1)
            : cur;
        s_adpcm_prev_sample = cur;
        s_adpcm_have_prev = true;
        push_sample_i16(mid);
    }
    push_sample_i16(cur);
}

static inline int16_t adpcm_decode_nibble(uint8_t nibble) {
    int32_t step = s_ima_step_table[s_adpcm_step_idx];
    int32_t diff = step >> 3;
    if (nibble & 1) diff += step >> 2;
    if (nibble & 2) diff += step >> 1;
    if (nibble & 4) diff += step;
    if (nibble & 8) s_adpcm_pred -= diff;
    else            s_adpcm_pred += diff;
    if (s_adpcm_pred > 32767)  s_adpcm_pred = 32767;
    if (s_adpcm_pred < -32768) s_adpcm_pred = -32768;
    s_adpcm_step_idx += s_ima_index_table[nibble & 0x0F];
    if (s_adpcm_step_idx < 0)  s_adpcm_step_idx = 0;
    if (s_adpcm_step_idx > 88) s_adpcm_step_idx = 88;
    return (int16_t)s_adpcm_pred;
}

void opus_bridge_adpcm_reset(int sample_rate_hz) {
    portENTER_CRITICAL(&s_ring_mux);
    s_head = 0;
    s_tail = 0;
    portEXIT_CRITICAL(&s_ring_mux);

    portENTER_CRITICAL(&s_adpcm_mux);
    s_adpcm_pred = 0;
    s_adpcm_step_idx = 0;
    s_adpcm_prev_sample = 0;
    s_adpcm_have_prev = false;
    s_adpcm_rate_hz = (sample_rate_hz == 8000) ? 8000 : 16000;
    s_adpcm_frames = 0;
    portEXIT_CRITICAL(&s_adpcm_mux);
    ESP_LOGI(TAG, "ADPCM decoder reset (%d Hz -> 16 kHz USB)", s_adpcm_rate_hz);
}

void opus_bridge_adpcm_sync(int16_t pred, uint8_t step_idx) {
    portENTER_CRITICAL(&s_adpcm_mux);
    s_adpcm_pred = pred;
    s_adpcm_step_idx = (step_idx > 88) ? 88 : step_idx;
    portEXIT_CRITICAL(&s_adpcm_mux);
}

void opus_bridge_feed_adpcm_frame(const uint8_t *frame, size_t len, bool has_6byte_hdr) {
    if (!frame || len == 0) {
        return;
    }

    size_t offset = 0;
    portENTER_CRITICAL(&s_adpcm_mux);
    if (has_6byte_hdr) {
        if (len <= 6) {
            portEXIT_CRITICAL(&s_adpcm_mux);
            return;
        }
        /* ATVV 6-byte header: [seq_hi, seq_lo, 0x00, pred_hi, pred_lo, step_idx] */
        int16_t pred = (int16_t)(((uint16_t)frame[3] << 8) | frame[4]);
        uint8_t step_idx = (frame[5] > 88) ? 88 : frame[5];
        s_adpcm_pred = pred;
        s_adpcm_step_idx = step_idx;
        adpcm_emit_sample(pred);
        offset = 6;
    }

    /* Decode high nibble first, then low nibble */
    for (size_t i = offset; i < len; i++) {
        uint8_t b = frame[i];
        adpcm_emit_sample(adpcm_decode_nibble((uint8_t)((b >> 4) & 0x0F)));
        adpcm_emit_sample(adpcm_decode_nibble((uint8_t)(b & 0x0F)));
    }
    s_adpcm_frames++;
    uint32_t fcount = s_adpcm_frames;
    int rate = s_adpcm_rate_hz;
    portEXIT_CRITICAL(&s_adpcm_mux);

    if (fcount == 1 || (fcount % 10) == 0) {
        amoled_ui_set_opus_frames(fcount);
    }
    if (fcount == 1 || (fcount % 50) == 0) {
        ESP_LOGI(TAG, "ADPCM ok=%lu len=%u rate=%dHz hdr6=%d",
                 (unsigned long)fcount, (unsigned)len, rate, has_6byte_hdr ? 1 : 0);
        amoled_ui_log("ADPCM %lu %dHZ", (unsigned long)fcount, rate);
    }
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
