# FireTalker

**Turn an Amazon Fire TV Voice Remote into a universal Windows & Linux shortcut/macro controller and wireless handheld microphone—using the remote's own onboard microphone.**

Inspired by [RemoteFlow](https://github.com/JosssphZhou/RemoteFlow) and [Vial](https://get.vial.today/) / QMK, **FireTalker** unlocks both the buttons and the built-in microphone of Amazon Alexa Voice Remotes (tested on `B0CJZFM5NB`, `VID=0x0171 PID=0x042F`) on **Windows and Linux** without custom kernel drivers or Test Signing Mode.

---

## Why FireTalker?

Most PC remote utilities only trigger your computer's own microphone when you press a remote's voice button. **FireTalker captures audio directly from the remote's onboard microphone:**

- **Onboard Remote Mic (16 kHz Opus over BLE HID):** Holding the **Voice** button enables the remote's microphone via HID output report `0xF2`, receives compressed 80-byte **Opus** audio packets over HID input report `0xF0`, and decodes them in real time to 16 kHz mono PCM (`libopus` via PyAV).
- **Clean Architecture (Hardware Controller ≠ STT Engine):** FireTalker does **not** bundle heavy speech-to-text models. Instead, it streams the remote's live 16 kHz PCM audio to:
  1. **Localhost TCP Audio Bridge (`127.0.0.1:47621`)** — plugs directly into dictation engines (such as `speed_speek`) with live level metering and zero virtual audio cables.
  2. **Optional Virtual Microphone Output** — routes live PCM to **VB-Cable** (Windows) or a **PipeWire** virtual sink (Linux) so *any* app (Discord, browser, voice typing, etc.) can use the remote as a microphone.
- **Vial / QMK-Inspired Visual Configurator (`http://127.0.0.1:47622`):**
  - Interactive SVG of the physical Fire TV remote with **live press highlighting** and **Press-to-Select**.
  - **Tap + Hold (Long Press)** actions per button.
  - **Layers** (`Layer 0 Base` + `Layer 1 Fn` with transparent fallback).
  - **Keystroke Recorder** and **Multi-step Macro Builder** (keystrokes, typed text snippets, millisecond delays, URLs, shell commands).
  - **On-Screen D-Pad Action Wheel** (toggle with **Menu**, navigate with **D-pad**, confirm with **Center**).
  - **Live Hot-Reload** — saves to `software/config.json` and applies immediately without restarting.
  - **System Tray Icon** for silent background use.

---

## Cross-Platform Bluetooth Architecture

| Platform | Transport | Notes |
| --- | --- | --- |
| **Linux** | Native `/dev/hidraw*` (default) or `bumble` | Works out of the box with your built-in Bluetooth adapter via BlueZ (`bluetoothctl`). |
| **Windows** | Dedicated USB Bluetooth dongle + [Google Bumble](https://github.com/google/bumble) (WinUSB via [Zadig](https://zadig.akeo.ie/)) | Windows' inbox `hidbthle.inf` rejects the Fire TV remote's HID report descriptor with Code 10 and locks service `0x1812` from user-space. Binding a dedicated USB Bluetooth dongle to Microsoft's signed **WinUSB** driver lets `bumble` speak BLE HCI directly in user-space—no Test Signing Mode, no anti-cheat conflicts, and full SMP bonding with auto-reconnect. |

---

## Quick Start

### 1. Install Dependencies
```bash
python -m venv software/.venv
```
- **Windows:**
  ```powershell
  .\software\.venv\Scripts\pip.exe install -r software\requirements.txt
  ```
- **Linux:**
  ```bash
  ./software/.venv/bin/pip install -r software/requirements.txt
  ```

### 2. Pair Your Remote

#### On Windows (Dedicated USB Bluetooth Dongle)
1. Open [Zadig](https://zadig.akeo.ie/) → **Options → List All Devices**, select your dedicated USB Bluetooth dongle, choose **WinUSB**, and click **Replace Driver**.
   - *(If your dongle uses a Realtek chipset such as RTL8761BU, place `rtl8761bu_fw.bin` and `rtl8761bu_config.bin` in Bumble's Realtek firmware cache—see [Bumble Realtek docs](https://google.github.io/bumble/drivers/realtek.html).)*
2. Copy `software/config.example.json` to `software/config.json` and set `transport.bumble_usb` to your dongle's `usb:VID:PID`.
3. Hold **Home** on the Fire TV remote for ~10 seconds to enter pairing mode, then run:
   ```powershell
   .\software\run_fire_talker.bat --scan --open-ui
   ```
   Once paired, keys are saved in `software/bumble_keys.json` and future launches reconnect automatically.

#### On Linux (Native `/dev/hidraw*`)
1. Hold **Home** on the remote for ~10 seconds, then pair/trust/connect it via `bluetoothctl`.
2. Add a udev rule so your user can read/write the remote's `hidraw` node:
   ```udev
   KERNEL=="hidraw*", ATTRS{idVendor}=="0171", MODE="0660", GROUP="plugdev"
   ```
3. Run:
   ```bash
   PYTHONPATH=software ./software/.venv/bin/python -m fire_talker --open-ui
   ```

### 3. Configure Buttons & Macros
- Open **`http://127.0.0.1:47622`** (or right-click the system tray icon → **Configure Remote…**).
- On Windows, double-click `software/run_tray.cmd` to run silently in the system tray.

---

## TCP Audio Bridge Protocol (`127.0.0.1:47621`)

Any local dictation app can receive live 16 kHz mono `s16le` PCM from FireTalker by listening on TCP port `47621` with a 5-byte big-endian header (`!BI`: 1-byte `msg_type` + 4-byte `payload_len`):

| `msg_type` | Name | Payload |
| --- | --- | --- |
| `0x01` | `START` | UTF-8 source label (e.g. `Fire TV Remote`) |
| `0x02` | `AUDIO` | Raw 16 kHz mono signed 16-bit little-endian PCM (`s16le`) |
| `0x03` | `STOP` | Empty (finalize & paste) |
| `0x04` | `CANCEL` | Empty (discard) |

---

## Acknowledgements
- Inspired by [RemoteFlow](https://github.com/JosssphZhou/RemoteFlow) and [Vial](https://get.vial.today/) / QMK.
- Fire TV BLE HID voice protocol (`0xF0` Opus / `0xF2` mic enable) informed by [ha-bt-remote-voice](https://github.com/sabaatworld/ha-bt-remote-voice) and `fire-remote-client`.
- User-space USB BLE HCI powered by [Google Bumble](https://github.com/google/bumble).

## License
Public Domain ([The Unlicense](LICENSE)) — free to use, remix, modify, or redistribute for any purpose, with no attribution required.
