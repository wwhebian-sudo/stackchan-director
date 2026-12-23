/*
 * StackChan Director - StackChan (actor) firmware
 * ===============================================
 * Receives ESP-NOW packets from the Cardputer director and performs them:
 *   - procedural faces on the CoreS3 screen
 *   - pan/tilt head motion via StackChan-BSP Motion
 *   - 12 RGB LEDs with 5 animation modes
   *   - subtitles / danmaku bar
   *   - locally re-voiced PCM received as ESP-NOW slices
   *
   * Fully standalone: fixed 2.4 GHz channel, no AP, no credentials, no PC.
 *
 * Flashing this replaces the factory firmware. Restore anytime with
 * M5Burner -> search "StackChan" -> Only Official -> latest factory firmware.
 *
 * Board:   M5Stack CoreS3 / StackChan (Arduino M5Stack board manager)
 * Library: M5Unified, M5GFX, StackChan-BSP (+ its dependencies)
 */
#include <Arduino.h>
#include <M5StackChan.h>
#include "config.h"
#include "director_protocol.h"
#include "actor.h"

void setup() {
    Serial.begin(SERIAL_BAUD);

    /* Exactly as in the official StackChan-BSP examples. */
    M5StackChan.begin();

    Serial.println("[actor] BSP ready");
    Serial.printf("[actor] channel=%d id=%d standalone (no AP)\n",
                  DIRECTOR_WIFI_CHANNEL, ACTOR_ID);

    bool net = actor::beginNetwork();
    Serial.printf("[actor] espnow %s\n", net ? "OK" : "FAILED");

    actor::begin();

    auto& d = M5StackChan.Display();
    d.fillScreen(0x0000);
    d.setTextColor(0x07FF, 0x0000);
    d.setTextSize(2);
    d.setCursor(10, 100);
    d.print("DIRECTOR READY");
    d.setCursor(10, 130);
    d.setTextSize(1);
    d.print(net ? "ESP-NOW listening" : "ESP-NOW INIT FAILED");
    delay(1400);
}

void loop() {
    /* MUST be called every loop: drives the servo animation task. */
    M5StackChan.update();
    actor::tick();
    /* Send 0/1/2/3 over USB serial (115200) to switch face orientation
     * live - no reflash needed. Portrait values have width < height. */
    if (Serial.available()) {
        int c = Serial.read();
        if (c >= '0' && c <= '3') face::setRotation(c - '0');
    }
    delay(6);
}
