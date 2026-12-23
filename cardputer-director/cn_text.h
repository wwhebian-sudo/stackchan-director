/*
 * cn_text.h - UTF-8 text rendering for the Cardputer LCD using the
 * generated 1-bit dot-matrix font in cn_font.h.
 *
 * ASCII glyphs are 8px wide, CJK glyphs 16px wide, all 16px tall.
 * Every cell is drawn with an opaque background, so redrawing a line
 * cleanly erases the previous text underneath it.
 */
#pragma once

#include <Arduino.h>
#include <M5Cardputer.h>
#include "cn_font.h"

namespace cnt {

/* Decode one UTF-8 codepoint. Returns bytes consumed (1/2/3) via *len. */
static inline uint16_t decode(const uint8_t* p, uint8_t* len) {
    if (p[0] < 0x80) { *len = 1; return p[0]; }
    if ((p[0] & 0xE0) == 0xC0) {
        *len = 2;
        return ((uint16_t)(p[0] & 0x1F) << 6) | (p[1] & 0x3F);
    }
    if ((p[0] & 0xF0) == 0xE0) {
        *len = 3;
        return ((uint16_t)(p[0] & 0x0F) << 12) |
               ((uint16_t)(p[1] & 0x3F) << 6) | (p[2] & 0x3F);
    }
    *len = 1;
    return 0xFFFD;
}

/* Draw a UTF-8 string at (x, y) top-left. Returns width drawn in pixels. */
static int draw(M5GFX& d, int x, int y, const char* s,
                uint16_t fg, uint16_t bg) {
    int px = x;
    const uint8_t* p = reinterpret_cast<const uint8_t*>(s);
    while (*p) {
        uint8_t len = 1;
        uint16_t cp = decode(p, &len);
        const CnGlyph* g = cn_glyph(cp);
        if (g) {
            d.drawBitmap(px, y, g->bits, g->width, 16, fg, bg);
            px += g->width;
        } else {
            px += 8;  // unknown glyph: advance one cell
        }
        p += len;
    }
    return px - x;
}

/* Pixel width of a UTF-8 string (same metric as draw()). */
static int width(const char* s) {
    int w = 0;
    const uint8_t* p = reinterpret_cast<const uint8_t*>(s);
    while (*p) {
        uint8_t len = 1;
        uint16_t cp = decode(p, &len);
        const CnGlyph* g = cn_glyph(cp);
        w += g ? g->width : 8;
        p += len;
    }
    return w;
}

}  // namespace cnt
