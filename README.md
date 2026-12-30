# FireTalker

![FireTalker — Fire TV Remote to USB Mic & Keyboard Bridge](media/hero_banner.jpg)

**No drivers. No PC software. No additional setup.** Just flash the ESP32-S3, pair your official Amazon Fire TV Voice Remote once, plug it into any Windows, macOS, or Linux computer, and it works immediately—giving you **both the remote's own built-in microphone** (as a standard USB Mic) **and customizable keyboard/media shortcuts** (as a standard USB Keyboard).

> [!NOTE]
> **Tested Remote Compatibility:** FireTalker has **only been tested with the official [Amazon Alexa Voice Remote (`B0CJZFM5NB`)](https://www.amazon.com/dp/B0CJZFM5NB)**. Other Fire TV remote revisions or third-party clones may use different BLE HID / Opus audio report formats and are untested.

Plug the flashed ESP32-S3 into any computer and it immediately enumerates using built-in OS drivers as:
- **Built-in USB Microphone (`FireTalker Remote Mic`)** — captures audio directly from the **remote's onboard microphone** (not your PC's mic), decodes 16 kHz Opus over BLE directly on the ESP32-S3, and streams standard UAC 1.0 PCM audio over USB.
- **USB HID Keyboard & Media Controller (`FireTalker HID`)** — sends customizable keystrokes, shortcuts, and media controls for AI workflows (Claude, Codex, Gemini, T3) or any desktop app.
- **Optional WebSerial Button Remapper (`docs/index.html`)** — remap any button in Chrome or Edge and save directly to the ESP32-S3's onboard NVS flash (ready for GitHub Pages)—still with zero drivers or PC install.

---

## Supported Devices & Pre-Compiled Firmware

| Device | Photo | Features | Pre-Compiled Binary (flash at `0x0`) | Build from Source |
| --- | :---: | --- | --- | --- |
| **Waveshare ESP32-S3-Zero** | <img src="media/waveshare_esp32s3_zero.jpg" width="220" alt="Waveshare ESP32-S3-Zero" /> | Ultra-compact dongle, onboard **WS2812 RGB status LED** on `GPIO21` (no PSRAM required) | [fire_talker_esp32s3_zero.bin](firmware/fire_talker_esp32s3_zero.bin) (770 KB) | `.\hardware\esp32s3_dongle\build_s3_zero.cmd flash` |
| **LILYGO T-Display-S3 AMOLED** | <img src="media/lilygo_tdisplay_s3_amoled.jpg" width="220" alt="LILYGO T-Display-S3 AMOLED" /> | Live **240×536 AMOLED** connection status, button press & Opus frame counter display (8 MB Octal PSRAM) | [fire_talker_lilygo_tdisplay_s3_amoled.bin](firmware/fire_talker_lilygo_tdisplay_s3_amoled.bin) (786 KB) | `.\hardware\esp32s3_dongle\build.cmd flash` |

### ESP32-S3-Zero LED Status Guide

![ESP32-S3-Zero LED Status Guide](media/led_status_guide.png)

- **Breathing Blue** — Searching / waiting for Fire TV remote
- **Solid Dim Green** — Remote connected & ready
- **Bright Red** — Voice button held (active mic recording)
- **Quick Cyan Flash** — Button pressed
- **Quick White Flash** — Keymap saved via WebSerial
- **Purple Flash** — Clearing BLE bonds (hold **BOOT** for 2 seconds) or error

---

## WebSerial Button Remapper

Remap any button on the Fire TV remote directly in **Google Chrome** or **Microsoft Edge**—no Python, no local server, and no drivers. Changes are saved straight into the ESP32-S3's onboard flash so they travel with the dongle to any computer.

![FireTalker WebSerial Configurator](media/web_configurator.png)

- **Open locally:** Double-click [`docs/index.html`](docs/index.html) in Chrome or Edge.
- **Or via GitHub Pages:** Enable Pages from `main` → `/docs`.
- Click **Connect ESP32-S3**, pick the FireTalker COM port, click any button (or press it on the remote to highlight it live), record a shortcut / pick a media key / build a 2-step sequence, and click **Save to ESP32 Flash**.

---

## Quick Start

### 1. Flash a Pre-Compiled Binary (No ESP-IDF Needed)
Hold **BOOT** while plugging your ESP32-S3 into USB (or hold **BOOT**, tap **RST**, release **BOOT**), then flash the single merged `.bin` at offset `0x0`:

- **Waveshare ESP32-S3-Zero:**
  ```bash
  esptool.py --chip esp32s3 -b 460800 write_flash 0x0 firmware/fire_talker_esp32s3_zero.bin
  ```
- **LILYGO T-Display-S3 AMOLED:**
  ```bash
  esptool.py --chip esp32s3 -b 460800 write_flash 0x0 firmware/fire_talker_lilygo_tdisplay_s3_amoled.bin
  ```

*(You can also flash the same merged `.bin` at `0x0` using any browser-based ESP32 flasher such as [ESP Tool JS](https://espressif.github.io/esptool-js/).)*

### 2. Pair Your Fire TV Remote (Once)
1. Unplug and replug the flashed ESP32-S3 (or tap **RST**).
2. Hold the **Home** button on your Fire TV Voice Remote for ~10 seconds until it enters pairing mode.
3. The ESP32-S3 automatically pairs and saves the bond in NVS flash. From then on, tapping **any** button wakes and reconnects automatically.
   - *(To pair a different remote later, hold the ESP32's **BOOT** button for 2 seconds to clear bonds.)*

### 3. Use It Anywhere (Zero Drivers, Zero PC Install)
- Select **`FireTalker Remote Mic`** as your microphone in any app (such as `speed_speek`, Discord, or OS dictation).
- By default, holding **Voice** activates the remote mic and holds **`Alt+Win`** so dictation apps trigger automatically.

---

## Default Button Map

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
