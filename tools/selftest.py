import array, io, json, math, os, re, subprocess, sys, time, urllib.request, wave

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
FAIL = []

# ---- 1. packed struct layout ---------------------------------------------
fields = [("magic",4,4),("version",1,1),("type",1,1),("seq",2,2),("targetId",1,1),
          ("face",1,1),("fx",1,1),("fxR",1,1),("fxG",1,1),("fxB",1,1),
          ("yaw",2,2),("pitch",2,2),("speed",2,2),("durationMs",2,2),
          ("audioId",2,2),("audioMs",2,2),("textLen",1,1),("text",177,1),("crc",4,4)]
off, total = 0, 0
align_ok = True
for name, size, align in fields:
    if align > 1 and off % align: align_ok = False
    off += size
total = off
print("struct size =", total, " crc offset =", total - 4, " aligned =", align_ok)
if total != 208 or not align_ok: FAIL.append("struct layout")

hdr = open(os.path.join(ROOT, "stackchan-director/shared/director_protocol.h")).read()
if "sizeof(DirectorPacket) == 208" not in hdr: FAIL.append("static_assert mismatch")

# ---- 2. macro table sanity -----------------------------------------------
mac = open(os.path.join(ROOT, "stackchan-director/cardputer-director/macros.h")).read()
keys = re.findall(r"\{\s*'([^']+)'\s*,", mac)
dup = sorted({k for k in keys if keys.count(k) > 1})
print("macros =", len(keys), " duplicates =", dup)
if len(keys) != 36 or dup: FAIL.append("macro table")

# ---- 3. include paths -----------------------------------------------------
for dp, _, fns in os.walk(os.path.join(ROOT, "stackchan-director")):
    for fn in fns:
        if fn.endswith((".h", ".ino")):
            txt = open(os.path.join(dp, fn), encoding="utf-8", errors="replace").read()
            if "../shared" in txt: FAIL.append("relative include in " + fn)

# ---- 4. live bridge test --------------------------------------------------
env = dict(os.environ, PORT="8799", HOST="127.0.0.1")
proc = subprocess.Popen([sys.executable, os.path.join(ROOT, "stackchan-director/bridge/bridge.py")],
                        env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                        text=True, cwd=ROOT)
base = "http://127.0.0.1:8799"
ready = False
for _ in range(50):
    try:
        urllib.request.urlopen(base + "/health", timeout=1).read()
        ready = True
        break
    except Exception:
        time.sleep(0.2)
print("bridge ready =", ready)
if not ready: FAIL.append("bridge did not start")

def post(path, data, ctype):
    req = urllib.request.Request(base + path, data=data,
                                 headers={"Content-Type": ctype})
    with urllib.request.urlopen(req, timeout=60) as r:
        return json.loads(r.read().decode())

def wav_bytes(seconds=1.0, freq=440):
    n = int(16000 * seconds)
    a = array.array("h", [int(12000 * math.sin(2 * math.pi * freq * i / 16000)) for i in range(n)])
    buf = io.BytesIO()
    with wave.open(buf, "wb") as w:
        w.setnchannels(1); w.setsampwidth(2); w.setframerate(16000)
        w.writeframes(a.tobytes())
    return buf.getvalue()

def check_clip(cid, tag):
    with urllib.request.urlopen("{}/audio/{}.wav".format(base, cid), timeout=10) as r:
        raw = r.read()
    with wave.open(io.BytesIO(raw), "rb") as w:
        print("  {} -> id={} rate={} frames={} bytes={}".format(tag, cid, w.getframerate(), w.getnframes(), len(raw)))
        return w.getnframes() > 1000 and w.getframerate() == 16000

if ready:
    health = json.loads(urllib.request.urlopen(base + "/health", timeout=5).read())
    print("health =", health)

    r = post("/upload?fx=robot", wav_bytes(), "audio/wav")
    print("upload =", r)
    if not (r.get("id") and r.get("duration_ms", 0) > 500): FAIL.append("upload reply")
    else:
        if not check_clip(r["id"], "upload"): FAIL.append("upload wav invalid")

    r2 = post("/upload?fx=chipmunk", wav_bytes(0.6, 660), "audio/wav")
    print("chipmunk =", r2)
    if r2.get("duration_ms", 0) <= 0: FAIL.append("chipmunk reply")

    r3 = post("/text", "hello stackchan".encode(), "text/plain; charset=utf-8")
    print("text =", r3)
    if not (r3.get("id") and r3.get("backend")): FAIL.append("text reply")
    else:
        if not check_clip(r3["id"], "text"): FAIL.append("text wav invalid")

proc.terminate()
try:
    out = proc.communicate(timeout=5)[0]
    print("--- bridge log ---")
    print("\n".join(out.splitlines()[:14]))
except subprocess.TimeoutExpired:
    proc.kill()

print("\nRESULT:", "PASS" if not FAIL else "FAIL " + ", ".join(FAIL))
sys.exit(1 if FAIL else 0)
