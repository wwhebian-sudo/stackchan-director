/*
 * macros.h - the 56-key "director console" macro table.
 *
 * One key = one packet = one complete performance beat:
 *   face + head pose + RGB effect + duration
 *
 * Keys used here are the *plain* (unshifted) characters that
 * Keyboard_Class::KeysState.word delivers. Shift variants are folded
 * to lowercase in find_macro().
 */
#pragma once

#include <stdint.h>
#include <ctype.h>
#include "director_protocol.h"

struct Macro {
    char        key;
    const char* label;      /* short Chinese label for the tiny LCD */
    FaceId      face;
    FxId        fx;
    uint8_t     r, g, b;
    int16_t     yaw;        /* 0.1 deg */
    int16_t     pitch;      /* 0.1 deg, keep 50..850 */
    uint16_t    speed;      /* 0..1000 */
    uint16_t    durationMs;
};

/* Row 1: pure emotions */
static const Macro MACRO_ROW1[] = {
    {'1', "开心",  FACE_HAPPY,     FX_BREATH, 180, 160,  20,    0, 450, 500, 2600},
    {'2', "大笑",  FACE_LAUGH,     FX_FLASH,  180, 100,   0,    0, 700, 700, 2600},
    {'3', "难过",  FACE_SAD,       FX_BREATH,  20,  60, 180,    0, 200, 350, 3000},
    {'4', "哭泣",  FACE_CRY,       FX_BREATH,  20,  40, 180,    0, 120, 300, 3200},
    {'5', "生气",  FACE_ANGRY,     FX_FLASH,  180,  20,  20,    0, 650, 850, 2200},
    {'6', "惊讶",  FACE_SURPRISED, FX_FLASH,  180, 180, 180,    0, 720, 800, 1800},
    {'7', "震惊",  FACE_SHOCK,     FX_FLASH,  180, 180, 180,    0, 780, 900, 1600},
    {'8', "爱心",  FACE_LOVE,      FX_BREATH, 180,  40, 110,  250, 480, 450, 3200},
    {'9', "眨眼",  FACE_WINK,      FX_CHASE,  180, 160,  20, -300, 500, 500, 2200},
    {'0', "酷",    FACE_COOL,      FX_CHASE,   60,  40, 180,    0, 450, 400, 3000},
};

/* Row 2: "look" gestures */
static const Macro MACRO_ROW2[] = {
    {'q', "看左",  FACE_CONFUSED,  FX_SOLID,   70,  70,  90,  -900, 450, 500, 2600},
    {'w', "抬头",  FACE_SURPRISED, FX_SOLID,  120, 120, 140,     0, 800, 600, 2400},
    {'e', "看右",  FACE_HAPPY,     FX_SOLID,   90, 120,  70,   900, 450, 500, 2600},
    {'r', "低头",  FACE_SAD,       FX_SOLID,   60,  80, 120,     0, 100, 450, 2600},
    {'t', "左倾",  FACE_WINK,      FX_CHASE,  160, 120,  20,  -450, 320, 450, 2200},
    {'y', "右倾",  FACE_COOL,      FX_CHASE,   20, 120, 160,   450, 320, 450, 2200},
    {'u', "左转",  FACE_DIZZY,     FX_RAINBOW, 60,  40, 180, -1280, 500, 900, 3200},
    {'i', "右转",  FACE_DIZZY,     FX_RAINBOW, 60,  40, 180,  1280, 500, 900, 3200},
    {'o', "归位",  FACE_NEUTRAL,   FX_NONE,     0,   0,   0,     0, 450, 400, 2000},
    {'p', "摇头",  FACE_SHOCK,     FX_FLASH,  180,  60,  20,   600, 450, 950, 2200},
};

/* Row 3: light desk */
static const Macro MACRO_ROW3[] = {
    {'a', "红色",  FACE_ANGRY,  FX_SOLID,   180,  20,  20,    0, 450, 400, 2600},
    {'s', "绿色",  FACE_HAPPY,  FX_SOLID,    20, 180,  40,    0, 450, 400, 2600},
    {'d', "蓝色",  FACE_NEUTRAL,FX_SOLID,    20,  60, 180,    0, 450, 400, 2600},
    {'f', "彩虹",  FACE_LAUGH,  FX_RAINBOW,   0,   0,   0,    0, 450, 500, 4000},
    {'g', "粉色",  FACE_LOVE,   FX_BREATH,  180,  40, 110,    0, 450, 400, 3200},
    {'h', "闪光",  FACE_SHOCK,  FX_FLASH,   180, 180, 180,    0, 450, 500, 1800},
    {'j', "追逐",  FACE_COOL,   FX_CHASE,    20, 160, 160,    0, 450, 500, 3200},
    {'k', "熄灯",  FACE_SLEEPY, FX_NONE,      0,   0,   0,    0, 300, 250, 4000},
    {'l', "慢彩",  FACE_HAPPY,  FX_RAINBOW,   0,   0,   0,    0, 450, 250, 4000},
};

/* Row 4: combos / big beats */
static const Macro MACRO_ROW4[] = {
    {'z', "左哭",  FACE_CRY,       FX_BREATH,  20,  40, 180, -1000, 150, 500, 3400},
    {'x', "右笑",  FACE_LAUGH,     FX_FLASH,  180, 100,   0,  1000, 700, 700, 2800},
    {'c', "困惑",  FACE_CONFUSED,  FX_CHASE,  120,  90, 150,  -200, 600, 700, 2600},
    {'v', "点头",  FACE_HAPPY,     FX_BREATH, 180, 160,  20,     0, 200, 850, 2200},
    {'b', "害羞",  FACE_SHY,       FX_BREATH, 180,  60,  90,   100, 200, 350, 3000},
    {'n', "睡觉",  FACE_SLEEPY,    FX_NONE,     0,   0,   0,     0, 150, 250, 4500},
    {'m', "眩晕",  FACE_DIZZY,     FX_RAINBOW, 60,  40, 180,   300, 550, 850, 3400},
};

static const Macro* const ALL_MACRO_ROWS[] = {MACRO_ROW1, MACRO_ROW2, MACRO_ROW3, MACRO_ROW4};
static const uint8_t ALL_MACRO_SIZES[] = {
    sizeof(MACRO_ROW1)/sizeof(Macro), sizeof(MACRO_ROW2)/sizeof(Macro),
    sizeof(MACRO_ROW3)/sizeof(Macro), sizeof(MACRO_ROW4)/sizeof(Macro)
};

static inline const Macro* find_macro(char c) {
    char k = (char)tolower((int)c);
    for (uint8_t row = 0; row < 4; ++row) {
        for (uint8_t i = 0; i < ALL_MACRO_SIZES[row]; ++i) {
            if (ALL_MACRO_ROWS[row][i].key == k) return &ALL_MACRO_ROWS[row][i];
        }
    }
    return nullptr;
}

static inline uint8_t macro_count() {
    uint8_t n = 0;
    for (uint8_t row = 0; row < 4; ++row) n += ALL_MACRO_SIZES[row];
    return n;
}

/* Fine head nudges: ';' up, '.' down, ',' left, '/' right */
static inline bool is_nudge_key(char c) {
    return c == ';' || c == '.' || c == ',' || c == '/';
}
