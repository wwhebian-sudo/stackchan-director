<!-- en-overview-added -->
> **English Overview** · *Full Chinese documentation is preserved below.*

# stackchan-director

Dual-device **StackChan + Cardputer** Director/Actor coordinated firmware.

- **Hardware / Platform**: StackChan + Cardputer ADV
- **Author**: [Hebian (`wwhebian-sudo`)](https://github.com/wwhebian-sudo)

---

# StackChan Director / Actor（含 Cardputer 导演台）

双设备互动系统，由两个必须配对烧录的固件 + 一个可选桥接服务组成：

- `cardputer-director/`：Cardputer ADV 端「导演台」，56 键操控、提词器弹幕、AI 腹语术、中文点阵 UI
- `stackchan-actor/`：StackChan / CoreS3 端「演员」，表情、舵机、语音播放与录音
- `bridge/bridge.py`：可选语音变声/LLM 桥接（AI 腹语术模式使用）
- `shared/director_protocol.h`：208 字节 ESP-NOW 协议，两端共用

两种工作模式：纯直连（ESP-NOW，MACRO + TEXT，无需路由器/电脑）与桥接模式（VOICE，需同一 Wi-Fi 与电脑运行 `bridge.py`）。

## 硬件
- M5Stack Cardputer ADV（ESP32-S3，8MB Flash）
- M5Stack StackChan / CoreS3（ESP32-S3，16MB Flash）

## 编译与烧录
Arduino IDE 或 arduino-cli，板卡包 `m5stack:esp32`：

```bash
# Cardputer 导演台
arduino-cli compile --fqbn m5stack:esp32:m5stack_cardputer cardputer-director
arduino-cli upload  --fqbn m5stack:esp32:m5stack_cardputer -p COM12 cardputer-director

# StackChan 演员端（注意 C++17）
arduino-cli compile --fqbn m5stack:esp32:m5stack_cores3 --build-property "compiler.cpp.extra_flags=-std=gnu++17" stackchan-actor
arduino-cli upload  --fqbn m5stack:esp32:m5stack_cores3 -p COM9 stackchan-actor
```

> 两个固件必须同时烧录才有效。详细设计、协议与排障见 `docs/README_original.md`。

## 许可
MIT，见 [LICENSE](LICENSE)。
