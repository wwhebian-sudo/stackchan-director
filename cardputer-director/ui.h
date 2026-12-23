/*
 * ui.h - 240x135 dashboard for the Cardputer ADV, rendered in Chinese.
 *
 * Text is drawn with a compiled-in 16px dot-matrix font (cn_text.h), so no
 * SD card / external font file is needed. Rendered only when state changes.
 *
 * Layout (16px glyph rows):
 *   y=0    status bar          y=17  separator
 *   y=22/40/58/76  main rows   y=108 separator
 *   y=111  footer message
 */
#pragma once

#include <Arduino.h>
#include <M5Cardputer.h>
#include "config.h"
#include "macros.h"
#include "cn_text.h"

namespace uicol {
static const uint16_t BG    = 0x0000;
static const uint16_t FG    = 0xFFFF;
static const uint16_t DIM   = 0x7BEF;
static const uint16_t CYAN  = 0x07FF;
static const uint16_t GREEN = 0x07E0;
static const uint16_t RED   = 0xF800;
static const uint16_t YEL   = 0xFFE0;
static const uint16_t BLUE  = 0x001F;
}

/* Two modes: the 56-key director console, and "performance" (record a clip
 * with Space, or type a subtitle with Enter). The old separate TEXT mode was
 * removed - it did exactly the same thing as Enter in VOICE mode. */
enum UiMode : uint8_t { MODE_MACRO = 0, MODE_VOICE = 1 };

/* Chinese labels shown in VOICE mode; indices match bridge.FX_NAMES. */
static const char* const g_fxNames[] = {
    "原声", "机器人", "花栗鼠", "低沉", "回声", "怪兽"
};
/* English keys sent to the bridge as ?fx=... — keep in sync with bridge.py. */
static const char* const g_fxKeys[] = {
    "none", "robot", "chipmunk", "deep", "echo", "monster"
};

struct UiState {
    UiMode   mode = MODE_MACRO;
    uint8_t  targetId = DEFAULT_TARGET_ID;
    uint16_t speed = 500;
    bool     link = false;
    bool     wifi = false;
    bool     recording = false;
    uint8_t  recordPct = 0;        /* live 0..100 progress while recording */
    uint8_t  recordStage = 0;      /* 0 = mic, 1 = sending, 2 = waiting DONE */
    uint8_t  voiceFx = 1;          /* index into g_fxNames, default robot */
    uint8_t  battery = 100;
    String   input;
    String   lastMacro;
    String   lastMsg;
    uint16_t msgColor = uicol::DIM;
};

namespace ui {

static void begin() {
    M5Cardputer.Display.setRotation(LCD_ROTATION);
    M5Cardputer.Display.fillScreen(uicol::BG);
}

/* Draw one 16px text row at (4, y) in the given colour on the LCD background. */
static void line(M5GFX& d, int y, const char* s, uint16_t color = uicol::FG) {
    cnt::draw(d, 4, y, s, color, uicol::BG);
}

/* Translate a voice bridge error token to Chinese for on-screen display.
 * Serial logs keep the original English token. */
static const char* errCn(const String& e) {
    if (e == "mic unavailable") return "麦克风不可用";
    if (e == "oom")             return "内存不足";
    if (e == "silent mic")      return "没听到声音";
    if (e == "no wifi")         return "未连接网络";
    if (e == "connect fail")    return "连接失败";
    if (e == "bad reply")       return "应答错误";
    if (e == "empty")           return "内容为空";
    if (e.startsWith("HTTP"))   return "网络错误";
    return e.c_str();
}

static const char* modeName(UiMode m) {
    return m == MODE_MACRO ? "导演" : "腹语";
}
static const char* stageName(uint8_t st) {
    /* Follow RECORD_SECONDS so changing the take length cannot leave a stale
     * number on screen. */
    static char buf[24];
    if (st == 0) {
        snprintf(buf, sizeof(buf), "录音中 %d 秒", RECORD_SECONDS);
        return buf;
    }
    return st == 1 ? "发送分片中" : "等待播放确认";
}
static uint16_t stageColor(uint8_t st) {
    return st == 0 ? uicol::RED : (st == 1 ? uicol::CYAN : uicol::YEL);
}

static void render(const UiState& s) {
    M5GFX& d = M5Cardputer.Display;
    d.fillScreen(uicol::BG);

    /* ---- status bar ---- */
    char bar[96];
    snprintf(bar, sizeof(bar), "%s 频%d 号%d %s %s %d%%",
             modeName(s.mode), DIRECTOR_WIFI_CHANNEL, s.targetId,
             s.link ? "连接" : "----",
             s.wifi ? "无线" : "直连",
             s.battery);
    line(d, 0, bar, s.link ? uicol::GREEN : uicol::YEL);
    d.drawFastHLine(0, 17, d.width(), uicol::DIM);

    /* ---- main area ---- */
    if (s.mode == MODE_MACRO) {
        line(d, 22, "1-0表情  q-p转头", uicol::DIM);
        line(d, 40, "a-l灯效  z-m组合", uicol::DIM);
        line(d, 58, "Tab切换 Opt返回 [ ]号", uicol::DIM);
        line(d, 76, "; , . /微调  o归位", uicol::DIM);
        char big[64];
        snprintf(big, sizeof(big), "> %s  速度%d", s.lastMacro.c_str(), s.speed);
        line(d, 92, big, uicol::CYAN);
    } else {
        line(d, 22, "AI 腹语术 / 字幕", uicol::CYAN);
        char fxline[80];
        snprintf(fxline, sizeof(fxline), "效果%d:%s  1-6切换",
                 s.voiceFx + 1, g_fxNames[s.voiceFx]);
        line(d, 40, fxline, uicol::YEL);
        if (s.recording) {
            /* The take has three distinct phases. Showing "录音中" for all
             * of them made people keep talking through the 2 s transfer and
             * the ARQ wait, then wonder why the playback was shorter. */
            line(d, 58, stageName(s.recordStage), stageColor(s.recordStage));
            d.fillRect(4, 78, 180, 6, uicol::DIM);
            d.fillRect(4, 78, 180 * s.recordPct / 100, 6,
                       stageColor(s.recordStage));
            line(d, 92, "直连 -> 变声 -> 机器人", uicol::DIM);
        } else {
            char txt[96];
            snprintf(txt, sizeof(txt), "> %s_", s.input.c_str());
            line(d, 58, txt, uicol::FG);
            line(d, 78, "空格录音 / 回车发字幕", uicol::DIM);
            line(d, 92, "直连 -> 变声 -> 机器人", uicol::DIM);
        }
    }

    /* ---- footer ---- */
    d.drawFastHLine(0, 108, d.width(), uicol::DIM);
    line(d, 111, s.lastMsg.c_str(), s.msgColor);
}

/* Repaint ONLY the phase label and the bar - no full-screen clear. The main
 * loop is blocked inside the mic / send / ARQ code, so render() never runs
 * during a take and these helpers must draw directly on the LCD. */
static void recordStage(uint8_t stage) {
    M5GFX& d = M5Cardputer.Display;
    d.fillRect(4, 58, d.width() - 8, 16, uicol::BG);
    line(d, 58, stageName(stage), stageColor(stage));
}

static void recordProgress(uint8_t pct, uint16_t color = uicol::RED) {
    M5GFX& d = M5Cardputer.Display;
    d.fillRect(4, 78, 180, 6, uicol::DIM);
    d.fillRect(4, 78, 180 * pct / 100, 6, color);
}

static void toast(UiState& s, const char* msg, uint16_t color = uicol::FG) {
    s.lastMsg   = msg;
    s.msgColor  = color;
}

}  // namespace ui
