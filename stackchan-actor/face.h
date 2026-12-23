/*
 * face.h - smooth procedural face renderer for the StackChan face panel.
 *
 * Design notes (2026-12-08 rewrite)
 * ---------------------------------
 * The old renderer drew 16 hard-coded pictures out of fillRect / 3-segment
 * polylines and switched between them instantly, so the face looked stiff and
 * stayed perfectly still. This version instead animates a small set of
 * continuous parameters:
 *
 *   - every expression is a TARGET parameter set; each frame eases the current
 *     set toward it, so expressions morph into one another (~300 ms),
 *   - eyes / brows / mouth are quadratic Bezier curves stroked with
 *     LovyanGFX's anti-aliased round-capped drawWideLine(), plus a soft outer
 *     glow pass. Closed eyes are curved, not rectangular,
 *   - idle life: random blinks, a slow breathing float and wandering gaze,
 *   - speaking mouth is low-pass filtered instead of jumping per audio window,
 *   - a PSRAM LGFX_Sprite acts as a full-frame back buffer: we draw off-screen
 *     and push once, which removes the erase/redraw flicker that would
 *     otherwise appear as soon as the face starts moving.
 *
 * Coordinates use a 320x240 design canvas and are scaled to whatever the
 * panel reports after setRotation(). Rotation 1 (official BSP example) gives
 * an exact 1:1 mapping. Send 0..3 over USB serial to try rotations live.
 */
#pragma once

#include <Arduino.h>
#include <M5Unified.h>
#include <M5GFX.h>
#include <M5StackChan.h>
#include <esp_heap_caps.h>
#include <esp_random.h>
#include <math.h>
#include <string.h>
#include "config.h"
#include "director_protocol.h"

#ifndef FACE_ROTATION
#define FACE_ROTATION 1
#endif
/* 25 fps is smooth enough for a face and leaves plenty of CPU for ESP-NOW. */
#ifndef FACE_FRAME_MS
#define FACE_FRAME_MS 40
#endif
/* Exponential easing time constant. ~3 tau = ~300 ms to settle. */
#ifndef FACE_MORPH_TAU
#define FACE_MORPH_TAU 100.0f
#endif
#define FACE_BLINK_MS  155

namespace facecol {

static inline constexpr uint16_t RGB(uint8_t r, uint8_t g, uint8_t b) {
    return ((uint16_t)(r & 0xF8) << 8) | ((uint16_t)(g & 0xFC) << 3) | (b >> 3);
}
/* A very dark blue-black reads softer on the glossy panel than pure black. */
static constexpr uint16_t BG     = RGB(7, 11, 20);
static constexpr uint16_t GLOW   = RGB(28, 52, 82);
static constexpr uint16_t INK    = RGB(224, 242, 255);
static constexpr uint16_t PUPIL  = RGB(14, 24, 42);
static constexpr uint16_t HI     = RGB(255, 255, 255);
static constexpr uint16_t BLUSH  = RGB(255, 122, 158);
static constexpr uint16_t RED    = RGB(255, 96, 96);
static constexpr uint16_t CYAN   = RGB(120, 226, 255);
static constexpr uint16_t YELLOW = RGB(255, 220, 130);
static constexpr uint16_t SUBBG  = RGB(12, 22, 38);

}  // namespace facecol

namespace face {

static lgfx::v1::LGFX_Device* disp = nullptr;
static lgfx::v1::LGFX_Sprite* spr = nullptr;
static lgfx::v1::LovyanGFX*   out = nullptr;
static uint8_t*  bgBuf   = nullptr;
static uint32_t  bgLen   = 0;
static float kW = 1.0f, kH = 1.0f, kR = 1.0f;
static int   VW = 320, VH = 240;
/* Breathing offset applied to the face only - the subtitle bar stays put. */
static float g_dx = 0, g_dy = 0;

static inline float clampf(float v, float a, float b) {
    return v < a ? a : (v > b ? b : v);
}
static inline int X(float v)  { return (int)((v + g_dx) * kW); }
static inline int Y(float v)  { return (int)((v + g_dy) * kH); }
static inline int DX(float v) { int r = (int)(v * kW); return r < 1 ? 1 : r; }
static inline int DY(float v) { int r = (int)(v * kH); return r < 1 ? 1 : r; }
static inline int R(float v)  { int r = (int)(v * kR); return r < 1 ? 1 : r; }

/* RGB565 blend: t=0 -> a, t=1 -> b. Used for glow / fade in-out. */
static inline uint16_t blend(uint16_t a, uint16_t b, float t) {
    t = clampf(t, 0.0f, 1.0f);
    int ar = ((a >> 11) & 31) << 3, ag = ((a >> 5) & 63) << 2, ab = (a & 31) << 3;
    int br = ((b >> 11) & 31) << 3, bg = ((b >> 5) & 63) << 2, bb = (b & 31) << 3;
    return facecol::RGB((uint8_t)(ar + (br - ar) * t),
                        (uint8_t)(ag + (bg - ag) * t),
                        (uint8_t)(ab + (bb - ab) * t));
}
static inline uint16_t fade(uint16_t c, float a) { return blend(facecol::BG, c, a); }

/* ---- drawing helpers --------------------------------------------------- */
static inline void ellipse(float x, float y, float rx, float ry, uint16_t c) {
    out->fillEllipse(X(x), Y(y), R(rx), R(ry), c);
}

/* Quadratic Bezier stroked as short anti-aliased round-capped segments. */
static void strokeCurve(float x0, float y0, float cx, float cy,
                        float x1, float y1, float r, uint16_t c) {
    float px = x0, py = y0;
    for (int i = 1; i <= 14; ++i) {
        float t = i / 14.0f, u = 1.0f - t;
        float x = u * u * x0 + 2 * u * t * cx + t * t * x1;
        float y = u * u * y0 + 2 * u * t * cy + t * t * y1;
        out->drawWideLine(X(px), Y(py), X(x), Y(y), r * kR, c);
        px = x; py = y;
    }
}

/* A dim wide pass under a narrow bright pass = cheap soft neon glow. */
static void glowCurve(float x0, float y0, float cx, float cy,
                      float x1, float y1, float r, uint16_t c, float a = 1.0f) {
    if (a <= 0.01f) return;
    strokeCurve(x0, y0, cx, cy, x1, y1, r + 2.4f, fade(c, 0.16f * a));
    strokeCurve(x0, y0, cx, cy, x1, y1, r, fade(c, a));
}

static inline float bez(float p0, float p1, float p2, float t) {
    float u = 1.0f - t;
    return u * u * p0 + 2 * u * t * p1 + t * t * p2;
}

/* ---- expression model -------------------------------------------------- */
struct Params {
    float eyeL, eyeR;      /* openness, 0 = shut arc, 1 = normal, >1 = wide */
    float eyeWide;         /* horizontal scale                              */
    float lidCurve;        /* + smile-shaped shut lid, - angry lid           */
    float brow, browTilt;  /* raise / inner-vs-outer slant                   */
    float smile;           /* -1 frown .. +1 grin                            */
    float mouth;           /* base opening, audio is added on top            */
    float mouthWide;
    float blush;
    float gazeX, gazeY;    /* base gaze offset                               */
    /* Decorations are continuous too, so they fade instead of popping in. */
    float heart, shades, zzz, dizzy, tear, sweat;
};

#define FACE_EACH_PARAM(F) \
    F(eyeL) F(eyeR) F(eyeWide) F(lidCurve) F(brow) F(browTilt) \
    F(smile) F(mouth) F(mouthWide) F(blush) F(gazeX) F(gazeY)  \
    F(heart) F(shades) F(zzz) F(dizzy) F(tear) F(sweat)

static inline void easeParams(Params& c, const Params& t, float k) {
#define FACE_L(f) c.f += (t.f - c.f) * k;
    FACE_EACH_PARAM(FACE_L)
#undef FACE_L
}

static Params preset(uint8_t id) {
    Params p;
    /* Neutral baseline. */
    p.eyeL = p.eyeR = 0.88f; p.eyeWide = 1.0f; p.lidCurve = 0.18f;
    p.brow = 0; p.browTilt = 0; p.smile = 0.14f; p.mouth = 0;
    p.mouthWide = 1.0f; p.blush = 0; p.gazeX = p.gazeY = 0;
    p.heart = p.shades = p.zzz = p.dizzy = p.tear = p.sweat = 0;
    switch (id) {
        case FACE_HAPPY:
            p.eyeL = p.eyeR = 0.16f; p.lidCurve = 1.0f; p.smile = 0.95f;
            p.blush = 0.75f; p.brow = 0.12f; break;
        case FACE_LAUGH:
            p.eyeL = p.eyeR = 0.06f; p.lidCurve = 1.0f; p.smile = 0.85f;
            p.mouth = 0.82f; p.mouthWide = 1.12f; p.blush = 0.45f; break;
        case FACE_SAD:
            p.eyeL = p.eyeR = 0.72f; p.lidCurve = -0.45f; p.smile = -0.85f;
            p.brow = 0.55f; p.browTilt = -0.55f; p.gazeY = 0.45f; break;
        case FACE_CRY:
            p.eyeL = p.eyeR = 0.08f; p.lidCurve = -0.7f; p.smile = -0.7f;
            p.tear = 1.0f; p.brow = 0.4f; break;
        case FACE_ANGRY:
            p.eyeL = p.eyeR = 0.78f; p.smile = -0.42f;
            p.brow = -0.85f; p.browTilt = 1.0f; p.lidCurve = -0.35f; break;
        case FACE_SURPRISED:
            p.eyeL = p.eyeR = 1.28f; p.eyeWide = 1.06f; p.brow = 0.85f;
            p.mouth = 0.42f; p.mouthWide = 0.72f; p.smile = 0; break;
        case FACE_SHOCK:
            p.eyeL = p.eyeR = 1.38f; p.eyeWide = 1.1f; p.brow = 1.0f;
            p.mouth = 0.68f; p.mouthWide = 0.78f; p.sweat = 1.0f; break;
        case FACE_LOVE:
            p.heart = 1.0f; p.smile = 0.8f; p.blush = 0.5f; break;
        case FACE_WINK:
            p.eyeL = 0.05f; p.eyeR = 1.0f; p.lidCurve = 0.85f;
            p.smile = 0.72f; p.blush = 0.25f; break;
        case FACE_SLEEPY:
            p.eyeL = p.eyeR = 0.13f; p.lidCurve = 0.3f; p.smile = 0;
            p.mouth = 0.07f; p.mouthWide = 0.62f; p.zzz = 1.0f;
            p.gazeY = 0.5f; break;
        case FACE_DIZZY:
            p.dizzy = 1.0f; p.smile = -0.2f; break;
        case FACE_COOL:
            p.shades = 1.0f; p.smile = 0.55f; break;
        case FACE_CONFUSED:
            p.eyeL = 1.05f; p.eyeR = 0.68f; p.brow = 0.42f;
            p.browTilt = 0.75f; p.smile = -0.3f; p.gazeX = -0.3f; break;
        case FACE_SHY:
            p.eyeL = p.eyeR = 0.55f; p.lidCurve = 0.6f; p.smile = 0.38f;
            p.blush = 1.0f; p.gazeY = 0.3f; break;
        case FACE_TALK:
            p.eyeL = p.eyeR = 0.9f; p.smile = 0.22f; p.mouth = 0.05f; break;
        case FACE_NEUTRAL:
        default: break;
    }
    return p;
}

static Params   cur, tgt;
static uint8_t  curId = 0xFF;
static uint32_t lastMs = 0, blinkAt = 0, nextBlink = 0;
static float    talk = 0;

/* ---- face parts -------------------------------------------------------- */
static void drawEye(float cx, float cy, float open, float wide, float lid,
                    float gazeX, float gazeY, float blink, float alpha) {
    if (alpha <= 0.01f) return;
    float o  = open * (1.0f - blink * 0.97f);
    float hw = 31.0f * wide;
    float arc = 7.5f * lid;
    float amp = 21.0f * o;
    float base = cy - 2.0f * lid;
    float topC = base - amp - arc;
    float botC = (o > 0.16f) ? base + amp - arc : topC;

    if (o > 0.16f) {
        /* Fill the almond between the two lids, column by column. */
        for (float x = cx - hw; x <= cx + hw; x += 2.0f) {
            float t = (x - (cx - hw)) / (2.0f * hw);
            float yt = bez(base, topC, base, t);
            float yb = bez(base, botC, base, t);
            if (yb > yt + 0.8f)
                out->fillRect(X(x), Y(yt), DX(2.2f), DY(yb - yt),
                              fade(facecol::INK, 0.78f * alpha));
        }
        /* Pupil follows the wandering gaze and shrinks as the lid closes. */
        float pr = 10.2f * clampf(o, 0.35f, 1.0f);
        float px = cx + gazeX, py = base + gazeY;
        float pry = fminf(pr, amp * 0.82f + 2.5f);
        ellipse(px, py, pr * 0.92f, pry, fade(facecol::PUPIL, 0.94f * alpha));
        ellipse(px - pr * 0.30f, py - pry * 0.34f, pr * 0.27f, pr * 0.27f,
                fade(facecol::HI, 0.92f * alpha));
        ellipse(px + pr * 0.30f, py + pry * 0.32f, pr * 0.11f, pr * 0.11f,
                fade(facecol::HI, 0.5f * alpha));
    }
    glowCurve(cx - hw, base, cx, topC, cx + hw, base, 2.6f, facecol::INK, alpha);
    glowCurve(cx - hw, base, cx, botC, cx + hw, base, 2.6f, facecol::INK, alpha);
    ellipse(cx - hw, base, 2.6f, 2.6f, fade(facecol::INK, alpha));
    ellipse(cx + hw, base, 2.6f, 2.6f, fade(facecol::INK, alpha));
}

static void drawBrow(float cx, float cy, float raise, float tilt,
                     float side, float alpha) {
    if (alpha <= 0.01f) return;
    float hw = 30.0f;
    float y  = cy - raise * 11.0f;
    float y0 = y + tilt * side * 8.0f;
    float y1 = y - tilt * side * 8.0f;
    float cY = y - 5.0f - raise * 2.0f;
    uint16_t c = (raise < -0.5f) ? facecol::RED : facecol::INK;
    glowCurve(cx - hw, y0, cx, cY, cx + hw, y1, 2.3f, c, alpha * 0.92f);
}

static void drawBlush(float x, float y, float a) {
    if (a <= 0.02f) return;
    /* Concentric translucent ellipses = soft airbrushed cheek, not a stripe. */
    for (int i = 3; i >= 0; --i) {
        ellipse(x, y, 23.0f - i * 4.6f, 10.5f - i * 2.1f,
                fade(facecol::BLUSH, a * (0.11f + i * 0.085f)));
    }
}

static void drawMouth(float cx, float cy, float smile, float open,
                      float wide, float alpha) {
    if (alpha <= 0.01f) return;
    float hw     = 36.0f * wide;
    float yc     = cy - smile * 13.0f;          /* corners rise when smiling */
    float center = cy + smile * 7.0f + 3.0f;
    float topC   = center - 7.0f * open;
    float botC   = center + 26.0f * open;

    if (open > 0.055f) {
        for (float x = cx - hw; x <= cx + hw; x += 2.0f) {
            float t = (x - (cx - hw)) / (2.0f * hw);
            float yt = bez(yc, topC, yc, t);
            float yb = bez(yc, botC, yc, t);
            if (yb > yt + 1.0f)
                out->fillRect(X(x), Y(yt), DX(2.2f), DY(yb - yt),
                              fade(facecol::INK, 0.88f * alpha));
        }
        if (open > 0.34f) {   /* a hint of tongue inside a wide-open mouth */
            float ty = center + 14.0f * open;
            glowCurve(cx - hw * 0.55f, ty - 2.0f, cx, ty + 8.0f * open,
                      cx + hw * 0.55f, ty - 2.0f, 2.0f,
                      facecol::BLUSH, 0.45f * alpha);
        }
    }
    glowCurve(cx - hw, yc, cx, topC, cx + hw, yc, 2.8f, facecol::INK, alpha);
    glowCurve(cx - hw, yc, cx, botC, cx + hw, yc, 2.8f, facecol::INK, alpha);
    ellipse(cx - hw, yc, 2.8f, 2.8f, fade(facecol::INK, alpha));
    ellipse(cx + hw, yc, 2.8f, 2.8f, fade(facecol::INK, alpha));
}

static void drawHeart(float x, float y, float s, float a) {
    uint16_t c = fade(facecol::RED, a);
    ellipse(x - s * 0.42f, y - s * 0.26f, s * 0.5f, s * 0.5f, c);
    ellipse(x + s * 0.42f, y - s * 0.26f, s * 0.5f, s * 0.5f, c);
    out->fillTriangle(X(x - s * 0.92f), Y(y - s * 0.04f),
                      X(x + s * 0.92f), Y(y - s * 0.04f),
                      X(x), Y(y + s * 1.05f), c);
    ellipse(x - s * 0.5f, y - s * 0.46f, s * 0.14f, s * 0.14f,
            fade(facecol::HI, a * 0.8f));
}

static void drawDrop(float x, float y, float a) {
    if (a <= 0.02f) return;
    uint16_t c = fade(facecol::CYAN, a);
    ellipse(x, y, 5.0f, 7.5f, c);
    out->fillTriangle(X(x - 5), Y(y - 1), X(x + 5), Y(y - 1),
                      X(x), Y(y - 13), c);
}

static void drawDecor(const Params& p, uint32_t now) {
    /* All parts use plain design coords; X()/Y() add the breathing offset
     * once, for every element, so nothing drifts relative to anything else. */
    const float LX = 106.0f, RX = 214.0f, EY = 102.0f;
    if (p.heart > 0.01f) {
        float beat = 1.0f + 0.05f * sinf(now / 260.0f);
        drawHeart(LX, EY - 4, 21.0f * beat, p.heart);
        drawHeart(RX, EY - 4, 21.0f * beat, p.heart);
    }
    if (p.shades > 0.01f) {
        uint16_t frame = fade(facecol::INK, 0.9f * p.shades);
        uint16_t lens  = fade(facecol::CYAN, 0.16f * p.shades);
        out->fillRoundRect(X(LX - 36), Y(EY - 15), DX(72), DY(30), R(8), frame);
        out->fillRoundRect(X(RX - 36), Y(EY - 15), DX(72), DY(30), R(8), frame);
        out->fillRoundRect(X(LX - 33), Y(EY - 12), DX(66), DY(24), R(6), lens);
        out->fillRoundRect(X(RX - 33), Y(EY - 12), DX(66), DY(24), R(6), lens);
        out->fillRect(X(142), Y(EY - 4), DX(36), DY(5), frame);
        glowCurve(LX - 28, EY + 8, LX - 18, EY - 10, LX - 8, EY - 10,
                  1.6f, facecol::HI, 0.35f * p.shades);
    }
    if (p.dizzy > 0.01f) {
        float a = p.dizzy;
        for (float x : {LX, RX}) {
            glowCurve(x - 17, EY - 17, x, EY, x + 17, EY + 17, 2.4f, facecol::INK, a);
            glowCurve(x - 17, EY + 17, x, EY, x + 17, EY - 17, 2.4f, facecol::INK, a);
        }
    }
    if (p.tear > 0.01f) {
        for (int i = 0; i < 2; ++i) {
            float phase = fmodf(now / 1100.0f + i * 0.5f, 1.0f);
            drawDrop(LX + i * (RX - LX), EY + 22 + phase * 42,
                     p.tear * (1.0f - phase) * 0.9f);
        }
    }
    if (p.sweat > 0.01f) {
        float bob = sinf(now / 420.0f) * 2.0f;
        drawDrop(266, 54 + bob, p.sweat * 0.85f);
    }
    if (p.zzz > 0.01f) {
        out->setTextColor(fade(facecol::CYAN, p.zzz * 0.9f), facecol::BG);
        out->setTextSize(2);
        float f = fmodf(now / 1600.0f, 1.0f);
        out->setCursor(X(252), Y(72 - f * 14)); out->print("Z");
        out->setTextSize(1);
        out->setCursor(X(272), Y(58 - f * 10)); out->print("z");
        out->setTextSize(1);
        out->setCursor(X(286), Y(44 - f * 7));  out->print("z");
    }
}

/* ---- backdrop ---------------------------------------------------------- */
/* Baked once into a PSRAM copy; each frame is a single memcpy instead of
 * redrawing several large ellipses. */
static void bakeBackdrop() {
    g_dx = g_dy = 0;
    out->fillScreen(facecol::BG);
    for (int i = 0; i < 4; ++i) {
        ellipse(160, 116, 148 - i * 24, 112 - i * 18,
                fade(facecol::GLOW, 0.09f + i * 0.045f));
    }
    if (spr && bgBuf) memcpy(bgBuf, spr->getBuffer(), bgLen);
}

static void setRotation(int r) {
    if (!disp) return;
    disp->setRotation(r);
    VW = disp->width(); VH = disp->height();
    kW = VW / 320.0f; kH = VH / 240.0f;
    kR = (kW < kH) ? kW : kH;

    if (spr) { delete spr; spr = nullptr; }
    if (bgBuf) { free(bgBuf); bgBuf = nullptr; bgLen = 0; }

    spr = new lgfx::v1::LGFX_Sprite(disp);
    spr->setColorDepth(16);
    spr->setPsram(true);
    if (spr->createSprite(VW, VH)) {
        out = spr;
        bgLen = spr->bufferLength();
        bgBuf = (uint8_t*)heap_caps_malloc(bgLen, MALLOC_CAP_SPIRAM);
        if (!bgBuf) { bgLen = 0; Serial.println("[actor] face bg buffer failed"); }
    } else {
        delete spr; spr = nullptr;
        out = disp;                 /* graceful fallback, slight flicker */
        Serial.println("[actor] face sprite failed - direct draw");
    }
    bakeBackdrop();
    if (spr) spr->pushSprite(0, 0);
    Serial.printf("[actor] rot=%d -> %dx%d scale=%.2f/%.2f sprite=%s\n",
                  r, VW, VH, kW, kH, spr ? "yes" : "no");
}

static void begin() {
    disp = &M5StackChan.Display();
    for (int r = 0; r < 4; ++r) {
        disp->setRotation(r);
        Serial.printf("[actor] probe rot=%d -> %dx%d\n", r,
                      disp->width(), disp->height());
    }
    setRotation(FACE_ROTATION);
    cur = tgt = preset(FACE_NEUTRAL);
    curId = FACE_NEUTRAL;
    lastMs = millis();
    blinkAt = 0;
    nextBlink = lastMs + 2200;
}

static void drawSubtitle(const char* s, bool vis) {
    if (!vis || !s || !s[0]) return;
    out->fillRoundRect(X(8), Y(198), DX(304), DY(34), R(9), facecol::SUBBG);
    out->setTextColor(facecol::YELLOW, facecol::SUBBG);
    int sz = (int)(2 * kR); if (sz < 1) sz = 1;
    out->setTextSize(sz);
    out->setCursor(X(16), Y(206));
    char line[40];
    size_t n = strlen(s), maxChars = 26;
    if (n > maxChars) n = maxChars;
    memcpy(line, s, n);
    line[n] = '\0';
    out->print(line);
}

/*
 * Drive the face. Call this regularly (the caller already limits to ~25 fps);
 * `mouth` is 0..100 from the audio amplitude, `sub`/`vis` are the caption.
 */
static void tick(uint32_t now, uint8_t id, uint8_t mouth,
                 const char* sub, bool vis) {
    if (!out) return;
    if (id >= FACE_COUNT) id = FACE_NEUTRAL;
    if (id != curId) { tgt = preset(id); curId = id; }

    uint32_t dt = now - lastMs;
    if (dt > 200) dt = 200;
    lastMs = now;
    easeParams(cur, tgt, clampf((float)dt / FACE_MORPH_TAU, 0.0f, 1.0f));
    talk += ((mouth / 100.0f) - talk) * 0.35f;

    /* Idle life: slow breathing, wandering gaze,随机眨眼. */
    float breath = sinf(now / 1450.0f);
    g_dy = breath * 2.2f;
    g_dx = sinf(now / 3800.0f) * 1.6f;
    float gazeX = cur.gazeX * 7.0f + sinf(now / 3700.0f) * 2.6f;
    float gazeY = cur.gazeY * 5.0f + sinf(now / 5100.0f) * 1.4f;

    if (now >= nextBlink) {
        blinkAt = now;
        nextBlink = now + 2700 + (esp_random() % 3400);
    }
    uint32_t be = now - blinkAt;
    float blink = (be < FACE_BLINK_MS)
                ? sinf(3.14159265f * (float)be / FACE_BLINK_MS) : 0.0f;

    /* Fresh frame: restore the baked backdrop with one memcpy. */
    if (spr && bgBuf) memcpy(spr->getBuffer(), bgBuf, bgLen);
    else out->fillScreen(facecol::BG);

    const float LX = 106.0f, RX = 214.0f;
    const float EY = 102.0f, MY = 166.0f;
    float eyeA = 1.0f - fmaxf(cur.heart, fmaxf(cur.shades, cur.dizzy));

    drawBrow(LX, 68.0f, cur.brow, cur.browTilt, -1.0f, 1.0f);
    drawBrow(RX, 68.0f, cur.brow, cur.browTilt,  1.0f, 1.0f);
    drawEye(LX, EY, cur.eyeL, cur.eyeWide, cur.lidCurve,
            gazeX, gazeY, blink, eyeA);
    drawEye(RX, EY, cur.eyeR, cur.eyeWide, cur.lidCurve,
            gazeX, gazeY, blink, eyeA);
    drawBlush(LX - 4, 136.0f, cur.blush);
    drawBlush(RX + 4, 136.0f, cur.blush);

    float open = clampf(cur.mouth + talk * 0.82f, 0.0f, 1.0f);
    drawMouth(160.0f, MY, cur.smile, open, cur.mouthWide, 1.0f);
    drawDecor(cur, now);

    /* The caption bar must not bob with the face. */
    g_dx = g_dy = 0;
    drawSubtitle(sub, vis);

    if (spr) spr->pushSprite(0, 0);
}

/* Kept for source compatibility with older sketches. */
static inline void render(uint8_t id, uint8_t mouth,
                          const char* sub, bool vis) {
    tick(millis(), id, mouth, sub, vis);
}

}  // namespace face
