/*
 * voice.h - microphone capture for the ventriloquism mode.
 *
 * VOICE_DIRECT=1 (default): record at 16 kHz, decimate to 8 kHz, and beam the
 * raw PCM as MSG_AUDIO_CHUNK ESP-NOW slices. StackChan rebuilds the WAV and
 * runs the voice FX locally. No PC, no bridge, no HTTP.
 * VOICE_DIRECT=0 (legacy): POST a WAV to bridge/bridge.py and beam only the
 * clip id; StackChan fetches it over HTTP. Kept as a fallback only.
 *
 * Text-to-speech was removed: typing + Enter now just beams a subtitle.
 * Nothing in the normal path talks to a PC any more.
 */
#pragma once

#include <Arduino.h>
#include <M5Cardputer.h>
#include <esp_heap_caps.h>
#include <esp_random.h>
#include <cmath>
#include "config.h"
#include "director_protocol.h"
#include "transport.h"

#if USE_BRIDGE
#include <WiFi.h>
#include <HTTPClient.h>
#endif

struct WavHeader {
    char     riff[4]        = {'R','I','F','F'};
    uint32_t fileSize       = 0;
    char     wave[4]        = {'W','A','V','E'};
    char     fmt[4]         = {'f','m','t',' '};
    uint32_t fmtSize        = 16;
    uint16_t audioFormat    = 1;
    uint16_t numChannels    = 1;
    uint32_t sampleRate     = RECORD_SAMPLE_RATE;
    uint32_t byteRate       = RECORD_SAMPLE_RATE * sizeof(int16_t);
    uint16_t blockAlign     = sizeof(int16_t);
    uint16_t bitsPerSample  = 16;
    char     data[4]        = {'d','a','t','a'};
    uint32_t dataSize       = 0;
};

struct VoiceResult {
    bool     ok = false;
    uint16_t audioId = 0;
    uint16_t durationMs = 0;
    uint8_t  fxIdx = 0;        /* voice effect, carried on MSG_AUDIO.fxR */
    String   text;
    String   error;
};

namespace voice {

/* Display labels are Chinese (g_fxNames in ui.h); the HTTP ?fx= parameter
 * must stay ASCII (g_fxKeys) to match FX_NAMES in bridge/bridge.py. */
static const uint8_t FX_COUNT = sizeof(g_fxKeys) / sizeof(g_fxKeys[0]);
static inline const char* fxKey(uint8_t i) {
    return g_fxKeys[i < FX_COUNT ? i : 1];
}
static inline const char* fxLabel(uint8_t i) {
    return g_fxNames[i < FX_COUNT ? i : 1];
}

/* One buffer allocated once and reused for every take, by BOTH the direct
 * and the legacy path. This board has no PSRAM; repeatedly malloc/free-ing a
 * 96 KB block fragments the internal heap until a contiguous chunk can no
 * longer be found (the "oom" after ~7 takes). Never free it. */
static uint8_t* s_wavBuffer = nullptr;

/* ---- Legacy HTTP bridge (compiled out in standalone builds) ------------- */
#if USE_BRIDGE
static String baseUrl() {
    char buf[64];
    snprintf(buf, sizeof(buf), "http://%s:%d", BRIDGE_HOST, BRIDGE_PORT);
    return String(buf);
}

static int jsonInt(const String& body, const char* key) {
    char pattern[32];
    snprintf(pattern, sizeof(pattern), "\"%s\"", key);
    int i = body.indexOf(pattern);
    if (i < 0) return 0;
    int c = body.indexOf(':', i + strlen(pattern));
    if (c < 0) return 0;
    return body.substring(c + 1).toInt();
}

static String jsonString(const String& body, const char* key) {
    char pattern[32];
    snprintf(pattern, sizeof(pattern), "\"%s\"", key);
    int i = body.indexOf(pattern);
    if (i < 0) return "";
    int q1 = body.indexOf('"', i + strlen(pattern));
    if (q1 < 0) return "";
    int q2 = body.indexOf('"', q1 + 1);
    if (q2 < 0) return "";
    return body.substring(q1 + 1, q2);
}

static VoiceResult parseReply(int code, const String& body) {
    VoiceResult r;
    if (code != 200) {
        r.error = "HTTP " + String(code);
        return r;
    }
    r.audioId    = (uint16_t)jsonInt(body, "id");
    r.durationMs = (uint16_t)jsonInt(body, "duration_ms");
    r.text       = jsonString(body, "text");
    r.ok         = r.audioId > 0;
    if (!r.ok) r.error = "bad reply";
    return r;
}

static VoiceResult postBytes(const char* path, const uint8_t* payload,
                             size_t len, const char* contentType) {
    VoiceResult r;
    if (WiFi.status() != WL_CONNECTED) { r.error = "no wifi"; return r; }

    WiFiClient client;
    HTTPClient http;
    http.setTimeout(15000);
    if (!http.begin(client, baseUrl() + path)) { r.error = "connect fail"; return r; }
    http.addHeader("Content-Type", contentType);
    int code = http.POST(const_cast<uint8_t*>(payload), len);
    String body = (code > 0) ? http.getString() : "";
    http.end();
    Serial.printf("[director] bridge %s -> HTTP %d (%d bytes)\n",
                  path, code, (int)body.length());
    return parseReply(code, body);
}

/* Record RECORD_SECONDS of 16 kHz mono, wrap in a WAV, POST to /upload. */
static VoiceResult recordAndUpload(const char* fx) {
    VoiceResult r;
    Serial.printf("[voice] take start heap=%u psram=%u\n",
                  (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getFreePsram());
    if (!M5Cardputer.Mic.isEnabled()) { r.error = "mic unavailable"; return r; }

    const size_t totalSamples = (size_t)RECORD_SAMPLE_RATE * RECORD_SECONDS;
    const size_t pcmBytes     = totalSamples * sizeof(int16_t);
    const size_t wavBytes     = sizeof(WavHeader) + pcmBytes;

    /* Allocate the buffer once, then reuse it forever. 44-byte WAV header
     * at the front, PCM right after. */
    if (!s_wavBuffer) {
        s_wavBuffer = (uint8_t*)heap_caps_malloc(wavBytes, MALLOC_CAP_8BIT);
        Serial.printf("[voice] buffer alloc=%s need=%u heap=%u\n",
                      s_wavBuffer ? "OK" : "FAIL", (unsigned)wavBytes,
                      (unsigned)ESP.getFreeHeap());
    }
    if (!s_wavBuffer) { r.error = "oom"; return r; }
    uint8_t* wav = s_wavBuffer;
    int16_t* pcm = reinterpret_cast<int16_t*>(wav + sizeof(WavHeader));

    M5Cardputer.Speaker.end();       /* mic and speaker share the codec */
    bool micBegun = M5Cardputer.Mic.begin();
    Serial.printf("[voice] mic.begin=%d\n", micBegun ? 1 : 0);

    /* ES8311 needs ~1 s to warm up; discard the first chunks. */
    uint16_t failedChunks = 0;
    uint16_t totalChunks  = 0;
    for (size_t off = 0; off < totalSamples; off += RECORD_CHUNK_SAMPLES) {
        size_t n = min((size_t)RECORD_CHUNK_SAMPLES, totalSamples - off);
        ++totalChunks;
        if (!M5Cardputer.Mic.record(&pcm[off], n, RECORD_SAMPLE_RATE)) {
            ++failedChunks;
            memset(&pcm[off], 0, n * sizeof(int16_t));
        }
        /* Live progress: the main loop is blocked here, so update the bar
         * directly on the LCD (no full-screen render) every chunk. */
        ui::recordProgress((uint8_t)((off + n) * 100 / totalSamples));
    }
    M5Cardputer.Mic.end();

    /* Measure the actual signal. A failed record() fills the chunk with
     * silence, and posting an all-zero WAV still returns HTTP 200 — which is
     * exactly why the first take "looked successful" but sounded wrong. */
    int32_t peak = 0;
    int64_t sumSq = 0;
    for (size_t i = 0; i < totalSamples; ++i) {
        int32_t v = pcm[i];
        int32_t a = v < 0 ? -v : v;
        if (a > peak) peak = a;
        sumSq += (int64_t)v * v;
    }
    uint32_t rms = (uint32_t)sqrt((double)sumSq / totalSamples);
    Serial.printf("[voice] captured %u chunks, %u failed, peak=%d rms=%u\n",
                  totalChunks, failedChunks, (int)peak, (unsigned)rms);
    if (failedChunks == totalChunks || rms < 40) {
        r.error = "silent mic";
        M5Cardputer.Speaker.begin();
        M5Cardputer.Speaker.tone(220, 180);
        return r;
    }

    /* PCM already lives at wav + 44, so only the header needs writing. */
    WavHeader hdr;
    hdr.fileSize = 36 + pcmBytes;
    hdr.dataSize = pcmBytes;
    memcpy(wav, &hdr, sizeof(hdr));

    char url[64];
    snprintf(url, sizeof(url), "/upload?fx=%s", fx);
    r = postBytes(url, wav, wavBytes, "audio/wav");

    M5Cardputer.Speaker.begin();
    if (r.ok) M5Cardputer.Speaker.tone(880, 70);
    else      M5Cardputer.Speaker.tone(220, 180);
    return r;
}
#endif  /* USE_BRIDGE - legacy HTTP path */

/* -------------------------------------------------------------------------
 * Standalone path: record, decimate 16k -> 8k, beam raw PCM over ESP-NOW.
 * The 208-byte packet carries 177 PCM bytes, so 3 s @8 kHz = 48 000 B ->
 * 272 slices. ESP-NOW broadcast is lossy, so slices go out ONCE at a paced
 * rate and the actor answers with a NACK bitmap of whatever it missed;
 * resendSlices() then re-beams only those. No blind duplicate storm.
 * ---------------------------------------------------------------------- */
/* Seed from the hardware RNG on the first take. A console reboot that starts
 * again at id 1 could otherwise collide with the actor's last finished clip
 * and get a DONE without any audio being played. */
static uint16_t s_clipId = 0;

/* Keep the last clip's PCM so missing slices can be re-sent. The buffer is
 * the long-lived s_wavBuffer, so this pointer stays valid. */
static const uint8_t* s_lastPcm      = nullptr;
static size_t         s_lastPcmBytes = 0;
static uint16_t       s_lastSlices   = 0;
static uint16_t       s_lastClipId   = 0;

static void fillSlice(DirectorPacket& pkt, uint16_t clipId, uint16_t idx,
                      uint16_t total, const uint8_t* pcm, size_t pcmBytes) {
    size_t off = (size_t)idx * DIRECTOR_AUDIO_CHUNK;
    size_t n   = min((size_t)DIRECTOR_AUDIO_CHUNK, pcmBytes - off);
    director_init(pkt, MSG_AUDIO_CHUNK, 0);
    pkt.audioId    = clipId;
    pkt.durationMs = idx;          /* chunk index  */
    pkt.audioMs    = total;        /* chunk count  */
    pkt.textLen    = (uint8_t)n;
    memcpy(pkt.text, pcm + off, n);
}

/* missing == nullptr or len == 0 -> re-send every slice (timeout fallback). */
static uint16_t resendSlices(const uint8_t* missing, uint8_t len) {
    if (!s_lastPcm || !s_lastSlices) return 0;
    DirectorPacket pkt;
    uint16_t n = 0;
    for (uint16_t i = 0; i < s_lastSlices; ++i) {
        if (missing && len) {
            if ((i >> 3) >= len) break;
            if (!(missing[i >> 3] & (1u << (i & 7)))) continue;
        }
        fillSlice(pkt, s_lastClipId, i, s_lastSlices, s_lastPcm, s_lastPcmBytes);
        transport::sendNow(pkt);
        ++n;
    }
    delay(80);                     /* let the receiver drain the retry burst */
    Serial.printf("[voice] resent %u/%u slices for clip #%u\n",
                  n, s_lastSlices, s_lastClipId);
    return n;
}

static VoiceResult recordAndBeam(uint8_t fxIdx) {
    VoiceResult r;
    r.fxIdx = fxIdx;
    Serial.printf("[voice] direct take heap=%u psram=%u\n",
                  (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getFreePsram());
    if (!M5Cardputer.Mic.isEnabled()) { r.error = "mic unavailable"; return r; }

    const size_t srcSamples = (size_t)RECORD_SAMPLE_RATE * RECORD_SECONDS;
    const size_t dstSamples = (size_t)DIRECT_SAMPLE_RATE * RECORD_SECONDS;
    const size_t pcmBytes   = dstSamples * sizeof(int16_t);

    /* Reuse the same long-lived buffer as the legacy path. One allocation,
     * forever - this board has no PSRAM and malloc/free of a big block
     * fragments the internal heap after a handful of takes. */
    if (!s_wavBuffer) {
        size_t need = sizeof(WavHeader) + srcSamples * sizeof(int16_t);
        s_wavBuffer = (uint8_t*)heap_caps_malloc(need, MALLOC_CAP_8BIT);
        Serial.printf("[voice] buffer alloc=%s need=%u heap=%u\n",
                      s_wavBuffer ? "OK" : "FAIL", (unsigned)need,
                      (unsigned)ESP.getFreeHeap());
    }
    if (!s_wavBuffer) { r.error = "oom"; return r; }
    int16_t* pcm = reinterpret_cast<int16_t*>(s_wavBuffer);
    int16_t  scratch[RECORD_CHUNK_SAMPLES];

    M5Cardputer.Speaker.end();       /* mic and speaker share the codec */
    bool micBegun = M5Cardputer.Mic.begin();
    Serial.printf("[voice] mic.begin=%d\n", micBegun ? 1 : 0);

    size_t   dstOff       = 0;
    uint16_t failedChunks = 0;
    uint16_t totalChunks  = 0;
    uint32_t recT0 = millis();
    for (size_t off = 0; off < srcSamples; off += RECORD_CHUNK_SAMPLES) {
        size_t n = min((size_t)RECORD_CHUNK_SAMPLES, srcSamples - off);
        ++totalChunks;
        if (!M5Cardputer.Mic.record(scratch, n, RECORD_SAMPLE_RATE)) {
            ++failedChunks;
            memset(scratch, 0, n * sizeof(int16_t));
        }
        /* 2:1 averaging also acts as a crude anti-aliasing low-pass. */
        for (size_t i = 0; i + 1 < n; i += 2) {
            pcm[dstOff++] = (int16_t)(((int32_t)scratch[i] + scratch[i + 1]) / 2);
        }
        if ((totalChunks & 3) == 0)
            ui::recordProgress((uint8_t)((off + n) * 50 / srcSamples));
    }
    M5Cardputer.Mic.end();
    uint32_t recWallMs = millis() - recT0;

    /* A failed record() fills silence but everything downstream would still
     * "succeed" - measure the actual signal before claiming a good take. */
    int32_t peak = 0;
    int64_t sumSq = 0;
    for (size_t i = 0; i < dstSamples && i < dstOff; ++i) {
        int32_t v = pcm[i];
        int32_t a = v < 0 ? -v : v;
        if (a > peak) peak = a;
        sumSq += (int64_t)v * v;
    }
    uint32_t rms = (uint32_t)sqrt((double)sumSq / (double)max((size_t)1, dstOff));
    Serial.printf("[voice] captured %u chunks, %u failed, peak=%d rms=%u "
                  "@%dHz wall=%ums samples=%u/%u expected_play=%ums\n",
                  totalChunks, failedChunks, (int)peak, (unsigned)rms,
                  DIRECT_SAMPLE_RATE, (unsigned)recWallMs,
                  (unsigned)dstOff, (unsigned)dstSamples,
                  (unsigned)(pcmBytes / 2 * 1000 / DIRECT_SAMPLE_RATE));
    if (failedChunks == totalChunks || rms < 40 || dstOff < dstSamples) {
        r.error = "silent mic";
        M5Cardputer.Speaker.begin();
        M5Cardputer.Speaker.tone(220, 180);
        return r;
    }

    const uint16_t totalSlices =
        (uint16_t)((pcmBytes + DIRECTOR_AUDIO_CHUNK - 1) / DIRECTOR_AUDIO_CHUNK);
    uint16_t clipId;
    if (s_clipId == 0) {
        s_clipId = (uint16_t)(esp_random() & 0x7FFFu);
        if (s_clipId == 0) s_clipId = 1;
    }
    clipId = ++s_clipId;
    if (clipId == 0) clipId = ++s_clipId;

    s_lastPcm      = reinterpret_cast<const uint8_t*>(pcm);
    s_lastPcmBytes = pcmBytes;
    s_lastSlices   = totalSlices;
    s_lastClipId   = clipId;

    /* Phase 2: the mic is DONE. Everything from here on is just moving the
     * bytes, so say so on the LCD - otherwise people keep talking while the
     * progress bar is still moving and only the first 3 s gets recorded. */
    ui::recordStage(1);

    DirectorPacket pkt;
    uint16_t sent = 0;
    uint32_t t0 = millis();
    for (uint16_t idx = 0; idx < totalSlices; ++idx) {
        fillSlice(pkt, clipId, idx, totalSlices, s_lastPcm, pcmBytes);
        if (transport::sendRaw(pkt)) ++sent;
        /* sendRaw already waits for the tx callback; add a little more
         * breathing room so the receiver's Wi-Fi queue never overflows. */
        delay(2);
        if ((idx & 7) == 0)
            ui::recordProgress((uint8_t)(50 + (idx + 1) * 45 / totalSlices),
                               uicol::CYAN);
    }
    ui::recordProgress(95, uicol::CYAN);
    delay(120);                        /* let the receiver drain the last slices */
    Serial.printf("[voice] beamed clip #%u %u slices (%u sent) in %ums "
                  "pcm=%uB playback=%ums @%uHz\n",
                  clipId, totalSlices, sent, (unsigned)(millis() - t0),
                  (unsigned)pcmBytes,
                  (unsigned)(pcmBytes / 2 * 1000 / DIRECT_SAMPLE_RATE),
                  (unsigned)DIRECT_SAMPLE_RATE);

    r.ok         = true;
    r.audioId    = clipId;
    r.durationMs = (uint16_t)recWallMs;   /* measured, not a hard-coded 3000 */
    M5Cardputer.Speaker.begin();
    M5Cardputer.Speaker.tone(880, 70);
    return r;
}

}  // namespace voice
