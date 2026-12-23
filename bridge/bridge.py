#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
StackChan Director bridge (Python 3, standard library only)

Sits between the Cardputer ADV and StackChan for the "AI ventriloquism" mode:

  Cardputer --HTTP POST /upload--> bridge --pitch shift / TTS / LLM--> WAV
  Cardputer --ESP-NOW "audio #N"--> StackChan
  StackChan --HTTP GET /audio/N.wav--> bridge --> plays with a synced mouth

Run:   python bridge.py
Test:  curl http://127.0.0.1:8765/health

Optional environment variables:
  PORT=8765
  PITCH_FX=robot            none | robot | chipmunk | deep | echo | monster
                            (Cardputer VOICE mode can switch these live with keys 1-6)
  USE_LLM=0                 1 = pass typed text through an LLM before TTS
  OPENAI_API_KEY=...        enables cloud TTS (and LLM when USE_LLM=1)
  OPENAI_BASE_URL=https://api.openai.com/v1
  LLM_MODEL=gpt-4o-mini
  TTS_MODEL=tts-1
  TTS_VOICE=alloy
"""
import array
import io
import json
import math
import os
import platform
import re
import subprocess
import sys
import tempfile
import urllib.request
import wave
from collections import OrderedDict
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlparse, parse_qs

PORT = int(os.environ.get("PORT", "8765"))
HOST = os.environ.get("HOST", "0.0.0.0")
SAMPLE_RATE = 16000
MAX_CLIPS = 20

OPENAI_API_KEY = os.environ.get("OPENAI_API_KEY", "")
OPENAI_BASE_URL = os.environ.get("OPENAI_BASE_URL", "https://api.openai.com/v1").rstrip("/")
LLM_MODEL = os.environ.get("LLM_MODEL", "gpt-4o-mini")
TTS_MODEL = os.environ.get("TTS_MODEL", "tts-1")
TTS_VOICE = os.environ.get("TTS_VOICE", "alloy")
USE_LLM = os.environ.get("USE_LLM", "0") == "1"
DEFAULT_FX = os.environ.get("PITCH_FX", "robot")

CLIPS = OrderedDict()
NEXT_ID = [1]


# --------------------------------------------------------------------------
# PCM helpers
# --------------------------------------------------------------------------
def clamp16(v):
    return max(-32768, min(32767, int(v)))


def read_wav(raw):
    """Return (list[int16], sample_rate). Accepts any PCM 16-bit mono/stereo WAV."""
    with wave.open(io.BytesIO(raw), "rb") as w:
        rate = w.getframerate()
        channels = w.getnchannels()
        width = w.getsampwidth()
        frames = w.readframes(w.getnframes())
    if width != 2:
        raise ValueError("only 16-bit PCM WAV is supported")
    a = array.array("h")
    a.frombytes(frames)
    if sys.byteorder != "little":
        a.byteswap()
    if channels == 2:
        a = array.array("h", ((a[i] + a[i + 1]) // 2 for i in range(0, len(a) - 1, 2)))
    return list(a), rate


def resample(samples, src_rate, dst_rate=SAMPLE_RATE):
    if src_rate == dst_rate or not samples:
        return samples
    ratio = float(src_rate) / float(dst_rate)
    n = int(len(samples) / ratio)
    out = []
    last = len(samples) - 1
    for i in range(n):
        pos = i * ratio
        i0 = int(pos)
        i1 = min(i0 + 1, last)
        f = pos - i0
        out.append(clamp16(samples[i0] * (1.0 - f) + samples[i1] * f))
    return out


def fade_edges(samples, ms=25, rate=SAMPLE_RATE):
    """Ramp the first/last few ms to zero.

    A WAV whose final sample is non-zero makes the DAC jump to silence when
    DMA stops, producing a loud click/pop at the end of every playback. The
    pitch/echo/distortion effects also leave a hard cutoff at the tail. A
    short linear fade at both ends removes the discontinuity entirely."""
    n = len(samples)
    cnt = min(n // 2, int(rate * ms / 1000))
    if cnt <= 1:
        return list(samples)
    out = list(samples)
    for i in range(cnt):
        out[i] = int(out[i] * i / cnt)
        out[n - 1 - i] = int(out[n - 1 - i] * i / cnt)
    return out


def write_wav(samples, rate=SAMPLE_RATE):
    a = array.array("h", [clamp16(v) for v in samples])
    if sys.byteorder != "little":
        a.byteswap()
    buf = io.BytesIO()
    with wave.open(buf, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(a.tobytes())
    return buf.getvalue()


def _rms(samples):
    if not samples:
        return 0.0
    return math.sqrt(sum(v * v for v in samples) / len(samples))


def compress(samples, knee=3000):
    """Saturation-style compression: A*tanh(v/A) squashes high peaks hard
    while leaving quiet parts nearly linear. This lowers the crest factor of
    real speech (peak ~32000, RMS ~1000) so the following RMS normalization
    can actually raise the average level without the peaks clipping."""
    return [knee * math.tanh(v / knee) for v in samples]


def normalize(samples, target_peak=30000, trim=1.0):
    """Loudness normalization: compress squashes every effect's peaks to the
    same level (~3000), so scaling by PEAK makes all six effects equally loud.
    The old RMS-based scale let effects with different crest factors land at
    very different volumes (monster much louder than echo).

    target_peak is intentionally high: after compression the signal has a low
    crest factor, so a high peak target also means a high, clean average
    level — this is what fixes the "everything sounds too quiet" complaint.
    trim is a per-effect correction for effects whose distortion raises RMS."""
    if not samples:
        return samples
    s = compress(samples)
    peak = max(abs(v) for v in s)
    if peak < 1.0:
        return list(samples)
    k = float(target_peak) * trim / peak
    return [clamp16(v * k) for v in s]


# --------------------------------------------------------------------------
# Voice effects — all keep the ORIGINAL duration.
# The old code resampled with ratio 0.84, which stretched 3 s into 3.57 s
# (the "slowed down" sound) and used a 48 Hz square-wave ring modulator
# (the harsh tremolo). Both are gone.
# --------------------------------------------------------------------------
def _resample_ratio(samples, ratio):
    """ratio > 1 raises pitch and shortens; < 1 lowers pitch and lengthens."""
    if ratio == 1.0 or not samples:
        return list(samples)
    n = max(1, int(len(samples) / ratio))
    out = []
    last = len(samples) - 1
    for i in range(n):
        pos = i * ratio
        i0 = int(pos)
        i1 = i0 + 1 if i0 < last else last
        f = pos - i0
        out.append(clamp16(samples[i0] * (1.0 - f) + samples[i1] * f))
    return out


def time_stretch(samples, factor, rate=SAMPLE_RATE, win_ms=40):
    """OLA (overlap-add) time stretch. factor > 1 lengthens, < 1 shortens.
    Hann windows with amplitude normalization avoid the level jumps that a
    naive overlap-add would produce."""
    if abs(factor - 1.0) < 0.01 or not samples:
        return list(samples)
    win = max(64, int(rate * win_ms / 1000))
    if win % 2:
        win += 1
    hop_a = win // 2
    hop_s = max(1, int(round(hop_a * factor)))
    target = max(1, int(len(samples) * factor))
    n_out = target + win
    acc = [0.0] * n_out
    wsum = [0.0] * n_out
    window = [0.5 - 0.5 * math.cos(2.0 * math.pi * i / (win - 1))
              for i in range(win)]
    pos_a = 0
    pos_s = 0
    while pos_a + win <= len(samples) and pos_s < n_out:
        for i in range(win):
            idx = pos_s + i
            if idx < n_out:
                acc[idx] += samples[pos_a + i] * window[i]
                wsum[idx] += window[i]
        pos_a += hop_a
        pos_s += hop_s
    return [clamp16(acc[i] / wsum[i]) if wsum[i] > 1e-6 else 0
            for i in range(target)]


def pitch_shift(samples, semitones, rate=SAMPLE_RATE):
    """Shift pitch by semitones WITHOUT changing duration: resample to move
    the pitch, then OLA-stretch back to the original sample count."""
    if not samples or semitones == 0:
        return list(samples)
    original = len(samples)
    ratio = 2.0 ** (semitones / 12.0)
    shifted = _resample_ratio(samples, ratio)
    return time_stretch(shifted, ratio, rate=rate)[:original]


def robot_mod(samples, hz=28.0, depth=0.12, rate=SAMPLE_RATE):
    """Gentle smooth amplitude shimmer for a metallic tint. No square wave."""
    step = 2.0 * math.pi * hz / rate
    return [clamp16(v * (1.0 - depth + depth * 0.5 * (1.0 + math.sin(step * i))))
            for i, v in enumerate(samples)]


def distort(samples, drive=2.2):
    return [clamp16(32767.0 * math.tanh(drive * v / 32767.0)) for v in samples]


def add_echo(samples, delay_ms=180, decay=0.35, rate=SAMPLE_RATE):
    d = max(1, int(rate * delay_ms / 1000))
    out = list(samples)
    for i in range(d, len(out)):
        out[i] = clamp16(out[i] + samples[i - d] * decay)
    return out


# Every effect preserves duration and ends at a consistent, healthy level.
FX_NAMES = ("none", "robot", "chipmunk", "deep", "echo", "monster")


def apply_fx(samples, fx):
    if fx == "none":
        return normalize(samples)
    if fx == "chipmunk":
        return normalize(pitch_shift(samples, 7.0))
    if fx == "deep":
        return normalize(pitch_shift(samples, -6.0))
    if fx == "echo":
        return normalize(add_echo(samples))
    if fx == "monster":
        s = distort(pitch_shift(samples, -9.0), 2.4)
        # distortion raises RMS ~1.6x vs other effects; trim to match
        return normalize(add_echo(s, 130, 0.30), trim=0.62)
    # default: robot — slight downward shift + smooth metallic shimmer
    return normalize(robot_mod(pitch_shift(samples, -2.0)))


def fallback_beep(text_len=0):
    """Used when no TTS backend is available; keeps the pipeline alive."""
    out = []
    for freq, ms in ((660, 90), (880, 90), (520, 130)):
        n = int(SAMPLE_RATE * ms / 1000)
        for i in range(n):
            out.append(clamp16(9000 * math.sin(2 * math.pi * freq * i / SAMPLE_RATE)))
        out.extend([0] * int(SAMPLE_RATE * 0.04))
    return out


# --------------------------------------------------------------------------
# TTS backends
# --------------------------------------------------------------------------
def cloud_tts(text):
    body = json.dumps({
        "model": TTS_MODEL,
        "input": text,
        "voice": TTS_VOICE,
        "response_format": "wav",
    }).encode("utf-8")
    req = urllib.request.Request(
        OPENAI_BASE_URL + "/audio/speech",
        data=body,
        headers={"Authorization": "Bearer " + OPENAI_API_KEY,
                 "Content-Type": "application/json"},
    )
    with urllib.request.urlopen(req, timeout=40) as r:
        return r.read()


def cloud_llm(text):
    body = json.dumps({
        "model": LLM_MODEL,
        "messages": [
            {"role": "system", "content": "You are a cute desk robot. Reply in one short sentence."},
            {"role": "user", "content": text},
        ],
        "max_tokens": 160,
    }).encode("utf-8")
    req = urllib.request.Request(
        OPENAI_BASE_URL + "/chat/completions",
        data=body,
        headers={"Authorization": "Bearer " + OPENAI_API_KEY,
                 "Content-Type": "application/json"},
    )
    with urllib.request.urlopen(req, timeout=40) as r:
        data = json.loads(r.read().decode("utf-8"))
    return data["choices"][0]["message"]["content"].strip()


def system_tts(text):
    """Offline TTS via OS voices. Returns WAV bytes or None."""
    with tempfile.TemporaryDirectory() as td:
        inp = os.path.join(td, "in.txt")
        out = os.path.join(td, "out.wav")
        with open(inp, "w", encoding="utf-8") as f:
            f.write(text)
        system = platform.system()
        try:
            if system == "Windows":
                q_in = inp.replace("'", "''")
                q_out = out.replace("'", "''")
                script = (
                    "Add-Type -AssemblyName System.Speech; "
                    "$s = New-Object System.Speech.Synthesis.SpeechSynthesizer; "
                    "$s.SetOutputToWaveFile('{}'); "
                    "$s.Speak([IO.File]::ReadAllText('{}',[Text.Encoding]::UTF8)); "
                    "$s.Dispose()"
                ).format(q_out, q_in)
                subprocess.run(["powershell", "-NoProfile", "-NonInteractive",
                                "-Command", script], timeout=25, check=True,
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            elif system == "Darwin":
                subprocess.run(["say", "-o", out, "--file-format=WAVE", "-f", inp],
                               timeout=25, check=True)
            else:
                subprocess.run(["espeak", "-w", out, "-f", inp],
                               timeout=25, check=True)
            with open(out, "rb") as f:
                return f.read()
        except (OSError, subprocess.SubprocessError, FileNotFoundError):
            return None


def text_to_samples(text):
    """Returns (samples, spoken_text, backend_name)."""
    spoken = text
    if USE_LLM and OPENAI_API_KEY:
        try:
            spoken = cloud_llm(text)
        except Exception as e:
            print("[llm] failed:", e)

    if OPENAI_API_KEY:
        try:
            raw = cloud_tts(spoken)
            samples, rate = read_wav(raw)
            return resample(samples, rate), spoken, "cloud-tts"
        except Exception as e:
            print("[tts] cloud failed, falling back:", e)

    raw = system_tts(spoken)
    if raw:
        try:
            samples, rate = read_wav(raw)
            return resample(samples, rate), spoken, "system-tts"
        except Exception as e:
            print("[tts] decode failed:", e)

    return fallback_beep(len(spoken)), spoken, "beep-fallback"


# --------------------------------------------------------------------------
# Clip store
# --------------------------------------------------------------------------
def store(samples):
    # Always fade to zero before writing — no DAC pop at start/stop.
    samples = fade_edges(samples)
    wav = write_wav(samples, SAMPLE_RATE)
    cid = NEXT_ID[0]
    NEXT_ID[0] += 1
    CLIPS[cid] = wav
    while len(CLIPS) > MAX_CLIPS:
        CLIPS.popitem(last=False)
    duration_ms = int(len(samples) * 1000 / SAMPLE_RATE)
    print("[clip] id={} bytes={} duration={}ms".format(cid, len(wav), duration_ms))
    return cid, duration_ms


# --------------------------------------------------------------------------
# HTTP
# --------------------------------------------------------------------------
class Handler(BaseHTTPRequestHandler):
    server_version = "StackChanDirector/1.0"

    def log_message(self, fmt, *args):
        print("[http] " + (fmt % args))

    def _json(self, obj, code=200):
        data = json.dumps(obj, ensure_ascii=False).encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def _body(self):
        n = int(self.headers.get("Content-Length", "0"))
        return self.rfile.read(n) if n else b""

    def do_GET(self):
        u = urlparse(self.path)
        if u.path == "/health":
            self._json({"ok": True, "clips": len(CLIPS), "port": PORT,
                        "tts": "cloud" if OPENAI_API_KEY else "system",
                        "fx": DEFAULT_FX})
            return
        m = re.match(r"^/audio/(\d+)\.wav$", u.path)
        if m:
            cid = int(m.group(1))
            if cid not in CLIPS:
                self._json({"error": "not found"}, 404)
                return
            data = CLIPS[cid]
            self.send_response(200)
            self.send_header("Content-Type", "audio/wav")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)
            return
        if u.path == "/":
            html = ("<h3>StackChan Director bridge</h3>"
                    "<p>POST /upload (WAV, ?fx=robot|chipmunk|deep|echo|none) "
                    "&rarr; {\"id\", \"duration_ms\"}</p>"
                    "<p>POST /text (UTF-8 text) &rarr; TTS clip</p>"
                    "<p>GET /audio/&lt;id&gt;.wav</p>"
                    "<p>GET /health</p>").encode()
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(html)))
            self.end_headers()
            self.wfile.write(html)
            return
        self._json({"error": "not found"}, 404)

    def do_POST(self):
        u = urlparse(self.path)
        raw = self._body()
        try:
            if u.path == "/upload":
                qs = parse_qs(u.query)
                fx = qs.get("fx", [DEFAULT_FX])[0]
                samples, rate = read_wav(raw)
                samples = resample(samples, rate)
                samples = apply_fx(samples, fx)
                cid, dur = store(samples)
                print("[upload] fx={}".format(fx))
                self._json({"id": cid, "duration_ms": dur, "text": "", "fx": fx})
                return

            if u.path == "/text":
                text = raw.decode("utf-8", errors="replace").strip()
                if not text:
                    self._json({"error": "empty text"}, 400)
                    return
                samples, spoken, backend = text_to_samples(text)
                cid, dur = store(samples)
                print("[text] backend={} text={!r}".format(backend, spoken[:60]))
                self._json({"id": cid, "duration_ms": dur,
                            "text": spoken, "backend": backend})
                return

            self._json({"error": "not found"}, 404)
        except Exception as e:
            print("[error]", repr(e))
            self._json({"error": str(e)}, 500)


def main():
    print("StackChan Director bridge")
    print("  listening : http://{}:{}".format(HOST, PORT))
    print("  TTS       : {}".format("cloud (OpenAI-compatible)" if OPENAI_API_KEY else "offline OS voice"))
    print("  LLM       : {}".format("on" if (USE_LLM and OPENAI_API_KEY) else "off"))
    print("  default fx: {}".format(DEFAULT_FX))
    print("  Set BRIDGE_HOST in both config.h files to this machine's LAN IP.\n")
    srv = ThreadingHTTPServer((HOST, PORT), Handler)
    srv.daemon_threads = True
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        print("\nbye")
        srv.server_close()


if __name__ == "__main__":
    main()
