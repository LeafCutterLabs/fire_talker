# FireTalker Usage

FireTalker is standalone **ESP32-S3 firmware** that connects to an Amazon Fire TV Voice Remote (tested on `B0CJZFM5NB`) over BLE and presents it over USB as:
1. **`FireTalker Remote Mic`** — 16 kHz mono USB Audio Class 1.0 microphone (Opus decoded on-chip)
2. **`FireTalker HID`** — USB HID Keyboard + Consumer Control
3. **`FireTalker Config/Log`** — USB CDC port for the browser-based WebSerial remapper

No OS drivers or PC background apps are required on Windows, macOS, or Linux.

## Building & Flashing
- **Waveshare ESP32-S3-Zero:**
  ```powershell
  .\hardware\esp32s3_dongle\build_s3_zero.cmd flash
  ```
- **LILYGO T-Display-S3 AMOLED:**
  ```powershell
  .\hardware\esp32s3_dongle\build.cmd flash
  ```

## Pairing & Reconnecting
- **First time:** Hold **Home** on the Fire TV remote for ~10 seconds. The ESP32-S3 bonds and saves keys in NVS flash.
- **Everyday use:** Tap **any** button on the remote to wake and auto-reconnect.
- **Clear bond:** Hold the ESP32-S3 **BOOT** button (`GPIO0`) for ~2 seconds.

## Remapping Buttons
1. Open [docs/index.html](index.html) in **Chrome** or **Edge** (or visit the repository's GitHub Pages URL once published from `/docs`).
2. Click **Connect ESP32-S3** and select the FireTalker COM port.
3. Click any button, record a new shortcut or pick a media key, and click **Save to ESP32 Flash**.
