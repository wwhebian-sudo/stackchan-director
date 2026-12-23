/*
 * audio.h - StackChan's speaker pipeline, now fully standalone.
 *
 * Two ways to fill the playback buffer:
 *   VOICE_DIRECT=1 : raw PCM arrives as MSG_AUDIO_CHUNK ESP-NOW slices, the
 *                    voice FX run HERE in PSRAM, a 44-byte WAV header is
 *                    prepended, and playWav() plays straight from memory.
 *                    No PC, no router, no HTTP.
 *   VOICE_DIRECT=0 : legacy - GET /audio/<id>.wav from bridge/bridge.py.
 *
 * A single PSRAM arena is allocated once at boot and never freed: the WAV
 * DMA is asynchronous, so free-ing the buffer after playWav() would be a
 * use-after-free. The tail of the arena doubles as the DSP workspace.
 */
#pragma once

#include <Arduino.h>
#include <M5Unified.h>
#include <esp_heap_caps.h>
#include <math.h>
#include "config.h"

#if USE_BRIDGE
#include <WiFi.h>
#include <HTTPClient.h>
#endif

namespace audio {

constexpr size_t WAV_HDR_BYTES = 44;
constexpr size_t PCM_AREA_OFF  = WAV_HDR_BYTES;
/* Reserve 6 s of 8 kHz PCM for the clip, then carve out the DSP workspace:
 *   50 000 int16 scratch + 25 000 float acc + 25 000 float wsum = 300 KB.
 * 44 + 96 000 + 300 000 = 396 044 < AUDIO_MAX_BYTES (400 000). */
constexpr size_t WORK_OFF      = PCM_AREA_OFF + DIRECT_SAMPLE_RATE * 6 * 2;
constexpr size_t TMP_BYTES     = 100000;
constexpr size_t ACC_BYTES     = 100000;

static uint8_t*  g_buf        = nullptr;
static size_t    g_len        = 0;
static uint32_t  g_startMs    = 0;
static uint32_t  g_sampleRate = 16000;
static bool      g_playing    = false;

/* Clip-assembly state. Declared up here because begin() clears the bitmap. */
constexpr uint16_t MAX_SLICES = 1024;
static uint8_t  g_bitmap[MAX_SLICES / 8];
static uint16_t g_clipId      = 0;
static uint16_t g_totalSlices = 0;
static uint16_t g_received    = 0;
static size_t   g_maxWritten  = 0;
/* A finished clip keeps its assembly state. playWav() streams straight out
 * of g_buf, so late duplicate slices must NOT be allowed to reset the clip
 * and overwrite the audio that is currently being played. */
static bool     g_clipPlayed  = false;
static uint32_t g_finishedMs  = 0;

static inline int16_t* pcmBuf()  { return (int16_t*)(g_buf + PCM_AREA_OFF); }
static inline int16_t* tmpBuf()  { return (int16_t*)(g_buf + WORK_OFF); }
static inline float*   accBuf()  { return (float*)(g_buf + WORK_OFF + TMP_BYTES); }
static inline float*   wsumBuf() { return (float*)(g_buf + WORK_OFF + TMP_BYTES + ACC_BYTES); }

static inline int16_t clamp16(float v) {
    return (int16_t)(v > 32767.0f ? 32767.0f : (v < -32768.0f ? -32768.0f : v));
}

static bool begin() {
    g_buf = (uint8_t*)heap_caps_malloc(AUDIO_MAX_BYTES,
                                       MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!g_buf) g_buf = (uint8_t*)heap_caps_malloc(AUDIO_MAX_BYTES, MALLOC_CAP_8BIT);
    M5.Speaker.setVolume(255);
    memset(g_bitmap, 0, sizeof(g_bitmap));
    Serial.printf("[actor] audio arena %s (%u bytes, direct=%d)\n",
                  g_buf ? "OK" : "FAILED", (unsigned)AUDIO_MAX_BYTES,
                  VOICE_DIRECT ? 1 : 0);
    return g_buf != nullptr;
}

/* -------------------------------------------------------------------------
 * Voice FX - direct C++ port of bridge/bridge.py. All six effects preserve
 * the ORIGINAL duration and finish at the same perceived loudness.
 * ---------------------------------------------------------------------- */
static void pitchShift(int16_t* in, size_t n, float semitones) {
    if (fabsf(semitones) < 0.01f || n < 512) return;
    const float ratio = powf(2.0f, semitones / 12.0f);
    int16_t* tmp  = tmpBuf();
    float*   acc  = accBuf();
    float*   wsum = wsumBuf();

    /* 1. Resample: pitch moves, duration changes with it. */
    size_t m = (size_t)(n / ratio);
    if (m < 1) m = 1;
    if (m > TMP_BYTES / 2) m = TMP_BYTES / 2;
    for (size_t i = 0; i < m; ++i) {
        float pos = i * ratio;
        size_t i0 = (size_t)pos;
        if (i0 >= n) i0 = n - 1;
        size_t i1 = (i0 + 1 < n) ? i0 + 1 : n - 1;
        float f = pos - (float)i0;
        tmp[i] = clamp16(in[i0] * (1.0f - f) + in[i1] * f);
    }

    /* 2. OLA stretch back to n samples. 50%-overlap Hann windows with
     * amplitude normalisation avoid the level jumps of naive overlap-add. */
    const size_t win   = (size_t)(DIRECT_SAMPLE_RATE * 0.040f) & ~1u; /* 320 */
    const size_t hopA  = win / 2;
    size_t       hopS  = (size_t)(hopA * ratio + 0.5f);
    if (hopS < 1) hopS = 1;
    const size_t accN  = n + win;
    if (accN > ACC_BYTES / sizeof(float)) return;
    memset(acc,  0, accN * sizeof(float));
    memset(wsum, 0, accN * sizeof(float));

    constexpr float kPi2 = 6.28318530718f;
    size_t posA = 0, posS = 0;
    while (posA + win <= m && posS < accN) {
        for (size_t i = 0; i < win; ++i) {
            size_t idx = posS + i;
            if (idx >= accN) break;
            float w = 0.5f - 0.5f * cosf(kPi2 * (float)i / (float)(win - 1));
            acc[idx]  += (float)tmp[posA + i] * w;
            wsum[idx] += w;
        }
        posA += hopA;
        posS += hopS;
    }
    for (size_t i = 0; i < n; ++i) {
        in[i] = (wsum[i] > 1e-6f) ? clamp16(acc[i] / wsum[i]) : 0;
    }
}

static void robotMod(int16_t* pcm, size_t n) {
    constexpr float kPi2 = 6.28318530718f;
    float step = kPi2 * 28.0f / (float)DIRECT_SAMPLE_RATE;
    for (size_t i = 0; i < n; ++i) {
        float m = 1.0f - 0.12f + 0.06f * (1.0f + sinf(step * (float)i));
        pcm[i] = clamp16((float)pcm[i] * m);
    }
}

static void distort(int16_t* pcm, size_t n, float drive = 2.4f) {
    for (size_t i = 0; i < n; ++i) {
        pcm[i] = clamp16(32767.0f * tanhf(drive * (float)pcm[i] / 32767.0f));
    }
}

static void addEcho(int16_t* pcm, size_t n, int delayMs, float decay) {
    int16_t* tmp = tmpBuf();
    memcpy(tmp, pcm, n * sizeof(int16_t));
    size_t d = (size_t)(DIRECT_SAMPLE_RATE * delayMs / 1000);
    if (d < 1) d = 1;
    for (size_t i = d; i < n; ++i) {
        pcm[i] = clamp16((float)pcm[i] + (float)tmp[i - d] * decay);
    }
}

/* Saturation compression lowers the crest factor of real speech (peak ~32000,
 * RMS ~1000), so scaling by PEAK can actually raise the average level.
 * Peak-based (not RMS) scaling is what keeps all six effects equally loud. */
static void normalize(int16_t* pcm, size_t n, float trim) {
    float peak = 0.0f;
    for (size_t i = 0; i < n; ++i) {
        float v = 3000.0f * tanhf((float)pcm[i] / 3000.0f);
        pcm[i] = clamp16(v);
        float a = fabsf(v);
        if (a > peak) peak = a;
    }
    if (peak < 1.0f) return;
    float k = 30000.0f * trim / peak;
    for (size_t i = 0; i < n; ++i) pcm[i] = clamp16((float)pcm[i] * k);
}

/* A non-zero final sample makes the DAC jump to silence when DMA stops,
 * producing the loud click at the end of each clip. Fade the edges to zero. */
static void fadeEdges(int16_t* pcm, size_t n) {
    size_t cnt = (size_t)(DIRECT_SAMPLE_RATE * 0.025f);
    if (cnt > n / 2) cnt = n / 2;
    if (cnt <= 1) return;
    for (size_t i = 0; i < cnt; ++i) {
        pcm[i]         = (int16_t)((int32_t)pcm[i] * (int32_t)i / (int32_t)cnt);
        pcm[n - 1 - i] = (int16_t)((int32_t)pcm[n - 1 - i] * (int32_t)i / (int32_t)cnt);
    }
}

/* fx indices match g_fxKeys in cardputer-director/ui.h and FX_NAMES in bridge.py */
static void applyFx(int16_t* pcm, size_t n, uint8_t fx) {
    switch (fx) {
        case 0: break;                                        /* none     */
        case 1: pitchShift(pcm, n, -2.0f); robotMod(pcm, n); break;
        case 2: pitchShift(pcm, n,  7.0f); break;             /* chipmunk */
        case 3: pitchShift(pcm, n, -6.0f); break;             /* deep     */
        case 4: addEcho(pcm, n, 180, 0.35f); break;           /* echo     */
        case 5: pitchShift(pcm, n, -9.0f);                    /* monster  */
                distort(pcm, n, 2.4f);
                addEcho(pcm, n, 130, 0.30f);
                break;
        default: break;
    }
    normalize(pcm, n, (fx == 5) ? 0.62f : 1.0f);
    fadeEdges(pcm, n);
}

/* -------------------------------------------------------------------------
 * Playback
 * ---------------------------------------------------------------------- */
static void writeHeader(uint32_t rate, uint32_t dataBytes) {
    uint8_t* b = g_buf;
    memcpy(b +  0, "RIFF", 4);
    uint32_t v32 = 36 + dataBytes;         memcpy(b +  4, &v32, 4);
    memcpy(b +  8, "WAVE", 4);
    memcpy(b + 12, "fmt ", 4);
    v32 = 16;                              memcpy(b + 16, &v32, 4);
    uint16_t v16 = 1;                      memcpy(b + 20, &v16, 2);
    v16 = 1;                               memcpy(b + 22, &v16, 2);
    memcpy(b + 24, &rate, 4);
    v32 = rate * 2;                        memcpy(b + 28, &v32, 4);
    v16 = 2;                               memcpy(b + 32, &v16, 2);
    v16 = 16;                              memcpy(b + 34, &v16, 2);
    memcpy(b + 36, "data", 4);
    memcpy(b + 40, &dataBytes, 4);
}

static bool playFromBuffer(uint32_t rate, size_t pcmBytes) {
    writeHeader(rate, (uint32_t)pcmBytes);
    g_len        = WAV_HDR_BYTES + pcmBytes;
    g_sampleRate = rate;
    M5.Speaker.stop();
    M5.Speaker.begin();
    if (!M5.Speaker.playWav(g_buf, g_len, 1, -1, true)) return false;
    g_startMs = millis();
    g_playing = true;
    Serial.printf("[actor] direct clip %u bytes @%uHz -> %ums playback\n",
                  (unsigned)g_len, (unsigned)rate,
                  (unsigned)((pcmBytes / 2) * 1000 / rate));
    return true;
}

/* -------------------------------------------------------------------------
 * Standalone clip assembly (ESP-NOW slices)
 * Called from the Wi-Fi receive callback for MSG_AUDIO_CHUNK, so keep it
 * LIGHT: one bounds check, one 177-byte memcpy, one bitmap bit. Never print.
 * ---------------------------------------------------------------------- */
static inline void resetClip(uint16_t id, uint16_t total) {
    g_clipId      = id;
    g_totalSlices = total;
    g_received    = 0;
    g_maxWritten  = 0;
    g_clipPlayed  = false;
    memset(g_bitmap, 0, sizeof(g_bitmap));
}

static void putChunk(uint16_t id, uint16_t idx, uint16_t total,
                     const uint8_t* data, uint8_t n) {
    if (!g_buf || total == 0 || total > MAX_SLICES || idx >= total) return;
    /* Guard the live playback buffer. Once a clip has been handed to the
     * speaker, stray retransmissions of that same id are dropped instead of
     * reinitialising the arena (which used to corrupt the audio mid-play).
     * After 2 s the guard expires: a console reboot can legitimately reuse
     * an id, and those slices must be able to start a fresh clip. */
    if (g_clipPlayed && id == g_clipId && total == g_totalSlices) {
        if ((millis() - g_finishedMs) < 2000) return;
        resetClip(id, total);
    }
    if (id != g_clipId || total != g_totalSlices) resetClip(id, total);
    if (g_bitmap[idx >> 3] & (1u << (idx & 7))) return;   /* duplicate send */
    size_t off = (size_t)idx * DIRECTOR_AUDIO_CHUNK;
    if (off + n + PCM_AREA_OFF > WORK_OFF) return;
    memcpy(g_buf + PCM_AREA_OFF + off, data, n);
    g_bitmap[idx >> 3] |= (1u << (idx & 7));
    ++g_received;
    size_t end = off + n;
    if (end > g_maxWritten) g_maxWritten = end;
}

/* True when every slice of this clip has arrived. */
static bool clipComplete(uint16_t id) {
    return id == g_clipId && g_totalSlices > 0 &&
           g_received == g_totalSlices && g_maxWritten >= 2;
}

/* Build a 1-bit-per-slice map of the slices we are still missing. */
static uint8_t missingBitmap(uint8_t* out, size_t cap) {
    size_t need = ((size_t)g_totalSlices + 7) / 8;
    if (need > cap) need = cap;
    memset(out, 0, need);
    for (uint16_t i = 0; i < g_totalSlices; ++i) {
        if ((size_t)(i >> 3) >= need) break;
        if (!(g_bitmap[i >> 3] & (1u << (i & 7))))
            out[i >> 3] |= (1u << (i & 7));
    }
    return (uint8_t)need;
}

static uint16_t clipReceived() { return g_received; }
static uint16_t clipTotal()    { return g_totalSlices; }
static uint16_t clipId()       { return g_clipId; }
static bool     clipPlayed()   { return g_clipPlayed; }

static bool finishClip(uint16_t id, uint8_t fx) {
    if (!clipComplete(id)) {
        Serial.printf("[actor] clip #%u incomplete %u/%u bytes=%u\n",
                      id, g_received, g_totalSlices, (unsigned)g_maxWritten);
        return false;
    }
    size_t samples = g_maxWritten / sizeof(int16_t);
    applyFx(pcmBuf(), samples, fx);
    bool ok = playFromBuffer(DIRECT_SAMPLE_RATE, samples * sizeof(int16_t));
    Serial.printf("[actor] clip #%u slices=%u samples=%u fx=%d -> %s\n",
                  id, g_totalSlices, (unsigned)samples, (int)fx,
                  ok ? "playing" : "playWav failed");
    /* Keep the assembly state (and the id/bitmap) so the actor can answer
     * duplicate MSG_AUDIO commands with DONE without replaying, and so late
     * slices cannot reset the arena while playWav() is streaming from it.
     * The next clip id triggers a normal resetClip() in putChunk(). */
    if (ok) {
        g_clipPlayed = true;
        g_finishedMs = millis();
    }
    return ok;
}

/* -------------------------------------------------------------------------
 * Legacy HTTP path (VOICE_DIRECT=0). Kept so switching one macro in both
 * config.h files restores the PC-bridge behaviour without rewriting code.
 * ---------------------------------------------------------------------- */
static bool fetchAndPlay(uint16_t id, uint16_t /*estMs*/) {
#if USE_BRIDGE
    if (!g_buf || WiFi.status() != WL_CONNECTED) return false;
    char url[96];
    snprintf(url, sizeof(url), "http://%s:%d/audio/%u.wav",
             BRIDGE_HOST, BRIDGE_PORT, id);
    WiFiClient client;
    HTTPClient http;
    http.setTimeout(8000);
    if (!http.begin(client, url)) return false;
    int code = http.GET();
    if (code != 200) { http.end(); return false; }
    int total = http.getSize();
    if (total <= (int)WAV_HDR_BYTES || total > (int)AUDIO_MAX_BYTES) {
        http.end(); return false;
    }
    WiFiClient* stream = http.getStreamPtr();
    stream->setTimeout(2000);
    size_t read = 0;
    uint32_t t0 = millis();
    while (read < (size_t)total && (millis() - t0) < 8000) {
        size_t want = min((size_t)512, (size_t)total - read);
        int n = stream->readBytes(reinterpret_cast<char*>(g_buf + read), want);
        if (n > 0) read += (size_t)n; else break;
    }
    http.end();
    if (read != (size_t)total) return false;
    g_len = read;
    memcpy(&g_sampleRate, g_buf + 24, sizeof(uint32_t));
    uint16_t bits = 16;
    memcpy(&bits, g_buf + 34, sizeof(uint16_t));
    if (g_sampleRate < 8000 || g_sampleRate > 48000 || bits != 16) g_sampleRate = 16000;
    M5.Speaker.stop();
    M5.Speaker.begin();
    if (!M5.Speaker.playWav(g_buf, g_len, 1, -1, true)) return false;
    g_startMs = millis();
    g_playing = true;
    Serial.printf("[actor] audio #%u %u bytes @%uHz playing (HTTP)\n",
                  id, (unsigned)read, (unsigned)g_sampleRate);
    return true;
#else
    (void)id;
    return false;
#endif
}

/* 0..100 mouth opening derived from a 256-sample amplitude window. */
static uint8_t mouthLevel() {
    if (!g_playing || !g_buf || g_len < WAV_HDR_BYTES + 512) return 0;
    uint32_t elapsed = millis() - g_startMs;
    size_t sampleIdx = (size_t)((uint64_t)elapsed * g_sampleRate / 1000);
    size_t base = WAV_HDR_BYTES + sampleIdx * 2;
    if (base + 512 > g_len) return 0;
    int32_t sum = 0;
    for (size_t i = 0; i < 256; ++i) {
        int16_t v;
        memcpy(&v, g_buf + base + i * 2, sizeof(v));
        sum += (v < 0) ? -v : v;
    }
    int avg = sum / 256;
    return (uint8_t)constrain(avg * 100 / 2500, 0, 100);
}

static bool playing() {
    if (!g_playing) return false;
    if (M5.Speaker.isPlaying()) return true;
    if (millis() - g_startMs < 400) return true;   /* short settle */
    g_playing = false;
    return false;
}

static void tick() { (void)playing(); }

}  // namespace audio
