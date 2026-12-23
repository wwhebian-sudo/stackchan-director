/*
 * StackChan Director - Cardputer ADV firmware
 * ===========================================
 * Two modes, switched with Tab:
 *
 *   MACRO  : 56-key director console. One key = face + head pose + RGB beat.
 *   VOICE  : Space (or BtnA/G0) records and beams raw PCM over ESP-NOW;
 *            StackChan runs the voice FX locally and plays it. Enter sends
 *            the typed line as a subtitle (no TTS, no PC). The old separate
 *            TEXT mode was removed - it was an exact duplicate of this Enter.
 *
 * Everything runs device-to-device over ESP-NOW on a fixed 2.4 GHz channel.
 * No PC, no bridge process, no HTTP, no Wi-Fi credentials.
 *
 * Board:   M5Cardputer (Arduino M5Stack board manager)
 * Library: M5Cardputer, M5Unified, M5GFX
 */
#include <Arduino.h>
#include <M5Cardputer.h>
#include "config.h"
#include "director_protocol.h"
#include "macros.h"
#include "transport.h"
#include "ui.h"
#include "voice.h"

static UiState state;
static bool     dirty = true;
static uint32_t lastPingMs = 0;
static bool     lastLink = false;
static bool     lastWifi = false;
static int16_t  curYaw = 0;
static int16_t  curPitch = 450;
static bool     busyRecording = false;

static const int16_t YAW_LIMIT   = 1280;
static const int16_t PITCH_LOW   = 50;
static const int16_t PITCH_HIGH  = 850;

static uint8_t readBattery() {
    int v = (int)M5Cardputer.Power.getBatteryLevel();
    return (v < 0 || v > 100) ? 100 : (uint8_t)v;
}

static bool asciiOnly(const String& s) {
    for (size_t i = 0; i < s.length(); ++i) {
        uint8_t c = (uint8_t)s[i];
        if (c < 32 || c > 126) return false;
    }
    return true;
}

static void setMsg(const char* text, uint16_t color) {
    ui::toast(state, text, color);
    dirty = true;
}

/* ---- packet builders ---------------------------------------------------- */

static void sendMacro(const Macro& m) {
    DirectorPacket p;
    director_init(p, MSG_MACRO, 0);
    p.targetId   = state.targetId;
    p.face       = m.face;
    p.fx         = m.fx;
    p.fxR = m.r; p.fxG = m.g; p.fxB = m.b;
    p.yaw        = m.yaw;
    p.pitch      = m.pitch;
    /* global speed knob offsets every macro's own base speed */
    int sp = (int)m.speed + ((int)state.speed - 500);
    p.speed      = (uint16_t)constrain(sp, 50, 1000);
    p.durationMs = m.durationMs;

    curYaw = m.yaw; curPitch = m.pitch;
    bool ok = transport::send(p);

    state.lastMacro = m.label;
    char msg[64];
    snprintf(msg, sizeof(msg), "%s %s", ok ? "已发" : "失败", m.label);
    setMsg(msg, ok ? uicol::GREEN : uicol::RED);
}

static void sendNudge(char c) {
    if (c == ',') curYaw = constrain(curYaw - 100, -YAW_LIMIT, YAW_LIMIT);
    if (c == '/') curYaw = constrain(curYaw + 100, -YAW_LIMIT, YAW_LIMIT);
    if (c == ';') curPitch = constrain(curPitch + 100, PITCH_LOW, PITCH_HIGH);
    if (c == '.') curPitch = constrain(curPitch - 100, PITCH_LOW, PITCH_HIGH);

    DirectorPacket p;
    director_init(p, MSG_MOTION, 0);
    p.targetId = state.targetId;
    p.face     = FACE_KEEP;
    p.fx       = FX_KEEP;
    p.yaw      = curYaw;
    p.pitch    = curPitch;
    p.speed    = state.speed;

    char msg[48];
    bool ok = transport::send(p);
    snprintf(msg, sizeof(msg), "%s 转头 %d,%d", ok ? "已发" : "失败", curYaw, curPitch);
    setMsg(msg, ok ? uicol::CYAN : uicol::RED);
}

static void beamText(const String& text) {
    if (!text.length()) { setMsg("没有内容可发送", uicol::YEL); return; }
    DirectorPacket p;
    director_init(p, MSG_TEXT, 0);
    p.targetId   = state.targetId;
    p.face       = FACE_TALK;
    p.fx         = FX_KEEP;
    p.durationMs = 4500;
    p.yaw        = curYaw;
    p.pitch      = 450;
    size_t n = min((size_t)text.length(), (size_t)DIRECTOR_MAX_TEXT - 1);
    memcpy(p.text, text.c_str(), n);
    p.text[n] = '\0';
    p.textLen = (uint8_t)n;

    bool ok = transport::send(p);
    char msg[64];
    snprintf(msg, sizeof(msg), "%s %d 字", ok ? "已发送" : "失败", (int)n);
    setMsg(msg, ok ? uicol::GREEN : uicol::RED);
}

static void beamAudio(const VoiceResult& r) {
    DirectorPacket p;
    director_init(p, MSG_AUDIO, 0);
    p.targetId   = state.targetId;
    p.face       = FACE_TALK;
#if VOICE_DIRECT
    /* fxR is unused when fx == FX_KEEP, so it carries the voice-effect index
     * instead. The actor reads it to pick the local DSP effect. */
    p.fx         = FX_KEEP;
    p.fxR        = r.fxIdx;
#else
    p.fx         = FX_BREATH;
    p.fxR = 40; p.fxG = 140; p.fxB = 180;
#endif
    p.audioId    = r.audioId;
    p.audioMs    = r.durationMs;
    p.durationMs = r.durationMs + 1200;
    p.yaw        = curYaw;
    p.pitch      = 450;
    /* Only ASCII subtitles: the default LGFX font has no CJK glyphs. */
    if (asciiOnly(r.text) && r.text.length()) {
        size_t n = min((size_t)r.text.length(), (size_t)DIRECTOR_MAX_TEXT - 1);
        memcpy(p.text, r.text.c_str(), n);
        p.text[n] = '\0';
        p.textLen = (uint8_t)n;
    }

    bool ok = false;
#if VOICE_DIRECT
    ui::recordStage(2);              /* "等待播放确认" - no longer "录音中" */
    /* ARQ over a lossy broadcast link:
     *  - one MSG_AUDIO command per round (sendRaw waits for the tx callback)
     *  - NACK    -> re-beam ONLY the slices named in the bitmap
     *  - DONE    -> the actor really started playing, stop
     *  - silence -> just re-send the command next round. Never blindly replay
     *    all 272 slices on a timeout: if DONE was merely lost, those slices
     *    would land in the actor's live playback buffer and corrupt the clip.
     *    A lost reply now costs one cheap command instead of a 2 s burst. */
    constexpr uint8_t MAX_ROUNDS = 6;
    for (uint8_t round = 0; round < MAX_ROUNDS && !ok; ++round) {
        transport::armReply(r.audioId);
        transport::sendRaw(p);
        uint8_t reply = transport::waitReply(1200);
        if (reply == MSG_AUDIO_DONE) { ok = true; break; }
        Serial.printf("[director] ARQ round %u reply=%d\n", round + 1, reply);
        if (reply == MSG_AUDIO_NACK)
            voice::resendSlices(transport::replyBitmap(), transport::replyLen());
        ui::recordProgress((uint8_t)(95 + (round + 1) * 5 / MAX_ROUNDS),
                           uicol::YEL);
    }
    transport::disarmReply();
    ui::recordProgress(100, uicol::YEL);
#else
    /* Legacy HTTP path: the clip already lives on the bridge, so a few
     * spaced copies of the command are enough. */
    for (uint8_t i = 0; i < 3; ++i) {
        ok = transport::send(p);
        delay(60);
    }
#endif
    Serial.printf("[director] VOICE #%u record=%ums -> %s\n",
                  r.audioId, r.durationMs, ok ? "confirmed" : "unconfirmed");
    /* "已播放" is now backed by a DONE reply from the actor. */
    char msg[64];
    snprintf(msg, sizeof(msg), "%s 语音#%u",
             ok ? "已播放" : "发送未确认", r.audioId);
    setMsg(msg, ok ? uicol::GREEN : uicol::YEL);
}

static void doRecord() {
    if (busyRecording) return;
    busyRecording = true;
    state.recording = true;
    state.recordPct = 0;
    state.recordStage = 0;
    char m[32];
    snprintf(m, sizeof(m), "录音 %d 秒", RECORD_SECONDS);
    setMsg(m, uicol::RED);
    ui::render(state);
    dirty = false;

#if VOICE_DIRECT
    VoiceResult r = voice::recordAndBeam(state.voiceFx);
#elif USE_BRIDGE
    VoiceResult r = voice::recordAndUpload(voice::fxKey(state.voiceFx));
#else
    VoiceResult r; r.error = "no bridge";
#endif

    state.recording = false;
    busyRecording = false;
    if (r.ok) beamAudio(r);
    else {
        /* Failure reasons were only on the LCD, invisible in serial logs. */
        Serial.printf("[director] voice failed: %s\n", r.error.c_str());
        setMsg((String("语音失败: ") + ui::errCn(r.error)).c_str(), uicol::RED);
    }
    lastPingMs = millis();   /* no catch-up PING right behind MSG_AUDIO */
    dirty = true;
}

/* ---- input -------------------------------------------------------------- */

static void handleChar(char c) {
    /* global controls work in every mode */
    if (c == '[') { state.targetId = (state.targetId + 1) % 10;
                    char m[32]; snprintf(m, sizeof(m), "目标 -> %d号", state.targetId);
                    setMsg(m, uicol::CYAN); return; }
    if (c == ']') { state.targetId = (state.targetId + 9) % 10;
                    char m[32]; snprintf(m, sizeof(m), "目标 -> %d号", state.targetId);
                    setMsg(m, uicol::CYAN); return; }
    if (c == '-') { state.speed = constrain(state.speed - 100, 100, 1000);
                    char m[32]; snprintf(m, sizeof(m), "速度 -> %d", state.speed);
                    setMsg(m, uicol::CYAN); return; }
    if (c == '=') { state.speed = constrain(state.speed + 100, 100, 1000);
                    char m[32]; snprintf(m, sizeof(m), "速度 -> %d", state.speed);
                    setMsg(m, uicol::CYAN); return; }

    if (state.mode == MODE_VOICE) {
        if (c == ' ') { doRecord(); return; }
        if (c >= '1' && c <= '6') {
            state.voiceFx = (uint8_t)(c - '1');
            char m[40];
            snprintf(m, sizeof(m), "效果%d:%s", state.voiceFx + 1,
                     voice::fxLabel(state.voiceFx));
            setMsg(m, uicol::YEL);
            return;
        }
        /* typing works here too: Enter sends the line as a subtitle */
        if (c >= 32 && c < 127 && state.input.length() < DIRECTOR_MAX_TEXT - 1) {
            state.input += c;
            dirty = true;
        } else if (c >= 127) {
            setMsg("暂只支持英文输入", uicol::YEL);
        }
        return;
    }

    /* MACRO */
    if (is_nudge_key(c)) { sendNudge(c); return; }
    const Macro* m = find_macro(c);
    if (m) { sendMacro(*m); return; }
}

static void handleEnter() {
    if (state.mode == MODE_VOICE) {
        /* Subtitle only. TTS was removed and the duplicate TEXT mode went
         * with it - there is now exactly one place that beams typed text. */
        beamText(state.input);
        state.input = "";
        dirty = true;
    } else {
        const Macro* m = find_macro('o');   /* re-send HOME */
        if (m) sendMacro(*m);
    }
}

/* ---- Arduino ------------------------------------------------------------ */

void setup() {
    auto cfg = M5.config();
    M5Cardputer.begin(cfg, true);
    Serial.begin(SERIAL_BAUD);
    ui::begin();

    bool ok = transport::begin();
    Serial.printf("[director] espnow %s\n", ok ? "OK" : "FAILED");

    state.lastMsg  = ok ? "就绪 - Tab切换模式" : "通信初始化失败";
    state.msgColor = ok ? uicol::GREEN : uicol::RED;
    state.lastMacro = "-";
    ui::render(state);
    dirty = false;
    lastPingMs = millis();
}

void loop() {
    M5Cardputer.update();
    uint32_t now = millis();

    /* Print ACKs from loop(), never from the ESP-NOW callback. */
    static uint32_t lastAckCount = 0;
    uint32_t ac = transport::ackCount();
    if (ac != lastAckCount) {
        lastAckCount = ac;
        Serial.printf("[director] ACK #%u link=UP (total %u)\n",
                      transport::lastAckSeq(), ac);
    }

    /* Debug trigger: a line on the USB serial console (115200) beams the
     * same subtitle a keyboard Enter would send. No PC-side service needed. */
    static String serialLine;
    while (Serial.available()) {
        char c = (char)Serial.read();
        if (c == '\n' || c == '\r') {
            serialLine.trim();
            if (serialLine.length()) {
                beamText(serialLine);
                dirty = true;
            }
            serialLine = "";
        } else if (serialLine.length() < DIRECTOR_MAX_TEXT - 1) {
            serialLine += c;
        }
    }

    if (now - lastPingMs > PING_INTERVAL_MS) {
        transport::ping(state.targetId);
        lastPingMs = now;
    }

    bool link = transport::linkAlive();
    bool wifi = transport::wifiConnected();
    uint8_t bat = readBattery();
    if (link != lastLink || wifi != lastWifi || bat != state.battery) {
        lastLink = link; lastWifi = wifi;
        state.link = link; state.wifi = wifi; state.battery = bat;
        dirty = true;
    }

    if (M5Cardputer.BtnA.wasClicked() && state.mode == MODE_VOICE) doRecord();

    if (M5Cardputer.Keyboard.isChange() && M5Cardputer.Keyboard.isPressed()) {
        Keyboard_Class::KeysState st = M5Cardputer.Keyboard.keysState();

        if (st.tab) {
            state.mode = (UiMode)((state.mode + 1) % 2);
            char m[40]; snprintf(m, sizeof(m), "模式: %s", ui::modeName(state.mode));
            setMsg(m, uicol::CYAN);
        } else if (st.opt) {
            /* Cardputer has no Esc key event (ESC maps to 0x00 in the
             * library's ASCII table), so Opt doubles as "back to MACRO". */
            state.mode = MODE_MACRO;
            state.input = "";
            setMsg("返回导演台", uicol::CYAN);
        } else if (st.enter) {
            handleEnter();
        } else if (st.del) {
            if (state.input.length()) {
                state.input.remove(state.input.length() - 1);
                dirty = true;
            }
        } else {
            for (char c : st.word) handleChar(c);
        }
    }

    if (dirty) {
        ui::render(state);
        dirty = false;
    }
    delay(8);
}
