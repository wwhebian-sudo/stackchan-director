/*
 * transport.h - ESP-NOW transport for the director console.
 *
 * Handles Arduino-ESP32 2.x and 3.x callback signatures, broadcast peer
 * setup, sequencing, CRC sealing and ACK-based link monitoring.
 */
#pragma once

#include <Arduino.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include "director_protocol.h"
#include "config.h"

#ifndef ESP_ARDUINO_VERSION_MAJOR
#define ESP_ARDUINO_VERSION_MAJOR 2
#endif

namespace transport {

static volatile bool     s_sendOk    = false;
static volatile bool     s_txDone    = true;   /* bulk-send flow control */
static volatile uint32_t s_lastAckMs = 0;
static volatile uint16_t s_lastAckSeq = 0;
static volatile uint32_t s_ackCount  = 0;
static volatile uint32_t s_ackBitmap = 0;  /* ACK seen, indexed by seq & 31 */
static uint16_t s_seq = 0;
static bool     s_ready = false;

/* ---- Audio ARQ replies (actor -> director) ------------------------------
 * MSG_AUDIO_NACK carries a bitmap of missing slices; MSG_AUDIO_DONE confirms
 * the clip was assembled and playback started. Both are filled in by the
 * Wi-Fi callback and consumed by the blocking record/beam routine. */
static volatile uint16_t s_replyClipId = 0;
static volatile bool     s_replyArmed  = false;
static volatile uint8_t  s_replyType   = 0;   /* 0 | MSG_AUDIO_NACK | MSG_AUDIO_DONE */
static volatile uint8_t  s_replyLen    = 0;
static uint8_t           s_replyBitmap[DIRECTOR_NACK_BYTES];

static void onRecvCommon(const uint8_t* data, int len) {
    if (len != (int)sizeof(DirectorPacket)) return;
    DirectorPacket p;
    memcpy(&p, data, sizeof(p));
    if (p.magic != DIRECTOR_MAGIC || p.version != DIRECTOR_VERSION) return;
    if (p.crc != director_crc(p)) return;

    if (p.type == MSG_ACK) {
        s_lastAckMs  = millis();
        s_lastAckSeq = p.seq;
        s_ackCount++;
        s_ackBitmap |= (1u << (p.seq & 31));
        return;
    }
    if ((p.type == MSG_AUDIO_NACK || p.type == MSG_AUDIO_DONE) &&
        s_replyArmed && p.audioId == s_replyClipId && !s_replyType) {
        uint8_t n = min((uint8_t)p.textLen, (uint8_t)DIRECTOR_NACK_BYTES);
        if (n) memcpy(s_replyBitmap, p.text, n);
        s_replyLen  = n;
        s_replyType = p.type;
    }
    /* No I/O here: this runs in the Wi-Fi/IPC callback context, whose stack
     * is small once STA is associated. Printing is done from loop() instead. */
}

#if ESP_ARDUINO_VERSION_MAJOR >= 3
static void onSent(const wifi_tx_info_t*, esp_now_send_status_t st) {
    s_sendOk = (st == ESP_NOW_SEND_SUCCESS);
    s_txDone = true;
}
static void onRecv(const esp_now_recv_info_t*, const uint8_t* data, int len) {
    onRecvCommon(data, len);
}
#else
static void onSent(const uint8_t*, esp_now_send_status_t st) {
    s_sendOk = (st == ESP_NOW_SEND_SUCCESS);
    s_txDone = true;
}
static void onRecv(const uint8_t*, const uint8_t* data, int len) {
    onRecvCommon(data, len);
}
#endif

static bool begin() {
    WiFi.mode(WIFI_STA);
    WiFi.disconnect(false, false);

    /* Standalone: never associate with an AP. Both ends use the same fixed
     * channel, so there is no SSID/password, no DHCP wait and no router. */
    const uint8_t ch = DIRECTOR_WIFI_CHANNEL;
#if USE_BRIDGE
    /* Legacy HTTP fallback only: join an AP to auto-follow its channel. */
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
    uint32_t t0 = millis();
    while (WiFi.status() != WL_CONNECTED && (millis() - t0) < 12000) delay(200);
#endif
    /* Modem sleep makes the radio doze between DTIM beacons. During a 2 s
     * burst of ESP-NOW slices that alone dropped ~88% of the frames. Keep the
     * receiver awake for the whole session. */
    esp_wifi_set_ps(WIFI_PS_NONE);

    /* No STA association here, so setting the channel is safe (the IPC
     * stack-canary crash only happened while an AP was associated). */
    esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE);
    Serial.printf("[director] standalone espnow channel=%d (no AP)\n", ch);

    if (esp_now_init() != ESP_OK) return false;
    esp_wifi_set_ps(WIFI_PS_NONE);   /* some cores reset PS inside esp_now_init */
    esp_now_register_send_cb(onSent);
    esp_now_register_recv_cb(onRecv);

    esp_now_peer_info_t peer;
    memset(&peer, 0, sizeof(peer));
    memcpy(peer.peer_addr, DIRECTOR_BROADCAST_MAC, 6);
    peer.channel = ch;
    peer.ifidx   = WIFI_IF_STA;
    peer.encrypt = false;
    esp_now_add_peer(&peer);   /* ESP_ERR_ESPNOW_EXIST is fine */

    s_ready = true;
    return true;
}

static bool send(DirectorPacket& p) {
    if (!s_ready) return false;
    p.seq = ++s_seq;
    director_finish(p);
    return esp_now_send(DIRECTOR_BROADCAST_MAC,
                        reinterpret_cast<const uint8_t*>(&p),
                        sizeof(p)) == ESP_OK;
}

/* Blocking variant used when beaming a whole clip. esp_now_send() is
 * asynchronous: queueing ~500 packets back to back overruns the Wi-Fi task
 * and drops most of them. Wait for the send callback before the next slice.
 * The callback runs in the Wi-Fi task, so this only touches a volatile flag
 * -- never print from here, and never call it from a callback. */
static bool sendRaw(DirectorPacket& p, uint32_t timeoutMs = 15) {
    if (!s_ready) return false;
    p.seq = ++s_seq;
    director_finish(p);
    s_txDone = false;
    if (esp_now_send(DIRECTOR_BROADCAST_MAC,
                     reinterpret_cast<const uint8_t*>(&p), sizeof(p)) != ESP_OK) {
        s_txDone = true;
        return false;
    }
    uint32_t t0 = millis();
    while (!s_txDone && (millis() - t0) < timeoutMs) delayMicroseconds(150);
    bool done = s_txDone;
    delayMicroseconds(200);       /* breathing room for the receiver task */
    return done;
}

/* ---- clip-reply API used by voice::recordAndBeam ------------------------ */
static void armReply(uint16_t clipId) {
    s_replyClipId = clipId;
    s_replyType   = 0;
    s_replyLen    = 0;
    s_replyArmed  = true;
}
static void disarmReply() { s_replyArmed = false; s_replyType = 0; }
/* Blocking wait for one NACK/DONE. Returns 0 on timeout. */
static uint8_t waitReply(uint32_t timeoutMs) {
    uint32_t t0 = millis();
    while ((millis() - t0) < timeoutMs) {
        if (s_replyType) {
            uint8_t t = s_replyType;
            s_replyType = 0;               /* re-arm for the next round */
            return t;
        }
        delay(2);
    }
    return 0;
}
static const uint8_t* replyBitmap() { return s_replyBitmap; }
static uint8_t        replyLen()    { return s_replyLen; }

/* Re-transmit one missing slice. Still flow-controlled: queueing hundreds of
 * frames back to back would reproduce exactly the loss we are repairing. */
static bool sendNow(DirectorPacket& p) {
    bool ok = sendRaw(p);
    delay(2);
    return ok;
}

static void ping(uint8_t targetId = DIRECTOR_BROADCAST_ID) {
    DirectorPacket p;
    director_init(p, MSG_PING, 0);
    p.targetId = targetId;
    p.face     = FACE_KEEP;   /* a heartbeat must never alter the performance */
    p.fx       = FX_KEEP;
    send(p);
}

static bool     linkAlive()  { return s_lastAckMs && (millis() - s_lastAckMs) < LINK_TIMEOUT_MS; }
static uint32_t lastAckAge() { return s_lastAckMs ? (millis() - s_lastAckMs) : 0xFFFFFFFFu; }
static bool     lastSendOk() { return s_sendOk; }
static uint16_t lastAckSeq() { return s_lastAckSeq; }
static uint32_t ackCount()   { return s_ackCount; }
static bool     ackSeen(uint16_t seq) { return (s_ackBitmap & (1u << (seq & 31))) != 0; }
static uint16_t nextSeq()    { return s_seq + 1; }
static bool     ready()      { return s_ready; }

static bool     wifiConnected() { return WiFi.status() == WL_CONNECTED; }
static String   localIP()       { return WiFi.localIP().toString(); }

}  // namespace transport
