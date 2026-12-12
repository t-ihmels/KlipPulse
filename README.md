# KlipPulse

Configurable WS2812B / SK6812 / WS2811 LED status beacon for Klipper 3D printers running **Moonraker**, built on an **ESP8266** (D1 Mini) with **FastLED**, **LittleFS**, a captive setup portal, and a built-in telemetry simulator[cite: 4].

## Features

* **Live Moonraker Telemetry:** Connects over WebSocket (`/websocket`) and subscribes to `print_stats`, `virtual_sdcard`, multi-extruder `extruder*` and toolchanger/chamber/fan objects, and `heater_bed` temperatures/targets.
* **Single-LED & Multi-LED Profiles (`v1.9`):** Supports both Single-LED (`1` LED) and Multi-LED (`6`–`120` LEDs) configurations with separate stored mode profiles (`modes_single` and `modes_multi` in `/klippulse_config.json`), normalizing `2`–`5` LEDs to `1` LED and filtering `/modes` in Single-LED mode to **Solid** (`steady`), **Pulse** (`pulse`), and **Blink** (`blink`) with dedicated single-LED defaults and full-LED state rendering during `Printing`.
* **State & Thermal LED Patterns:**
  * **Idle:** Configurable per-mode animation (default breathing white) with thermal heating/cooling awareness.
  * **Heating:** Configurable per-mode animation (default flowing warm-orange `#ff8200` on multi-LED; solid `#ff8200` on single-LED) when extruders, bed, or chamber are below target within the deadband.
  * **Cooling:** Configurable per-mode animation (default pulsing cool blue `#00b9ff`) when hotend, bed, or chamber is cooling down above threshold.
  * **Printing:** Proportional progress bar across multi-LED strips with dim background pixels, or full state style on a single LED.
  * **Paused:** Configurable per-mode animation (default pulsing amber `#ffaf00`).
  * **Complete:** Configurable per-mode animation (default solid green `#00ff00`) with configurable hold duration (`hold_sec`).
  * **Error & Restarting:** Configurable animations (default red `#ff0000` for Error, purple `#aa00ff` for Restarting) on Klippy or print fault/restart states.
  * **Setup AP / Disconnected:** Setup-AP indicator in AP mode, and connection animations (`wifi_conn` / `mr_conn`) when Wi-Fi or Moonraker is disconnected.
* **Built-In Telemetry Simulator:** 60-second cycle stepping through heating, multi-extruder printing, pause, resumed print, completion, simulated error, and cooldown/idle. Toggled live in memory for the current session without writing to flash.
* **Web Configuration & Preview Portal:**
  * Wi-Fi network scan, SSID/password entry, and automatic fallback to the `KlipPulse-Setup` captive portal (`192.168.4.1`).
  * Optional Moonraker host and port (can run standalone without Moonraker).
  * Configurable LED count (`1` or `6`–`120`, default `6`, with `6` ↔ `1` spinner jumping and `2`–`5` snapping to `1`), color order (`GRB` or `RGB`), brightness (`5`–`255`), and per-state mode styles on `/modes` with per-profile reset.
  * Adjustable state preview tests (`All (RGB)`, `Idle`, `Heating`, `Cooling`, `Printing`, `Paused`, `Complete`, `Error`, `Restarting`, `Wi-Fi`), live status polling, OTA updates (`klippulse`), reboot, and factory reset.

## Hardware

* **Microcontroller:** ESP8266 (e.g., Wemos / LOLIN D1 Mini)
* **LED Strip:** Addressable LEDs (WS2812B / SK6812 in `GRB` or WS2811 in `RGB`) wired to **`D4` (`GPIO2`)**
* **Power:** Supply 5V LED power appropriately for your strip length and brightness; share a common ground with the ESP8266.

## Build & Flash (PlatformIO)

1. Configure your `platformio.ini` for an `esp8266` board with **LittleFS** support and the required libraries (`ArduinoJson`, `FastLED`, `WebSockets`).
2. Build and upload firmware (and filesystem if needed) using PlatformIO.
3. On first boot—or if Wi-Fi connection times out—connect to the **`KlipPulse-Setup`** Wi-Fi network and open **`http://192.168.4.1`** (or `http://klippulse.local` once joined to your LAN).

## HTTP Endpoints

* `GET /` — Web status and configuration UI
* `GET /modes` — Per-mode animation, color, speed, scan width, and complete-hold editor for the active Single-LED or Multi-LED profile
* `GET /status` — JSON telemetry and device state snapshot
* `POST /sim` — Toggle the in-memory telemetry simulator for the current session
* `POST /live-config` — Live-update brightness and hotend/bed/chamber cooling thresholds
* `POST /commit-mode` — Persist changes to a mode style in the active profile (`modes_single` or `modes_multi`)
* `POST /preview-mode` — Trigger a temporary hardware preview of a mode style
* `POST /reset-modes` — Reset only the active profile (`modes_single` or `modes_multi`) to defaults
* `GET /scan` — Scan nearby Wi-Fi networks
* `GET /test?state=<mode>&secs=<n>` — Trigger a timed LED state preview (`all`, `idle`, `heating`, `cooling`, `printing`, `paused`, `complete`, `error`, `restarting`, `wifi_conn`)
* `POST /save` — Persist Wi-Fi, Moonraker, and LED strip settings to `/klippulse_config.json` and reboot
* `POST /reboot` — Reboot the ESP8266
* `POST /reset` — Delete `/klippulse_config.json` and reboot into Setup AP mode