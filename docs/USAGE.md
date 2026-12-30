# fire_talker

Universal **Windows & Linux** RemoteFlow-style controller and remote-mic bridge for the **Amazon Alexa Voice Remote** (`B0CJZFM5NB`, `VID=0x0171 PID=0x042F`), using the **remote's own built-in microphone** over BLE HID-over-GATT (16 kHz Opus).

## How It Works with `speed_speek`
- **Remote Microphone → `speed_speek` (default):** Hold the **Voice** button on the Fire TV remote → `fire_talker` enables the remote's mic (`0xF2`), decodes 16 kHz Opus (`0xF0`), and streams live PCM over a localhost TCP bridge (`127.0.0.1:47621`) straight into `speed_speek`'s **Cohere Transcribe 2.0 Nano** engine, live rolling overlay, level meter, and auto-paster!
- **Optional Virtual Microphone Output:** Can also stream live 16 kHz PCM to a virtual audio cable (**VB-Cable** on Windows or a **PipeWire** sink on Linux) via `virtual_mic` in `software/config.json`.
- **RemoteFlow-Style Controls:** Customizable `software/config.json` supporting keystrokes, key sequences, URLs, shell commands, and an **on-screen D-pad Action Wheel** (**Menu** to toggle, **D-pad** to navigate, **Select** to run, **Back** to cancel).
- **Cross-Platform Transport:**
  - **Windows:** Dedicated USB Bluetooth dongle bound to WinUSB via Zadig (`bumble` user-space BLE HCI, auto-reconnecting with saved SMP bond keys in `software/bumble_keys.json`).
  - **Linux:** Native `/dev/hidraw*` out of the box (no spare dongle needed), or `--backend bumble`.

## Quick Start (Windows)
1. Start **`speed_speek`** (`C:\Projects\speed_speek\software\run.cmd`).
2. Start **`fire_talker`**:
   ```powershell
   .\software\run_fire_talker.bat
   ```
3. Tap any button on the remote to wake/connect.
4. Click any text box, **hold the Voice button**, speak into the remote, and release—`speed_speek` will show the live rolling transcript and paste it automatically!

## Useful Commands
- **Learn button codes** (to map Prime Video, Netflix, etc. in `software/config.json`):
  ```powershell
  .\software\run_fire_talker.bat --learn
  ```
- **List audio outputs** (for enabling `virtual_mic` with VB-Cable / PipeWire):
  ```powershell
  .\software\run_fire_talker.bat --list-audio
  ```
