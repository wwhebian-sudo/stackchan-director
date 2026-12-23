/*
 * config.h - StackChan (actor) settings
 * Keep these values consistent with the Cardputer side.
 */
#pragma once

#define DIRECTOR_WIFI_CHANNEL   6      /* must equal the Cardputer's value */
#define ACTOR_ID                1      /* receiver ID; 0 is reserved for broadcast */

/* Legacy PC-bridge path (only with VOICE_DIRECT=0). Keep 0: no AP, no IP,
 * no credentials - everything runs over ESP-NOW on the fixed channel above. */
#define USE_BRIDGE             0

/* Must match cardputer-director/config.h.
 * 1 = receive PCM slices over ESP-NOW, run the voice FX here in PSRAM, play
 *     from memory. No PC needed.
 * 0 = legacy HTTP fetch from bridge/bridge.py. */
#define VOICE_DIRECT           1
#define DIRECT_SAMPLE_RATE     8000

#if USE_BRIDGE
/* Fill in ONLY if you explicitly re-enable the legacy HTTP bridge. */
#define WIFI_SSID              ""
#define WIFI_PASSWORD          ""
#define BRIDGE_HOST            "127.0.0.1"
#define BRIDGE_PORT            8765
#endif

/* One PSRAM arena shared by playback and the local FX DSP:
 *   44 B WAV header + 48 KB PCM (3 s @8 kHz) + scratch/accumulator workspace.
 * CoreS3 has 8 MB PSRAM, so 400 KB costs nothing and avoids malloc churn. */
#define AUDIO_MAX_BYTES        400000

#define SERIAL_BAUD            115200
#define IDLE_FACE_TIMEOUT_MS   12000   /* revert to neutral when idle */

/* Servo safety (StackChan-BSP angles are in 0.1 degree) */
#define PITCH_MIN              50
#define PITCH_MAX              850
#define YAW_MIN               -1280
#define YAW_MAX                1280

/* Official BSP examples call setRotation(1) when the panel reports portrait:
 * rotation 1 = upright 320x240 landscape, which matches the 320x240 design
 * canvas 1:1. Rotation 3 = same but upside-down. Rotation 0/2 report 240x320
 * and physically rotate the image 90 degrees, so the face lies on its side.
 * Send 0..3 over USB serial (115200) to try them live without reflashing. */
#define FACE_ROTATION           1
