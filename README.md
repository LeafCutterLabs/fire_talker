# FireTalker

**ESP32-S3 firmware that turns an Amazon Fire TV / Fire Stick Voice Remote into a plug-and-play USB Microphone and USB Keyboard/Media controller—with zero drivers and zero PC software.**

Plug the flashed ESP32-S3 into Windows, macOS, or Linux and it immediately appears as:
- **USB Microphone (`FireTalker Remote Mic`)** — decodes the remote's onboard 16 kHz Opus microphone over BLE directly on the ESP32-S3 and streams standard UAC 1.0 PCM audio over USB.
- **USB HID Keyboard & Media Controller (`FireTalker HID`)** — sends customizable keystrokes, shortcuts, and media controls.
- **WebSerial Button Remapper (`docs/index.html`)** — remap any button in Chrome or Edge and save directly to the ESP32-S3's onboard flash (ready for GitHub Pages).

---

## Supported Boards (Two Separate Firmware Targets)

| Board | Features | Build & Flash Script |
| --- | --- | --- |
| **Waveshare ESP32-S3-Zero** | Compact dongle, onboard WS2812 RGB status LED on GPIO21 (no PSRAM) | `.\hardware\esp32s3_dongle\build_s3_zero.cmd flash` |
| **LILYGO T-Display-S3 AMOLED** | Live 240x536 AMOLED status & button log display (8 MB Octal PSRAM) | `.\hardware\esp32s3_dongle\build.cmd flash` |

### ESP32-S3-Zero LED Status Colors
- **Breathing Blue** — Searching / waiting for Fire TV remote
- **Solid Dim Green** — Remote connected & ready
- **Bright Red** — Voice button held (active mic recording)
- **Quick Cyan Flash** — Button pressed
- **Quick White Flash** — Keymap saved via WebSerial
- **Purple Flash** — Clearing BLE bonds (hold **BOOT** for 2 seconds) or error

---

## Quick Start

### 1. Flash Your ESP32-S3
Hold **BOOT** while plugging the ESP32-S3 into USB, then run the script for your board (requires ESP-IDF v5.3.2):
- **Waveshare ESP32-S3-Zero:**
  ```powershell
  .\hardware\esp32s3_dongle\build_s3_zero.cmd flash
  ```
- **LILYGO T-Display-S3 AMOLED:**
  ```powershell
  .\hardware\esp32s3_dongle\build.cmd flash
  ```

### 2. Pair Your Fire TV Remote (Once)
1. Plug the flashed ESP32-S3 into any computer.
2. Hold the **Home** button on your Fire TV Voice Remote for ~10 seconds until it enters pairing mode.
3. The ESP32-S3 automatically pairs and bonds (saved in NVS flash). After bonding, tapping **any** button wakes and reconnects automatically.
   - *(To pair a different remote later, hold the ESP32's **BOOT** button for 2 seconds to clear bonds.)*

### 3. Use It Anywhere (Zero Drivers, Zero PC Install)
- Select **`FireTalker Remote Mic`** as your microphone in any app (such as `speed_speek`, Discord, or OS dictation).
- By default, holding **Voice** activates the remote mic and holds **`Alt+Win`** so dictation apps trigger automatically.

---

## Remapping Buttons (WebSerial / GitHub Pages)

Open **`docs/index.html`** in **Google Chrome** or **Microsoft Edge** (either locally or hosted via GitHub Pages from the `/docs` folder):
1. Click **Connect ESP32-S3** and select the FireTalker COM port.
2. Click any button on the interactive Fire TV remote diagram (or press the physical button to highlight it live).
3. Record a keyboard shortcut, pick a media key, or build a 2-step sequence.
4. Click **Save to ESP32 Flash** — your keymap is stored in the ESP32-S3's onboard NVS flash and travels with the dongle to any computer.

### Default Button Map
| Remote Button | Default Output |
| --- | --- |
| **Voice** (hold) | `Alt+Win` (held while speaking) + live USB Mic |
| **D-pad / Select / Back** | Arrow keys / `Enter` / `Backspace` |
| **Play/Pause, Vol+, Vol-, Mute** | Standard USB media keys |
| **Rewind / Fast-Forward** | `Ctrl+Z` / `Ctrl+Y` |
| **TV Icon** | `Alt+Tab` |
| **Home** | `Ctrl+A`, `Ctrl+C` |
| **Menu** | Context Menu (`App`) |
| **Prime / Netflix / Disney+ / Peacock** | `Ctrl+C` / `Ctrl+A` / `Ctrl+V` / `Esc` |

---

## License
Public Domain ([The Unlicense](LICENSE)) — free to use, remix, modify, or redistribute for any purpose, with no attribution required.
