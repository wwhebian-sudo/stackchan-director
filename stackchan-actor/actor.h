/*
 * actor.h - ESP-NOW receiver, RGB animation and performance state machine.
 * The receive callback only copies the packet; everything heavy runs in loop().
 */
#pragma once

#include <Arduino.h>
#include <math.h>
#include <string.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <M5StackChan.h>
#include "config.h"
#include "director_protocol.h"
#include "face.h"
#include "audio.h"

#ifndef ESP_ARDUINO_VERSION_MAJOR
#define ESP_ARDUINO_VERSION_MAJOR 2
#endif

namespace actor {

/* ---- ESP-NOW plumbing --------------------------------------------------- */
static volatile bool g_hasPending = false;
static DirectorPacket g_pending;
static volatile uint16_t g_ackSeq = 0;
static volatile bool g_ackNeeded = false;

/* Lightweight RX diagnostics - written in the callback, printed in tick(). */
static volatile uint32_t g_rxTotal    = 0;
static volatile uint32_t g_rxRejected = 0;
static volatile uint8_t  g_rxLastType = 0;
static volatile uint8_t  g_rxLastReject = 0;
static volatile int      g_rxLastLen = 0;
static volatile uint32_t g_rxCmdCount = 0;
/* Timestamp of the last PCM slice. The main loop uses it to slow the face
 * animation down during a 272-packet burst so SPI traffic cannot starve the
 * command mailbox / NACK handling. */
static volatile uint32_t g_lastChunkMs = 0;

static void onRecvCommon(const uint8_t* data, int len) {
    g_rxTotal++;
    g_rxLastLen = len;
    if (len != (int)sizeof(DirectorPacket)) { g_rxLastReject=1; g_rxRejected++; return; }
    DirectorPacket p;
    memcpy(&p, data, sizeof(p));
    g_rxLastType = p.type;
    if (p.magic != DIRECTOR_MAGIC)        { g_rxLastReject=2; g_rxRejected++; return; }
    if (p.version != DIRECTOR_VERSION)    { g_rxLastReject=3; g_rxRejected++; return; }
    if (p.textLen > DIRECTOR_MAX_TEXT)    { g_rxLastReject=4; g_rxRejected++; return; }
    if (p.crc != director_crc(p))         { g_rxLastReject=5; g_rxRejected++; return; }
    /* Replies travel on the same broadcast medium. The actor must never put
     * its own NACK/DONE (or the director's ACK) into the command mailbox. */
    if (p.type == MSG_ACK || p.type == MSG_AUDIO_NACK || p.type == MSG_AUDIO_DONE) {
        g_rxLastReject = 6;
        return;
    }
    if (p.targetId != DIRECTOR_BROADCAST_ID && p.targetId != ACTOR_ID) {
        g_rxLastReject=7; g_rxRejected++; return;
    }
    g_rxLastReject = 0;

#if VOICE_DIRECT
    /* Audio slices go straight into the PSRAM arena. Never put them in the
     * single-slot mailbox (hundreds of slices would just overwrite one
     * another and flood the serial log), and never ACK each one - that would
     * double the airtime. putChunk() is a bounds check + 177-byte memcpy.
     * Returning here also preserves any ACK still pending for a command
     * that arrived immediately before the burst. */
    if (p.type == MSG_AUDIO_CHUNK) {
        g_lastChunkMs = millis();
        audio::putChunk(p.audioId, p.durationMs, p.audioMs,
                        reinterpret_cast<const uint8_t*>(p.text), p.textLen);
        return;
    }
#endif

    /* Every command gets an ACK, but a heartbeat must NEVER occupy or
     * overwrite the single-slot performance mailbox. */
    g_ackSeq = p.seq;
    g_ackNeeded = true;
    if (p.type == MSG_PING) return;

    g_rxCmdCount++;
    memcpy(&g_pending, &p, sizeof(p));
    g_hasPending = true;
}

#if ESP_ARDUINO_VERSION_MAJOR >= 3
static void onRecv(const esp_now_recv_info_t*, const uint8_t* data, int len) {
    onRecvCommon(data, len);
}
static void onSent(const wifi_tx_info_t*, esp_now_send_status_t) {}
#else
static void onRecv(const uint8_t*, const uint8_t* data, int len) {
    onRecvCommon(data, len);
}
static void onSent(const uint8_t*, esp_now_send_status_t) {}
#endif

static bool beginNetwork() {
    WiFi.mode(WIFI_STA);
    WiFi.disconnect(false, false);
    /* Standalone: no AP association. Both ends use the same fixed channel. */
    const uint8_t ch = DIRECTOR_WIFI_CHANNEL;
#if USE_BRIDGE
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);   /* legacy HTTP fallback only */
    uint32_t t0 = millis();
    while (WiFi.status() != WL_CONNECTED && (millis() - t0) < 12000) delay(200);
#endif
    esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE);
    /* Modem sleep was the main cause of the 88% slice loss: the radio dozes
     * between DTIM beacons, so a 2 s ESP-NOW burst mostly lands on deaf ears.
     * Both ends must stay awake. */
    esp_wifi_set_ps(WIFI_PS_NONE);
    Serial.printf("[actor] standalone espnow channel=%d (no AP)\n", ch);
    if (esp_now_init() != ESP_OK) return false;
    esp_wifi_set_ps(WIFI_PS_NONE);   /* some cores reset PS inside esp_now_init */
    esp_now_register_recv_cb(onRecv);
    esp_now_register_send_cb(onSent);

    esp_now_peer_info_t peer;
    memset(&peer, 0, sizeof(peer));
    memcpy(peer.peer_addr, DIRECTOR_BROADCAST_MAC, 6);
    peer.channel = ch;
    peer.ifidx   = WIFI_IF_STA;
    peer.encrypt = false;
    esp_now_add_peer(&peer);
    return true;
}

static void sendAck(uint16_t seq) {
    DirectorPacket p;
    director_init(p, MSG_ACK, 0);
    p.seq = seq;
    director_finish(p);
    esp_now_send(DIRECTOR_BROADCAST_MAC,
                 reinterpret_cast<const uint8_t*>(&p), sizeof(p));
}

/* Tell the director which PCM slices are still missing, or that the clip
 * is complete and playback has started. */
static void sendClipReply(uint8_t type, uint16_t clipId,
                          const uint8_t* bitmap, uint8_t len) {
    DirectorPacket p;
    director_init(p, type, 0);
    p.audioId = clipId;
    p.textLen = len;
    if (len && bitmap) memcpy(p.text, bitmap, len);
    director_finish(p);
    esp_now_send(DIRECTOR_BROADCAST_MAC,
                 reinterpret_cast<const uint8_t*>(&p), sizeof(p));
    /* DONE is the only evidence the console uses to show "played". Broadcast
     * ESP-NOW has no delivery ACK, so send it twice; the director's
     * !s_replyType guard simply drops the duplicate. */
    if (type == MSG_AUDIO_DONE) {
        delay(25);
        esp_now_send(DIRECTOR_BROADCAST_MAC,
                     reinterpret_cast<const uint8_t*>(&p), sizeof(p));
    }
}

/* ---- performance state -------------------------------------------------- */
static uint8_t  g_face = FACE_NEUTRAL;
static uint8_t  g_fx   = FX_NONE;
static uint8_t  g_r = 0, g_g = 0, g_b = 0;
static uint32_t g_fxStartMs = 0;
static uint32_t g_lastActivityMs = 0;
static uint32_t g_subtitleUntilMs = 0;
static uint32_t g_lastRgbMs = 0;
static uint32_t g_lastFaceMs = 0;
static char     g_subtitle[DIRECTOR_MAX_TEXT + 1];
static bool     g_subtitleVisible = false;

static void hsvToRgb(uint8_t h, uint8_t& r, uint8_t& g, uint8_t& b) {
    uint8_t region = h / 43;
    uint8_t rem    = (uint8_t)((h - region * 43) * 6);
    uint8_t p = 0, q = (uint8_t)(255 - rem), t = rem;
    switch (region) {
        case 0: r = 255; g = t;   b = p;   break;
        case 1: r = q;   g = 255; b = p;   break;
        case 2: r = p;   g = 255; b = t;   break;
        case 3: r = p;   g = q;   b = 255; break;
        case 4: r = t;   g = p;   b = 255; break;
        default:r = 255; g = p;   b = q;   break;
    }
}

static void setAllRgb(uint8_t r, uint8_t g, uint8_t b) {
    for (uint8_t i = 0; i < 12; ++i) M5StackChan.setRgbColor(i, r, g, b);
    M5StackChan.refreshRgb();
}

static void updateRgb(uint32_t now) {
    if (now - g_lastRgbMs < 40) return;
    g_lastRgbMs = now;
    uint32_t t = now - g_fxStartMs;

    switch (g_fx) {
        case FX_SOLID:
            setAllRgb(g_r, g_g, g_b);
            break;
        case FX_BREATH: {
            float k = 0.25f + 0.75f * (0.5f + 0.5f * sinf(t / 600.0f));
            setAllRgb((uint8_t)(g_r * k), (uint8_t)(g_g * k), (uint8_t)(g_b * k));
            break;
        }
        case FX_RAINBOW:
            for (uint8_t i = 0; i < 12; ++i) {
                uint8_t r, g, b;
                hsvToRgb((uint8_t)((t / 12 + i * 21) & 0xFF), r, g, b);
                M5StackChan.setRgbColor(i, r / 2, g / 2, b / 2);
            }
            M5StackChan.refreshRgb();
            break;
        case FX_FLASH: {
            bool on = ((t / 140) % 2) == 0;
            setAllRgb(on ? g_r : 0, on ? g_g : 0, on ? g_b : 0);
            break;
        }
        case FX_CHASE: {
            uint8_t lead = (uint8_t)((t / 90) % 12);
            for (uint8_t i = 0; i < 12; ++i) {
                uint8_t d = (uint8_t)((i + 12 - lead) % 12);
                uint8_t k = (uint8_t)(255 / (1 + d * 2));
                M5StackChan.setRgbColor(i, (uint8_t)(g_r * k / 255),
                                           (uint8_t)(g_g * k / 255),
                                           (uint8_t)(g_b * k / 255));
            }
            M5StackChan.refreshRgb();
            break;
        }
        case FX_NONE:
        default:
            return;   /* LEDs are switched off once, in apply() */
    }
}

static void apply(const DirectorPacket& p) {
    if (p.type == MSG_PING || p.type == MSG_ACK) return;  /* heartbeat only */
    Serial.printf("[actor] RX type=%d face=%d fx=%d audioId=%u target=%d\n",
                  p.type, p.face, p.fx, p.audioId, p.targetId);
    g_lastActivityMs = millis();

    if (p.face != FACE_KEEP && p.face < FACE_COUNT) g_face = p.face;

    if (p.fx != FX_KEEP && p.fx <= FX_CHASE) {
        g_fx = p.fx;
        g_r = p.fxR; g_g = p.fxG; g_b = p.fxB;
        g_fxStartMs = millis();
        if (g_fx == FX_SOLID) setAllRgb(g_r, g_g, g_b);
        if (g_fx == FX_NONE)  setAllRgb(0, 0, 0);
    }

    /* Head pose: MSG_MACRO / MSG_MOTION / MSG_AUDIO / MSG_TEXT all may carry it */
    int16_t pitch = constrain((int)p.pitch, PITCH_MIN, PITCH_MAX);
    int16_t yaw   = constrain((int)p.yaw,   YAW_MIN,   YAW_MAX);
    if (p.type != MSG_TEXT) {
        M5StackChan.Motion.move(yaw, pitch, constrain((int)p.speed, 50, 1000));
    }

    if (p.textLen && p.text[0]) {
        size_t n = min((size_t)p.textLen, (size_t)DIRECTOR_MAX_TEXT);
        memcpy(g_subtitle, p.text, n);
        g_subtitle[n] = '\0';
        g_subtitleVisible = true;
        g_subtitleUntilMs = millis() + (uint32_t)p.durationMs;
    } else if (p.type == MSG_TEXT) {
        g_subtitleVisible = false;
    }

    if (p.type == MSG_AUDIO && p.audioId) {
        g_face = FACE_TALK;
        /* De-duplicate only against the clip that is CURRENTLY the finished
         * one. A time window is unsafe: after a console reboot a reused id
         * could either be swallowed or replay stale audio. A genuinely new
         * clip resets clipPlayed() in putChunk(), so this check is exact. */
        static uint16_t lastPlayedId = 0;
        if (p.audioId == lastPlayedId && audio::clipPlayed()) {
            sendClipReply(MSG_AUDIO_DONE, p.audioId, nullptr, 0);
            return;
        }

#if VOICE_DIRECT
        /* Not all slices made it over the lossy broadcast link. Ask for just
         * the missing ones instead of showing "audio failed" and giving up. */
        if (!audio::clipComplete(p.audioId)) {
            uint8_t bm[DIRECTOR_NACK_BYTES];
            uint8_t n = audio::missingBitmap(bm, sizeof(bm));
            Serial.printf("[actor] clip #%u %u/%u -> NACK %u bytes\n",
                          p.audioId, audio::clipReceived(), audio::clipTotal(), n);
            sendClipReply(MSG_AUDIO_NACK, p.audioId, bm, n);
            return;
        }
        /* fxR carries the voice-effect index on MSG_AUDIO (the LED FX field
         * is FX_KEEP on this packet, so fxR is otherwise unused). */
        bool ok = audio::finishClip(p.audioId, (uint8_t)p.fxR);
#else
        bool ok = audio::fetchAndPlay(p.audioId, p.audioMs);
#endif
        if (ok) {
            lastPlayedId = p.audioId;
            sendClipReply(MSG_AUDIO_DONE, p.audioId, nullptr, 0);
        } else {
            uint8_t bm[DIRECTOR_NACK_BYTES];
            uint8_t n = audio::missingBitmap(bm, sizeof(bm));
            sendClipReply(MSG_AUDIO_NACK, p.audioId, bm, n);
        }
    }
}

static void tick() {
    uint32_t now = millis();

    static uint32_t lastRxTotal = 0;
    if (g_rxTotal != lastRxTotal) {
        lastRxTotal = g_rxTotal;
        /* During a clip burst, printing one line per slice at 115200 baud
         * floods the UART and starves the main loop (which must service the
         * mailbox and send the NACK/DONE). Only log every 64th slice. */
        bool bulk = (g_rxLastType == MSG_AUDIO_CHUNK);
        if (bulk) {
            if ((g_rxTotal & 63) == 0)
                Serial.printf("[actor] audio rx=%u slices=%u/%u\n",
                              g_rxTotal, audio::clipReceived(), audio::clipTotal());
        } else if (g_rxLastType != MSG_PING || g_rxLastReject != 0) {
            Serial.printf("[actor] rx#%u type=%d len=%d reject=%d cmds=%u bad=%u\n",
                          g_rxTotal, g_rxLastType, g_rxLastLen, g_rxLastReject,
                          g_rxCmdCount, g_rxRejected);
        }
    }

    if (g_ackNeeded) {
        g_ackNeeded = false;
        sendAck(g_ackSeq);
    }
    if (g_hasPending) {
        g_hasPending = false;
        apply(g_pending);
    }

    audio::tick();
    updateRgb(now);

    if (g_subtitleVisible && now > g_subtitleUntilMs) g_subtitleVisible = false;
    if (g_face != FACE_NEUTRAL && !audio::playing() &&
        (now - g_lastActivityMs) > IDLE_FACE_TIMEOUT_MS) {
        g_face = FACE_NEUTRAL;
    }

    /* The face is a continuously animated renderer now, backed by a PSRAM
     * double buffer: expressions morph, eyes blink, the head "breathes".
     * The old dirty check skipped repaints whenever nothing changed - that
     * removed the flicker but also froze the face completely. Frame pacing
     * lives here so the audio amplitude is sampled at the same 25 fps. */
    /* Full speed while a morph / speech / caption is in progress; ease off
     * when idle and throttle hard during an audio slice burst. The face still
     * breathes and blinks at 12 fps, which is plenty for a 2 px float. */
    uint32_t frameMs = FACE_FRAME_MS;
    if (now - g_lastChunkMs < 400) frameMs = 100;
    else if (!audio::playing() && !g_subtitleVisible &&
             (now - g_lastActivityMs) > 1500) frameMs = 80;
    if (now - g_lastFaceMs >= frameMs) {
        g_lastFaceMs = now;
        uint8_t mouth = audio::playing() ? audio::mouthLevel() : 0;
        if (!audio::playing() && g_face == FACE_TALK && g_subtitleVisible) {
            mouth = ((now / 160) % 2) ? 55 : 12;   /* slow silent "typing" mouth */
        }
        face::tick(now, g_face, mouth, g_subtitle, g_subtitleVisible);
    }
}

static void begin() {
    face::begin();
    audio::begin();
    setAllRgb(0, 0, 0);
    g_lastActivityMs = millis();
    g_fxStartMs = millis();
}

}  // namespace actor
