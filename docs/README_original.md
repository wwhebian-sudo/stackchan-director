# StackChan Director

把 **Cardputer ADV** 变成 **StackChan** 的「导演控制台」：一端出键盘和内容，一端出脸、动作和声音。

> **当前状态（2026-12-08）**：三个玩法全部**纯设备直连**，不需要电脑、不需要路由器、不需要 `bridge.py`、不需要 HTTP。
> 两端固定在同一个 2.4G 信道（默认 6），**固件内不含任何 SSID / 密码 / IP**。
> 录音采样后由 ESP-NOW 分片直发，StackChan 在本地 PSRAM 里做变声并播放。
> **打字朗读（TTS）已移除**，按 `Enter` 只把文字作为字幕显示，不发声。
> **独立的「提词器」TEXT 模式已取消**：它和腹语模式里的 `Enter` 完全重复，现在 `Tab` 只在「导演台 ↔ 腹语」两档切换，发字幕统一在腹语模式。
> 下方「历史回退路径」一节是旧 HTTP / TTS 链路的存档，保留作回退参考（两端 `VOICE_DIRECT 0` 可切回）。

实现的玩法（对应两个模式）：

| 玩法 | 做什么 | 需要什么 |
|---|---|---|
| **56 键导演台**（MACRO） | 每个键 = 表情 + 转头角度 + RGB 灯效 + 时长，现场即兴演表情，像 DJ 打碟 | 两台设备，仅 ESP-NOW |
| **字幕 / 弹幕**（VOICE 下按 `Enter`） | 键盘打字，回车把文字推到 StackChan 屏幕下方字幕条，嘴会跟着动 | 同上 |
| **AI 腹语术**（VOICE 下按 `Space`） | 对着 Cardputer 麦克风说话 → ESP-NOW 分片传原始 PCM → StackChan 本地变声 → 用自己的扬声器说出来，嘴型按实时 PCM 振幅开合 | 同上，无需电脑 |

链路：`麦 → 16k 采集 → 2:1 抽取为 8k → 切成 272 个 177 字节分片 → ESP-NOW 广播 → 缺片重传(ARQ) → 本地 DSP → WAV 头 → playWav()`。

---

## 架构

```
  Cardputer ADV (导演)                StackChan (演员)
  ┌───────────────────┐              ┌──────────────────────┐
  │ 56 键 / 1.14" 屏   │              │ 程序化表情 / 双舵机    │
  │ MEMS 麦 / SD / IR  │  ESP-NOW    │ 12 RGB LED / 扬声器    │
  │                   │ ──────────> │ 字幕条 / 嘴型同步      │
  │  PCM 分片直传 + NACK 补片 + DONE 确认（纯 ESP-NOW）      │
  └───────────────────┘              └──────────────────────┘
        指令 / 音频(208 B 包)          本地 DSP + 内存播放
```

设计要点：所有数据都装进 **208 字节的 ESP-NOW 包**。音频按 177 字节切片广播，接收端用位图记录缺片并回 `MSG_AUDIO_NACK` 请求补发，收齐后回 `MSG_AUDIO_DONE` 确认播放。`bridge.py` 只作为 `VOICE_DIRECT 0` 时的旧路径保留。

协议定义在 `shared/director_protocol.h`（母版），同步副本在两端 sketch 目录里 —— Arduino IDE 不会打包上级目录的头文件，所以**改完母版记得同步**，命令见文件头注释。

---

## 准备工作

**硬件**：StackChan（K151）、Cardputer ADV（K132-ADV）、USB-C 数据线 ×2。两台设备开机即可用，**不需要电脑**；若附近有 2.4G WiFi，两端会顺手连上用来同步 ESP-NOW 的实际信道（连不上也能跑，只是要两端把 `DIRECTOR_WIFI_CHANNEL` 写成一致）。

**软件**：
- Arduino IDE + M5Stack 板卡包（选择 `M5Cardputer` / `M5Stack CoreS3`）
- 库：`M5Unified`、`M5GFX`、`M5Cardputer`、`StackChan-BSP`（及其要求的 `IRremoteESP8266`、`M5Unit-NFC`）
- 汉字点阵字库由 `tools/gen_cn_font.py`（需 Python + Pillow）生成，产物 `cn_font.h` 已随工程提交，**改 UI 文案才需要重跑**
- `bridge/bridge.py` 是 `VOICE_DIRECT 0` 时的历史回退路径，正常玩法用不到

---

## 快速开始（当前纯直连模式）

1. 两端 `config.h` 都保持 `USE_BRIDGE 0`、`VOICE_DIRECT 1`，且 `DIRECTOR_WIFI_CHANNEL` 相同（默认 6）。**固件里没有任何 SSID / 密码 / IP**，开机不连任何路由器。
2. 分别打开两个 `.ino` 烧录（两端必须一起烧）。StackChan 刷机前先看文末「恢复出厂固件」。
3. 开机。Cardputer 顶栏显示「连接 / 直连 / 频6」表示 ESP-NOW 链路已通（每 4 秒一次心跳 ACK）。
4. 按 `1` 试试 —— StackChan 应该笑、转头、亮灯；`Tab` 切到腹语模式，打字回车看字幕，按 `1`~`6` 选效果、按空格录音。

**全程不需要路由器、电脑或任何服务**。ESP-NOW 直接在同一固定 2.4G 信道上广播；换信道要两端一起改、一起重烧。

> 旧版说明（Level 1 / Level 2、HTTP 上传、系统 TTS）已归档到下方「历史回退路径」一节；把两端 `VOICE_DIRECT` 改回 `0` 才会走那条链路。

### 脸的方向

`M5StackChan.begin()` 之后面板处于 **240×320 竖屏（rotation 0）**，但官方 BSP 示例
（`examples/NFC/Detect/Detect.ino`）会执行 `if (lcd.width() < lcd.height()) lcd.setRotation(1)`，
把画面转到 **320×240 横屏**才是正的方向。本工程的设计稿本身就是 320×240，所以
**rotation 1 是 1:1 精确映射、不变形**；rotation 0/2 会把整幅画旋转 90°（两眼上下叠、
嘴变成侧边一根竖条），且因非等比缩放把脸拉长。

| rotation | 尺寸 | 实际观感 |
|---|---|---|
| `0` | 240×320 | 侧躺（两眼上下排列、嘴变竖条）—— BSP 初始值 |
| `1` | 320×240 | **正立，默认** |
| `2` | 240×320 | 侧躺 + 上下颠倒 |
| `3` | 320×240 | 正立但上下颠倒 |

`face.h` 把 320×240 设计稿按实际宽高自动缩放，改 rotation 不用动任何坐标。两办法：

- **实时试**：在 StackChan 的 USB 串口发 `0` / `1` / `2` / `3`，立刻切换，不用重烧
- **固化**：改 `stackchan-actor/config.h` 的 `FACE_ROTATION` 后重烧

> 若烧成 `1` 后脸是上下颠倒（嘴在眼睛上方），串口发 `3` 即可，然后把默认值改成 3。
> 启动时串口会打印 `[actor] probe rot=0 -> 240x320` 等四行实测值，以及最终的
> `[actor] rot=1 -> 320x240 scale=1.00/1.00`。

### 变声效果（纯本地 DSP）

六种效果在 StackChan 的 ESP32-S3 上由 `stackchan-actor/audio.h` 实时算出，不经过网络。算法是从 `bridge.py` 移植过来的：**保持原时长变调**（重采样 + OLA 时间拉伸，不再把 3 秒拖成 3.57 秒）、响度归一化、首尾 25 ms 淡入淡出（消除结尾爆音）。

| 键 | 效果 | 处理 |
|---|---|---|
| `1` | 原声 | 仅响度归一 + 淡入淡出 |
| `2` | 机器人 | −2 半音 + 28 Hz 平滑调幅 |
| `3` | 花栗鼠 | +7 半音 |
| `4` | 低沉 | −6 半音 |
| `5` | 回声 | 180 ms / 0.35 衰减 |
| `6` | 怪兽 | −9 半音 + tanh 失真 + 130 ms 回声（单独降 0.62 增益） |

### 可靠性：ARQ 补片与诚实的「已播放」

ESP-NOW 广播没有 ACK，3 秒 8 kHz 音频要发 **272 个 177 字节分片**。早期版本高速连发 + WiFi modem sleep，实测只收到 17~33 / 272 片，于是出现「ADV 显示已播放、StackChan 却显示 audio failed」。现在的做法：

- 两端 `esp_wifi_set_ps(WIFI_PS_NONE)` 关闭 modem sleep（这是丢掉 88% 分片的主因）
- `sendRaw()` 等 `onSent()` 回调 + `delay(2)` 匀速发送，不再无脑入队
- StackChan 用位图记录收到的分片；`MSG_AUDIO` 命令到达时若没收齐，回 `MSG_AUDIO_NACK`（1 bit/片的缺失图），Cardputer **只补缺片**
- 收齐 → 本地 DSP → `playWav()` 开始播放后才回 `MSG_AUDIO_DONE`
- Cardputer 只有收到 `DONE` 才显示 `已播放`；超过 6 轮仍无确认显示 `发送未确认`（黄色）。**不再有假成功**
- 超时只重发一条命令，不盲目重放 272 片——否则迟到的分片会覆写正在播放的 DMA 缓冲区
- 播放完成后保留分片状态并拦截同 id 的迟到片，2 秒后才允许新 clip 复用该 id（防重启后 id 撞车）
- 分片期间串口日志每 64 片才打一行，避免 115200 波特 UART 洪水饿死主循环

一次成功的录音，串口应该长这样：

```
[voice] beamed clip #27431 272 slices (272 sent) in 2005ms
[actor] clip #27431 268/272 -> NACK 34 bytes
[voice] resent 4/272 slices for clip #27431
[actor] clip #27431 slices=272 fx=1 -> playing
[director] VOICE #27431 3000ms confirmed
```

---

## 历史回退路径（`VOICE_DIRECT 0`）

早期版本把录音 POST 到电脑上的 `bridge/bridge.py`，StackChan 再 HTTP GET WAV；「打字朗读」(TTS) 也依赖它。**用户明确要求脱离电脑后，这条链路已从正常路径移除，TTS 功能已删除**（现在按 `Enter` 一律只发字幕）。以下代码仅作回退保留：

- `bridge/bridge.py`：`/upload` 变声、`/text` 系统/云端 TTS、`/audio/<id>.wav`
- `tools/start_bridge.bat`：一键起服务（隔天电脑重启后桥接消失曾导致「语音失败：网络错误」）
- `voice::recordAndUpload()` / `audio::fetchAndPlay()`：把两端 `VOICE_DIRECT` 改成 `0` 后启用

仅回退路径有效的环境变量：`PITCH_FX` / `OPENAI_API_KEY` / `OPENAI_BASE_URL` / `USE_LLM` / `LLM_MODEL` / `TTS_MODEL` / `TTS_VOICE` / `PORT` / `HOST`。当前纯直连固件不读取它们。

---

## 键位表

`Tab` 在 `MACRO`（导演台）↔ `VOICE`（腹语 + 字幕）两档之间切换；`Opt` 键直接回 MACRO（Cardputer 的键盘库没有实现 Esc 按键事件，ESC 在键位表里映射为 `0x00`，所以用键盘左下角的 Opt 代替）。

> 原先的第三个模式 `TEXT`（提词器）已取消：它与 VOICE 下按 `Enter` 发字幕是同一份代码、同一个效果，留着只是多按一次 `Tab`。

### 第 1 排：纯表情

| 键 | 宏 | 键 | 宏 |
|---|---|---|---|
| `1` | HAPPY | `6` | SURP |
| `2` | LAUGH | `7` | SHOCK |
| `3` | SAD | `8` | LOVE |
| `4` | CRY | `9` | WINK |
| `5` | ANGRY | `0` | COOL |

### 第 2 排：看 / 转头

| 键 | 宏 | 键 | 宏 |
|---|---|---|---|
| `q` | LOOK-L | `y` | TILT-R |
| `w` | LOOK-UP | `u` | SPIN-L |
| `e` | LOOK-R | `i` | SPIN-R |
| `r` | LOOK-DN | `o` | HOME |
| `t` | TILT-L | `p` | NO-NO |

### 第 3 排：灯效台

| 键 | 宏 | 键 | 宏 |
|---|---|---|---|
| `a` | RED | `g` | PINK |
| `s` | GREEN | `h` | FLASH |
| `d` | BLUE | `j` | CHASE |
| `f` | RAINBW | `k` | LIGHTS-OFF |
| | | `l` | SLOW-RNB |

### 第 4 排：组合大动作

| 键 | 宏 | 键 | 宏 |
|---|---|---|---|
| `z` | CRY-L | `c` | CONFUS |
| `x` | LAUGH-R | `v` | NOD |
| `b` | SHY | `n` | SLEEP |
| `m` | DIZZY | | |

### 全局控制键

| 键 | 作用 |
|---|---|
| `Opt` | 直接回到 MACRO 模式并清空输入（代替 Esc） |
| `;` `,` `.` `/` | 头部微调：上 / 左 / 下 / 右（每次 10°） |
| `[` `]` | 切换 Receiver ID（0 = 广播群控；多台时给每台设不同 `ACTOR_ID` 分组） |
| `-` `=` | 全局速度增减 100（在每个宏自带速度上叠加偏移） |
| `Enter` | VOICE：发送字幕（不朗读）；MACRO：重发 HOME |
| `Backspace` / `Del` | 删除一个字符 |
| `Space` / `G0` | VOICE 模式开始录音，固定 `RECORD_SECONDS` 秒（默认 3 秒） |
| `1`~`6`（VOICE 模式） | 实时切换变声效果：`1` 原声 / `2` 机器人 / `3` 花栗鼠 / `4` 低沉 / `5` 回声 / `6` 怪兽；屏幕显示当前效果，无需重烧 |

六种效果都**保持原时长、原语速**，只改音色与音高；响度归一化 + 首尾淡入淡出，录多大声播出来都一致、结尾无爆音。效果顺序与 `bridge.py` 的 `FX_NAMES` 保持一致。

**状态文案是诚实的**：`已播放` 只在收到 StackChan 的 `MSG_AUDIO_DONE` 后显示；只发出去但没收到确认会显示 `发送未确认`（黄色），不会再出现「ADV 说已播放、StackChan 却报 audio failed」。

**录音只有前 3 秒，后面不是录音**：一次录音从按键到出声约 6 秒，屏幕分三段显示、进度条换色，别看着条还在动就一直说话：

| 阶段 | 屏幕 | 时长 | 进度条 |
|---|---|---|---|
| ① 采集 | `录音中 3 秒`（红） | 3 s | 0→50% |
| ② 发送 272 个 PCM 分片 | `发送分片中`（青） | ~1.8 s | 50→95% |
| ③ NACK 补片 / 等 DONE | `等待播放确认`（黄） | ~1 s | 95→100% |

播放时长恒等于录音时长：8000 Hz × 3 s = 24000 采样 = 48000 字节 = 272 片，接收端拼成 44 字节 WAV 头 + 48000 字节 PCM，按头里的 8000 Hz 播放正好 3 秒。两端串口都会打印实测值（`wall=`、`expected_play=`、`samples=`、`playback=`），可直接比对。想录更长改 `config.h` 的 `RECORD_SECONDS`，但要同步扩 `stackchan-actor/audio.h` 的 DSP workspace（`ACC_BYTES` / `TMP_BYTES` 目前按 3~4 秒预算）。

改宏只需编辑 `cardputer-director/macros.h` 里的 4 个数组。

---

## 关于中文

**Cardputer 界面文案已全部中文化**：`tools/gen_cn_font.py` 用 `simhei.ttf` + Pillow 扫描源码里的 CJK 字符，生成 16×16 点阵字模编译进 `cn_font.h`（当前 260 字 / 6800 字节），`cn_text.h` 按 UTF-8 逐字绘制，ASCII 仍走内置字体。不依赖 SD 卡、不需要中文字体文件。**改动 UI 里的汉字后要重跑生成脚本补字模**，否则屏幕会缺字。

音效名分两套：`g_fxNames`（中文，给屏幕）和 `g_fxKeys`（英文，仅旧桥接 `?fx=` 参数用），避免中文进 URL。

**StackChan 的字幕条仍只支持 ASCII**：LovyanGFX 默认字体没有 CJK 字形，Cardputer 端会拦截非 ASCII 输入并提示「暂只支持英文输入」。新版 `face.h` 改为在 PSRAM sprite 上离屏绘制，旧的 `LOAD_CJK_FONT` / `/cjk.vlw` 方案已不适用；若要中文字幕，需要像 Cardputer 那样做点阵字模，用 `drawBitmap` 逐字画到 sprite 上。

---

## 踩坑清单

- **信道**：现在两端都**不连 AP**，直接用 `esp_wifi_set_channel(DIRECTOR_WIFI_CHANNEL)` 固定在同一个 2.4G 信道（默认 6）。两端必须一致、必须一起重烧。历史上曾借 `WiFi.channel()` 跟随路由器（实测 ch=11）来修静默丢包，那是"直连"名不副实的依赖，已移除：固件不再含任何 SSID/密码/IP，开机也省掉 12 秒连接等待。注意 **STA 已关联 AP 时不要调 `esp_wifi_set_channel`**，会走 IPC 任务、可能触发 `Stack canary` 崩溃；现在没有关联，调用是安全的。
- **ESP-NOW 回调里不要 `Serial.printf`**：连上 WiFi 后回调栈很小，曾导致 Cardputer `ipc1` 栈保护反复重启；现在所有打印都放在 `loop()` 里。分片洪流期间还要限流打印，否则 115200 波特 UART 会饿死主循环。
- **关掉 WiFi modem sleep**：ESP32 默认在 DTIM 周期间打盹，2 秒的音频分片突发会大面积打在「聋」耳朵上。两端 `esp_wifi_set_ps(WIFI_PS_NONE)`（`esp_now_init()` 之后再调一次，有些内核会重置它）。
- **`esp_now_send` 返回 OK 只代表入队**：几百个包无脑连发会打爆 WiFi 任务。用 `sendRaw()` 等 `onSent()` 回调 + 匀速发送。
- **广播没有 ACK，必须自己做 ARQ**：靠「发 3 份」只对单条命令有效，对 272 个分片无效。用 NACK 位图补片 + DONE 确认，详见「可靠性」一节。
- **别让迟到分片覆写正在播放的缓冲区**：`playWav()` 是直接从 `g_buf` 流式读取的。播放成功后要保留 clip 状态并丢弃同 id 的迟到片；超时时只重发命令，不要盲目全量重放。
- **状态提示要反映真实链路结果**：曾经 `beamAudio()` 只要命令发出去就显示「已播放」，而 StackChan 因为缺片显示 `audio failed`。现在只有收到 `MSG_AUDIO_DONE` 才报成功。
- **心跳别覆盖命令邮箱**：actor 用单槽 `g_pending`，PING 曾覆盖掉刚到的 MSG_AUDIO；现在心跳只回 ACK、不占邮箱。
- **脸的方向**：BSP 初始是 240×320 竖屏（rotation 0），会把脸转 90° 侧躺；必须用官方示例的 `FACE_ROTATION 1`（320×240 横屏）才是正立。向 StackChan 串口发 `0`~`3` 可实时切换（见「脸的方向」）。
- **画面闪烁与「脸太僵」其实是同一个矛盾**：最早 `face::render()` 每 40 ms 无条件 `fillScreen()` 全屏重绘 → 严重屏闪；后来改 dirty check，不闪了，但脸也彻底不动了（用户反馈「僵硬、不顺滑、不美观」）。现在用 PSRAM `LGFX_Sprite` 做整帧离屏绘制 + 一次 `pushSprite()`，既看不到擦除中间态，又能持续动画。背景预烘焙一份，每帧 memcpy 恢复即可，不用重复画大椭圆。
- **表情手感怎么调**：`stackchan-actor/face.h` 顶部 `FACE_FRAME_MS`（帧间隔，默认 40 ms）、`FACE_MORPH_TAU`（过渡时间常数，默认 100 ms，越小越利落），各表情目标参数在 `preset()`，配色在 `facecol`。改完只需重烧 StackChan，协议和 Cardputer 都不用动。
- **刷机会覆盖出厂固件**：刷了本工程后，AI Agent、手机 App、App Center 都不能用。恢复：`M5Burner → 搜索 StackChan → 勾选 Only Official → 烧最新出厂固件`；Cardputer 用 `M5Burner → Cardputer UiFlow2` 或官方 EasyLoader。遥控器套件的官方固件源码在 `m5stack/StackChan` 仓库 `remote/code/`，本工程没有动它。
- **别硬掰舵机**：不确定是否通电时不要强转。代码把 pitch 钳在 50~850（5°~85°），yaw 钳在 ±1280。
- **Cardputer 充电**要把侧边电源开关拨到 `ON`；插了 3.5 mm 耳机后扬声器功放自动关闭。录音需要麦，开关 OFF 时会出现 `silent mic` / `oom`。
- **Cardputer 无 PSRAM**：反复 malloc/free 96 KB 缓冲会碎片化，第 8 次录音即使 `heap=265516` 也分不出连续块。大缓冲开机分配一次永久复用。

---

## 验证状态

### 最新：完全独立直连（2026-12-08 22:20）

- 两端 `USE_BRIDGE 0`、固定信道 6、**开机不连任何 AP**；固件与发布镜像内 `SSID/密码/IP` 明文计数均为 **0**
- 两端编译：Cardputer **911,813 B**（69%）、StackChan **935,705 B**（29%）；旧 HTTP 回退代码被条件编译裁掉，体积反而变小
- 两端烧录成功（`COM12` / `COM9`，`Hash of data verified`）。StackChan 又遇 USB CDC 挂死，这次用 **1200bps touch 复位**唤醒成功（`esptool chip_id` 正常）后一次刷成 —— 比等它自行恢复快
- 启动后 `[director] ACK #N link=UP` 每 4 秒稳定，证明两端在固定 ch=6 上已互通
- 发布镜像：`_dist/Cardputer-Director-v1.1-standalone-full.bin`（977,712 B）、`_dist/StackChan-Actor-v1.1-standalone-full.bin`（1,001,600 B）。含密码的 v1.0 镜像已删除，不要再上传
- 协议母版与两份 sketch 副本 md5 一致；中文字库 258 字模，源码 153 汉字零缺失
- **待真机复验**：改固定信道后录一次音，确认 `confirmed` 与补片率没有退化

### 上一轮：纯直连 + ARQ（借 AP 同步信道 ch=11）
- **真机连测 11 次全部成功**（`_direct_arq.txt`，20:19~20:23）：11 次 `VOICE #N ... confirmed`，**0 次 `unconfirmed`、0 次 `audio failed`**；每轮 NACK 只缺 2~3 片，一次补片即收齐。样例：
  ```
  [voice] beamed clip #2593 272 slices (262 sent) in 1875ms
  [director] ARQ round 1 reply=8
  [voice] resent 2/272 slices for clip #2593
  [director] VOICE #2593 3000ms confirmed
  ```
- **第二轮真机复验通过（20:45~20:50，合并模式 + 三阶段 UI 的新固件）**：7 次连录 **7/7 `confirmed`**，0 失败、**0 次 NACK 补片**（272 片一次收齐，比首轮更稳）。实测时长完全对齐：
  ```
  [voice] captured 188 chunks, 0 failed ... wall=3026ms samples=24000/24000 expected_play=3000ms
  [voice] beamed clip #10488 272 slices (272 sent) in 1765ms pcm=48000B playback=3000ms @8000Hz
  [actor] clip #10488 slices=272 fx=0 -> playing
  [director] VOICE #10488 record=3026ms -> confirmed
  ```
- `20:48:51 [ACTOR] rx#70 type=2` 证明**去掉 TEXT 模式后，腹语模式 `Enter` 发字幕仍正常到达** StackChan，且全程无 `/text` 请求、无网络错误。
- `Tab` 两档、三阶段分色文案、Cardputer 侧实测时长日志已随固件生效；StackChan 侧 `samples=` / `playback=` 日志在 20:52 补刷后，下次录音即可打印确认。
- 注意：日志里 `captured 188 chunks, 0 failed` 的 `failed` 是「采集失败块数」字段名，`grep failed` 会误命中，别当成链路失败。

- **表情渲染重写（2026-12-08 21:20）**：用户反馈「表情很僵硬、不顺滑不美观」。根因是 16 个表情都是硬编码的矩形 / 三段折线，按键瞬间切换、之后完全静止（dirty check 为了防屏闪把动画也一起去掉了）。改为参数化连续脸：贝塞尔曲线眼睛与嘴、抗锯齿圆头描线 + 柔边辉光、瞳孔高光、腮红晕染、表情间约 300 ms 插值 morph、随机眨眼 / 呼吸浮动 / 目光游移、说话嘴型低通滤波；PSRAM `LGFX_Sprite` 整帧双缓冲消除动画闪烁。StackChan 固件 **939,665 B**，`COM9` 烧录成功，串口触发重建确认 `[actor] rot=1 -> 320x240 scale=1.00/1.00 sprite=yes`，ACK 每 4 s 稳定、无崩溃重启。为不干扰 ESP-NOW，音频分片突发期间降到 10 fps、空闲 12 fps、表演 / 说话时 25 fps。Cardputer 未改动、无需重烧。

> ARQ 链路已由 11 次真机连录验证通过；本节其余内容是旧 HTTP 桥接时代的历史记录。

### 历史验证记录（2026-12-01 ~ 12-02，HTTP 桥接时代）

已在真实硬件上完成编译、烧录与链路验证（2026-12-01，Windows + arduino-cli 1.6.0）：

- 协议包 `__attribute__((packed))` 布局 208 字节，`uint16/uint32` 字段全部自然对齐，`crc` 偏移 204，未超 ESP-NOW 250 字节上限
- 36 个宏键无重复，所有 `#include` 均为 sketch 内相对路径
- `bridge.py` 端到端实测：`/health`、变声上传（1 s → 1.19 s）、chipmunk（0.6 s → 0.41 s）、`/text` 走 Windows System.Speech 成功合成 2.1 s / 16 kHz WAV、WAV 回读校验通过
- **两端 Level 2 固件编译 + 烧录通过**：Cardputer 934,425 B（71% / 1.25 MB 分区）、StackChan 950,033 B（30% / 3 MB 分区）
- **WiFi / 自动信道**：`192.168.1.XXX` 与 `192.168.1.XXX`，实际信道 **11**（配置里写的是 6，自动跟随生效）
- **ESP-NOW 双向链路**：PING → ACK 往返，顶栏 `LINK` 亮
- **AI 腹语术全链路打通**（串口触发一次 TTS 的实测日志）：
  ```
  [director] bridge /text -> HTTP 200 (82 bytes)
  [director] VOICE #7 2114ms sent=3 queued=1
  [actor] rx#4 type=3 len=208 reject=0
  [actor] RX type=3 face=15 fx=2 audioId=7 target=0
  [actor] audio GET #7 -> HTTP 200
  [actor] audio #7 67692 bytes @16000Hz playing
  ```
  播放次数 = 1（重传去重生效）。StackChan 用自身扬声器播放，嘴型由实时 PCM 振幅驱动，脸切到 `FACE_TALK`，转头随包里的 yaw/pitch 同步。
- **真实 MEMS 麦录音 → 变声 → 扬声器口型同步实测通过**（2026-12-02，在 Cardputer 上 `Tab→VOICE→空格` 对麦讲话）：
  ```
  [director] VOICE #2 3571ms sent=3 queued=1
  [director] bridge /upload?fx=robot -> HTTP 200 (57 bytes)
  [actor] rx#19 type=3 len=208 reject=0 cmds=1 bad=0
  [actor] RX type=3 face=15 fx=2 audioId=2 target=0
  [actor] audio GET #2 -> HTTP 200
  [actor] audio #2 114328 bytes @16000Hz playing
  ```
  3571 ms × 16000 Hz × 2 B ≈ 114272 B，加 44 B WAV 头正好等于播放器收到的 114328 B —— 证明播的是本次录音的 robot 变声结果而非旧缓存。录音结束时的 `I2S: i2s_driver_uninstall ... port 1 has not installed` 是无害警告，可忽略。
- 屏幕方向实测：`rot=0/2 → 240x320`（竖屏、画面侧躺）、`rot=1/3 → 320x240`（横屏、画面正立）；按官方 BSP 示例确定默认 `FACE_ROTATION 1`，此时设计为 1:1 精确映射

- **变声重做 + 9 连发压力测试通过**（2026-12-02 晚）：旧算法 `ratio=0.84` 把 3 s 拖成 3.57 s、48 Hz 方波调幅造成颤抖、峰值归一导致音量小。改为按半音变调 + OLA 时间拉伸保持原时长、RMS 归一、平滑正弦微颤，并新增 6 种可实时切换的效果。压力测试 9 次连录：`oom=0`、全部 `captured 188 chunks 0 failed` + `HTTP 200` + `VOICE #N 3000ms`，六种 fx 参数逐一验证正确。
  - 关键修复：Cardputer ADV 无 PSRAM，反复 malloc/free 96 KB 缓冲会把内部堆切碎（`heap=265516` 却分不出 96 KB 连续块），第 8 次起 `oom`。改为 `static s_wavBuffer` 分配一次永久复用。
  - 静音不再假装成功：`Mic.record()` 失败填 0 仍会返回 HTTP 200，现在测 PCM 的 RMS，`rms<40` 判 `silent mic`；失败原因同步打串口（以前只在 LCD 上）。

真机调试修掉的问题：`KeysState` 无 `esc`/`backspace`（改 `Opt` + `del`）、BSP 需要 C++14+（加 `-std=gnu++17`）、脸侧躺 90°（误把官方 `setRotation(1)` 读成竖屏，默认值由 `0` 改回 `1`；设计稿本身是 320×240 横屏，`rot=1` 才是 1:1）、回调栈溢出、心跳覆盖邮箱、HTTP 后 ESP-NOW 丢包、无 PSRAM 设备的堆碎片化 oom。

改完代码可以跑 `python tools/selftest.py` 复验协议布局、宏表和桥接链路。

---

## 本机环境与命令行重烧

| 项 | 值 |
|---|---|
| 板卡包 | `m5stack:esp32@2.1.4`（Arduino-ESP32 2.x，默认 `-std=gnu++11`） |
| 库 | M5Cardputer 1.1.1 / M5Unified 0.2.20 / M5GFX 0.2.27 / M5StackChan 1.0.1 |
| **StackChan** | `COM9`，16 MB flash，MAC `XX:XX:XX:XX:XX:XX`，FQBN `m5stack:esp32:m5stack_cores3` |
| **Cardputer ADV** | `COM12`，8 MB flash，MAC `XX:XX:XX:XX:XX:XX`，FQBN `m5stack:esp32:m5stack_cardputer` |
| 当前烧录的配置 | 两端 `USE_BRIDGE 0` + `VOICE_DIRECT 1` + 固定信道 6（完全独立，无 AP / 无凭据 / 无 IP），`FACE_ROTATION 1`（正立） |
| 网络 | 不连接任何网络；ESP-NOW 在固定 2.4G 信道 6 上广播。旧版曾借 `YOUR_WIFI_SSID` (ch=11) 同步信道，现已移除 |

> COM 口会随插拔变化，换电脑后用 `arduino-cli board list` / esptool `chip_id` 重新认；16 MB flash + `ffat` 分区的是 StackChan(CoreS3)，8 MB + `spiffs` 的是 Cardputer。

**踩坑：C++ 标准**。M5StackChan 1.0.1 内部的 `uitk` 头文件用了 C++14 的 `constexpr auto` 返回类型推导，而板卡包 2.1.4 按 `-std=gnu++11` 编译。所以**直接用 Arduino IDE 图形界面编译 StackChan 端会报错**（`deduced return type only available with -std=c++14`）。命令行给该端加一个构建参数即可，不改任何全局文件：

```bash
CLI="$HOME/AppData/Local/arduino-cli/arduino-cli.exe"
ROOT="C:/Users/<you>/WorkBuddy/2026-11-29-22-38-11"

# Cardputer ADV (COM12)
"$CLI" compile --fqbn m5stack:esp32:m5stack_cardputer \
  --build-path "$ROOT/_build/cardputer" "$ROOT/stackchan-director/cardputer-director"
"$CLI" upload --fqbn m5stack:esp32:m5stack_cardputer --port COM12 \
  --build-path "$ROOT/_build/cardputer"

# StackChan (COM9) -- 注意 C++17 参数只在 compile 时需要，upload 不接受它
"$CLI" compile --fqbn m5stack:esp32:m5stack_cores3 \
  --build-property "compiler.cpp.extra_flags=-std=gnu++17" \
  --build-path "$ROOT/_build/actor" "$ROOT/stackchan-director/stackchan-actor"
"$CLI" upload --fqbn m5stack:esp32:m5stack_cores3 --port COM9 \
  --build-path "$ROOT/_build/actor"
```

若坚持用 Arduino IDE，可在板卡包目录 `AppData/Local/Arduino15/packages/m5stack/hardware/esp32/2.1.4/` 新建 `platform.local.txt` 并写一行 `compiler.cpp.extra_flags=-std=gnu++17` —— 这会影响该板卡包下所有工程，自行取舍。

串口都是 115200。复位后能看到启动日志与每 4 s 一次的 `[director] ACK #N link=UP`；在 Cardputer 串口输入一行文字回车等价于按一次 `Enter`（**只发字幕，不再触发 TTS**）；在 StackChan 串口发 `0`~`3` 可实时切换脸的方向。注意：用串口工具打开 COM 口时 DTR/RTS 可能复位设备，抓启动日志要给足 10~15 s 再发指令。

双串口抓日志：`python -u _monitor.py 900`（工作区根目录，输出到 `_direct_arq.txt`，`[CARD]` / `[ACTOR]` 前缀区分两端）。

---

## 文件清单

```
stackchan-director/
├── README.md                     本文档
├── shared/
│   └── director_protocol.h      协议母版（208 B 包 / NACK / DONE，改动后同步到两端）
├── cardputer-director/          烧到 Cardputer ADV
│   ├── cardputer-director.ino   主程序：模式切换 / 按键 / 字幕 / ARQ 提交循环
│   ├── config.h                 ⚙ 先改这里（VOICE_DIRECT / WiFi / 采样率）
│   ├── director_protocol.h      协议副本
│   ├── macros.h                56 键宏表（中文标签）
│   ├── transport.h              ESP-NOW / ACK / 发送流控 / NACK·DONE 收信
│   ├── ui.h                    中文小屏仪表盘 + 真实录音进度条
│   ├── cn_text.h               UTF-8 逐字绘制（汉字走点阵）
│   ├── cn_font.h               自动生成的 16×16 汉字点阵（260 字）
│   └── voice.h                 录音 → 8 kHz PCM → 分片直传 → 缺片补发
├── stackchan-actor/             烧到 StackChan
│   ├── stackchan-actor.ino
│   ├── config.h                 ⚙ 先改这里（VOICE_DIRECT / FACE_ROTATION）
│   ├── director_protocol.h      协议副本
│   ├── actor.h                  接收 / NACK·DONE 回复 / 灯效 / 状态机
│   ├── face.h                   16 种参数化曲线表情 / 插值过渡 / 眨眼呼吸 / PSRAM 双缓冲 / 字幕
│   └── audio.h                  分片拼装 / 本地 DSP 六种变声 / 内存播放 / 嘴型
├── bridge/
│   └── bridge.py                [历史回退] Python 变声 / TTS / 可选 LLM
└── tools/
    ├── gen_cn_font.py           扫描源码汉字 → cn_font.h（改 UI 文案后重跑）
    ├── selftest.py              协议 / 宏表 / 桥接自检
    └── start_bridge.bat         [历史回退] 一键启动桥接
```
