// e32_audio.cpp - one square-wave tone + one 8-bit sample channel, mixed, on the built-in DAC
// through I2S (same I2S setup as retro_bt setupI2SDAC; pin, channel, amp enable and rate from
// the profile). Started on first use, so apps without sound pay nothing.
#include "e32_internal.h"

#if E32_HAS_AUDIO
#include <Arduino.h>
#include <driver/i2s.h>

namespace {

constexpr int RATE = E32_AUDIO_RATE;
constexpr int CHUNK = 128;  // samples per i2s_write

portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
bool started = false;
// Shared with the audio task (guarded by mux)
uint32_t tone_inc = 0, tone_phase = 0;
int32_t tone_left = 0;  // samples left, -1 = until stopped
bool tone_on = false;
const uint8_t *pcm = nullptr;
uint32_t pcm_len = 0, pcm_pos = 0, pcm_step = 0;  // pos/step in 16.16 fixed point
uint8_t volume = 128;

void audio_task(void *) {
    static uint16_t buf[CHUNK * 2];
    for (;;) {
        portENTER_CRITICAL(&mux);
        const int vol = volume;
        for (int i = 0; i < CHUNK; i++) {
            int v = 0;
            if (tone_on) {
                v += (tone_phase & 0x80000000u) ? (vol >> 2) : -(vol >> 2);
                tone_phase += tone_inc;
                if (tone_left > 0 && --tone_left == 0) tone_on = false;
            }
            if (pcm) {
                const uint32_t idx = pcm_pos >> 16;
                if (idx >= pcm_len) pcm = nullptr;
                else {
                    v += ((int)pcm[idx] - 128) * vol / 255;
                    pcm_pos += pcm_step;
                }
            }
            v += 128;
            if (v < 0) v = 0;
            if (v > 255) v = 255;
            // Built-in DAC takes the high byte; each sample written twice as in retro_bt's APU.
            buf[2 * i] = buf[2 * i + 1] = (uint16_t)(v << 8);
        }
        portEXIT_CRITICAL(&mux);
        size_t written;
        i2s_write(I2S_NUM_0, buf, sizeof(buf), &written, portMAX_DELAY);
    }
}

void start() {
    if (started) return;
    started = true;
    i2s_config_t cfg = {};
    cfg.mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_TX | I2S_MODE_DAC_BUILT_IN);
    cfg.sample_rate = RATE;
    cfg.bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT;
    // DAC channel 2 (GPIO26) is the I2S left channel, channel 1 (GPIO25) the right one.
    cfg.channel_format = E32_AUDIO_DAC_CHANNEL == 2 ? I2S_CHANNEL_FMT_ONLY_LEFT : I2S_CHANNEL_FMT_ONLY_RIGHT;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
    cfg.communication_format = I2S_COMM_FORMAT_I2S_MSB;  // as retro_bt setupI2SDAC
#pragma GCC diagnostic pop
    cfg.intr_alloc_flags = 0;
    cfg.dma_buf_count = 4;
    cfg.dma_buf_len = CHUNK;
    cfg.use_apll = false;
    cfg.tx_desc_auto_clear = true;
    cfg.fixed_mclk = 0;
    if (i2s_driver_install(I2S_NUM_0, &cfg, 0, nullptr) != ESP_OK) {
        e32::logf_raw("[e32] audio: i2s_driver_install failed");
        return;
    }
    i2s_set_dac_mode(E32_AUDIO_DAC_CHANNEL == 2 ? I2S_DAC_CHANNEL_LEFT_EN : I2S_DAC_CHANNEL_RIGHT_EN);
#if E32_AUDIO_AMP_PIN >= 0
    digitalWrite(E32_AUDIO_AMP_PIN, E32_AUDIO_AMP_ON ? HIGH : LOW);  // amplifier on
#endif
    xTaskCreatePinnedToCore(audio_task, "e32_audio", 2048, nullptr, 3, nullptr, 0);
}

}  // namespace

namespace e32 {
void audio_init() {
#if E32_AUDIO_AMP_PIN >= 0
    pinMode(E32_AUDIO_AMP_PIN, OUTPUT);
    digitalWrite(E32_AUDIO_AMP_PIN, E32_AUDIO_AMP_ON ? LOW : HIGH);  // amplifier off until used
#endif
}
}  // namespace e32

extern "C" {

void e32_tone(uint32_t freq_hz, uint32_t ms) {
    if (freq_hz == 0 || freq_hz > (uint32_t)RATE / 2) { e32_tone_stop(); return; }
    start();
    portENTER_CRITICAL(&mux);
    tone_inc = (uint32_t)(((uint64_t)freq_hz << 32) / RATE);
    tone_left = ms ? (int32_t)((uint64_t)ms * RATE / 1000) : -1;
    if (tone_left == 0) tone_left = 1;
    tone_on = true;
    portEXIT_CRITICAL(&mux);
}

void e32_tone_stop(void) {
    portENTER_CRITICAL(&mux);
    tone_on = false;
    portEXIT_CRITICAL(&mux);
}

void e32_play_samples(const uint8_t *data, uint32_t len, uint32_t rate_hz) {
    if (!data || !len) return;
    if (rate_hz < 4000) rate_hz = 4000;
    if (rate_hz > 22050) rate_hz = 22050;
    start();
    portENTER_CRITICAL(&mux);
    pcm = data;
    pcm_len = len;
    pcm_pos = 0;
    pcm_step = (uint32_t)(((uint64_t)rate_hz << 16) / RATE);
    portEXIT_CRITICAL(&mux);
}

bool e32_audio_busy(void) {
    portENTER_CRITICAL(&mux);
    const bool busy = tone_on || pcm != nullptr;
    portEXIT_CRITICAL(&mux);
    return busy;
}

void e32_set_volume(uint8_t v) {
    portENTER_CRITICAL(&mux);
    volume = v;
    portEXIT_CRITICAL(&mux);
}

}  // extern "C"

#else  // no audio on this board

namespace e32 {
void audio_init() {}
}
extern "C" {
void e32_tone(uint32_t, uint32_t) {}
void e32_tone_stop(void) {}
void e32_play_samples(const uint8_t *, uint32_t, uint32_t) {}
bool e32_audio_busy(void) { return false; }
void e32_set_volume(uint8_t) {}
}
#endif
