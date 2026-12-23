/*
 * config.h - Cardputer ADV (director console) settings
 * Edit this file before flashing. Keep DIRECTOR_* in shared/director_protocol.h
 * identical on both devices.
 */
#pragma once

/* ---- ESP-NOW / Wi-Fi ---------------------------------------------------- */
/* Standalone: both ends sit on this FIXED 2.4 GHz channel. No AP, no IP,
 * no credentials. If you change it, change stackchan-actor/config.h too. */
#define DIRECTOR_WIFI_CHANNEL   6

/* Legacy PC-bridge path (only meaningful with VOICE_DIRECT=0). Keep 0:
 * the normal path is 100% ESP-NOW and must not contain Wi-Fi credentials. */
#define USE_BRIDGE             0

#if USE_BRIDGE
/* Fill in ONLY if you explicitly re-enable the legacy HTTP bridge. */
#define WIFI_SSID              ""
#define WIFI_PASSWORD          ""
#define BRIDGE_HOST            "127.0.0.1"
#define BRIDGE_PORT            8765
#endif

/* ---- Behaviour ---------------------------------------------------------- */
#define DEFAULT_TARGET_ID      0       /* 0 = broadcast to every StackChan */
#define DEFAULT_SPEED_STEP     100     /* '-' / '=' adjust motion speed */
#define PING_INTERVAL_MS       4000
#define LINK_TIMEOUT_MS        12000   /* show "OFFLINE" after no ACK */
#define SERIAL_BAUD            115200

/* ---- Voice capture (AI ventriloquism) ----------------------------------- */
#define RECORD_SAMPLE_RATE     16000
#define RECORD_SECONDS         3
#define RECORD_CHUNK_SAMPLES   256
#define VOICE_PITCH_MODE       "robot"  /* robot | chipmunk | deep | echo */

/* 1 = standalone: beam raw PCM over ESP-NOW, StackChan does the voice FX
 *     locally. No PC, no bridge process, no HTTP dependency at all.
 * 0 = legacy: POST the WAV to bridge/bridge.py and fetch it back over HTTP.
 * Both ends must use the same setting. */
#define VOICE_DIRECT           1
#define DIRECT_SAMPLE_RATE     8000    /* 2:1 decimation of RECORD_SAMPLE_RATE */

/* For the tiny 240x135 LCD */
#define LCD_ROTATION           1
