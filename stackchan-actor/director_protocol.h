/*
 * director_protocol.h
 * Shared wire format for the StackChan Director project.
 *
 * MASTER COPY. A byte-identical copy lives inside each sketch folder, because
 * the Arduino IDE does not package parent-directory includes. After editing,
 * sync it:
 *   cp shared/director_protocol.h cardputer-director/
 *   cp shared/director_protocol.h stackchan-actor/
 * Both ends must always be compiled with exactly the same version.
 *
 * Transport: native ESP-NOW (Arduino-ESP32), broadcast, no router required.
 * Audio is beamed directly as MSG_AUDIO_CHUNK slices - no PC, no HTTP.
 * A small ARQ handshake (NACK bitmap / DONE ack) makes the lossy broadcast
 * link reliable and lets the director report a truthful "played" status.
 * The legacy bridge (bridge/bridge.py) is still available for cloud TTS/LLM.
 */
#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#define DIRECTOR_MAGIC        0x43484452u  /* "CHDR" */
#define DIRECTOR_VERSION      1u
#define DIRECTOR_MAX_TEXT     177
#define DIRECTOR_AUDIO_CHUNK  DIRECTOR_MAX_TEXT  /* PCM bytes per ESP-NOW slice */
#define DIRECTOR_BROADCAST_ID 0u           /* targetId 0 = all receivers */
/* A NACK carries a 1-bit-per-slice missing map in text[]. 177 bytes holds
 * 1416 slices, far more than the ~272 slices of a 3 s @8 kHz clip. */
#define DIRECTOR_NACK_BYTES   128
#define DIRECTOR_MAX_SLICES   (DIRECTOR_NACK_BYTES * 8)
/* The 2.4 GHz channel is configured per-device in each config.h
 * (DIRECTOR_WIFI_CHANNEL) - both ends must use the same value. */

/* Message kinds */
enum DirectorMsgType : uint8_t {
    MSG_MACRO  = 0x01,  /* face + head pose + RGB effect, one key = one packet  */
    MSG_TEXT   = 0x02,  /* teleprompter / danmaku text                          */
    MSG_AUDIO  = 0x03,  /* "audio #id is ready, go fetch and perform it"        */
    MSG_MOTION = 0x04,  /* head pose only (reserved for joystick bridging)      */
    MSG_PING   = 0x05,
    MSG_ACK    = 0x06,
    /* One slice of raw int16 PCM. Field reuse on this type:
     *   audioId    = clip id          durationMs = chunk index
     *   audioMs    = total chunks     textLen    = valid bytes in text[]
     *   text[]     = PCM bytes (no WAV header; actor builds one locally)      */
    MSG_AUDIO_CHUNK = 0x07,
    /* Actor -> director. MSG_AUDIO_NACK: audioId = clip id, text[] = bitmap
     * of missing slice indices (bit i of byte i/8), textLen = bitmap bytes.
     * MSG_AUDIO_DONE: audioId = clip id, playback started successfully. */
    MSG_AUDIO_NACK  = 0x08,
    MSG_AUDIO_DONE  = 0x09,
};

/* Faces are drawn locally by stackchan-actor/face.h - no image assets needed */
enum FaceId : uint8_t {
    FACE_NEUTRAL = 0, FACE_HAPPY,   FACE_LAUGH,   FACE_SAD,
    FACE_CRY,         FACE_ANGRY,   FACE_SURPRISED, FACE_SHOCK,
    FACE_LOVE,        FACE_WINK,    FACE_SLEEPY,  FACE_DIZZY,
    FACE_COOL,        FACE_CONFUSED, FACE_SHY,    FACE_TALK,
    FACE_COUNT
};

/* LED animations */
enum FxId : uint8_t {
    FX_NONE = 0, FX_SOLID, FX_BREATH, FX_RAINBOW, FX_FLASH, FX_CHASE
};

/* "leave current face / LED state untouched" sentinels */
#define FACE_KEEP 0xFFu
#define FX_KEEP   0xFFu

/*
 * Fixed-size packed packet: 208 bytes < ESP_NOW_MAX_DATA_LEN (250).
 * Angles use the StackChan-BSP convention: 10 units = 1 degree.
 *   yaw   : -1280 .. 1280  (-128 .. 128 deg)
 *   pitch :     0 ..  900  (   0 ..  90 deg) -- keep 50..850 in practice
 *   speed :     0 .. 1000
 */
struct __attribute__((packed)) DirectorPacket {
    uint32_t magic;
    uint8_t  version;
    uint8_t  type;
    uint16_t seq;
    uint8_t  targetId;
    uint8_t  face;
    uint8_t  fx;
    uint8_t  fxR, fxG, fxB;
    int16_t  yaw;
    int16_t  pitch;
    uint16_t speed;
    uint16_t durationMs;
    uint16_t audioId;
    uint16_t audioMs;
    uint8_t  textLen;
    char     text[DIRECTOR_MAX_TEXT];
    uint32_t crc;
};

static_assert(sizeof(DirectorPacket) == 208, "DirectorPacket size changed - update both ends");

/* FNV-1a over every byte preceding the crc field */
static inline uint32_t director_crc(const DirectorPacket& p) {
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(&p);
    size_t len = offsetof(DirectorPacket, crc);
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; ++i) {
        h ^= bytes[i];
        h *= 16777619u;
    }
    return h;
}

static inline void director_init(DirectorPacket& p, uint8_t type, uint16_t seq) {
    memset(&p, 0, sizeof(p));
    p.magic     = DIRECTOR_MAGIC;
    p.version   = DIRECTOR_VERSION;
    p.type      = type;
    p.seq       = seq;
    p.targetId  = DIRECTOR_BROADCAST_ID;
    p.speed     = 500;
    p.durationMs = 2500;
    p.pitch     = 450;   /* mid position, safely inside 5..85 deg */
}

static inline void director_finish(DirectorPacket& p) {
    p.crc = director_crc(p);
}

static inline bool director_valid(const DirectorPacket& p, size_t len) {
    if (len != sizeof(DirectorPacket)) return false;
    if (p.magic != DIRECTOR_MAGIC) return false;
    if (p.version != DIRECTOR_VERSION) return false;
    if (p.textLen > DIRECTOR_MAX_TEXT) return false;
    if (p.crc != director_crc(p)) return false;
    /* Angle clamping is done on the actor side (actor::apply), where the
     * servo limits from config.h are available. This stays a pure validator. */
    return true;
}

/* Broadcast peer address used by both ends */
static const uint8_t DIRECTOR_BROADCAST_MAC[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

static inline const char* face_name(uint8_t f) {
    static const char* names[] = {
        "NEUTRAL", "HAPPY", "LAUGH", "SAD", "CRY", "ANGRY", "SURPRISED",
        "SHOCK", "LOVE", "WINK", "SLEEPY", "DIZZY", "COOL", "CONFUSED",
        "SHY", "TALK"
    };
    return (f < FACE_COUNT) ? names[f] : "?";
}

static inline const char* fx_name(uint8_t f) {
    static const char* names[] = {"NONE", "SOLID", "BREATH", "RAINBOW", "FLASH", "CHASE"};
    return (f <= FX_CHASE) ? names[f] : "?";
}
