"""CLI entry point for fire_talker (python -m fire_talker)."""

from __future__ import annotations

import argparse
import asyncio
import logging
import os
import sys
import threading
import webbrowser
from pathlib import Path
from typing import Any

from . import ButtonEvent, VoiceEvent
from .actions import ActionExecutor
from .audio import SpeedSpeekBridgeClient, VirtualMicOutput, list_audio_output_devices
from .config import DEFAULT_CONFIG_PATH, load_config, normalize_config, save_config
from .overlay import OverlayUI
from .protocol import pcm_rms_dbfs
from .transports import BumbleTransport, HidrawTransport
from .tray import TrayController
from .web_ui import WebConfigServer

log = logging.getLogger("fire_talker")


class FireTalkerApp:
    def __init__(self, cfg: dict[str, Any], args: argparse.Namespace) -> None:
        self.cfg = cfg
        self.config_path = args.config
        self.args = args
        self.actions = ActionExecutor()
        self.ui: OverlayUI | None = None
        self.web: WebConfigServer | None = None
        self.tray: TrayController | None = None
        self.bridge: SpeedSpeekBridgeClient | None = None
        self.vmic: VirtualMicOutput | None = None
        self._stop_event = asyncio.Event()
        self._loop: asyncio.AbstractEventLoop | None = None

        self._lock = threading.Lock()
        self._status_text = "Starting…"
        self._active_layer = 0
        self._web_learn_mode = False
        self._hold_timers: dict[str, threading.Timer] = {}
        self._hold_fired: set[str] = set()

        ss_cfg = cfg.get("speed_speek", {})
        if ss_cfg.get("enabled", True) and not args.learn:
            self.bridge = SpeedSpeekBridgeClient(
                host=str(ss_cfg.get("host", "127.0.0.1")),
                port=int(ss_cfg.get("port", 47621)),
                source_label=str(ss_cfg.get("source_label", "Fire TV Remote")),
            )

        vmic_cfg = cfg.get("virtual_mic", {})
        if vmic_cfg.get("enabled", False) and not args.learn:
            self.vmic = VirtualMicOutput(
                device_substring=vmic_cfg.get("output_device", ""),
                sample_rate=int(vmic_cfg.get("sample_rate", 16000)),
            )
            self.vmic.start()

    def get_web_state(self) -> dict[str, Any]:
        with self._lock:
            return {
                "config": self.cfg,
                "status": self._status_text,
                "active_layer": self._active_layer,
            }

    def update_config(self, new_raw: dict[str, Any]) -> dict[str, Any]:
        normalized = normalize_config(new_raw)
        save_config(normalized, self.config_path)
        with self._lock:
            self.cfg = normalized
        if self.ui is not None:
            self.ui.post_update_wheel(normalized.get("wheel", []))
        log.info("Config saved & hot-reloaded (%s)", self.config_path)
        return normalized

    def set_web_learn_mode(self, enabled: bool) -> None:
        with self._lock:
            self._web_learn_mode = enabled
        log.info("Web Press-to-Select mode -> %s", enabled)

    def on_status(self, text: str) -> None:
        with self._lock:
            self._status_text = text
            layer = self._active_layer
        log.info("[STATUS] %s", text)
        if self.ui is not None:
            hide_ms = 2500 if text == "Connected" else 4000
            self.ui.post_status(f"FireTalker: {text}", bg="#18181b", auto_hide_ms=hide_ms)
        if self.tray is not None:
            st = "connected" if text == "Connected" else "waiting"
            self.tray.set_state(st, f"FireTalker — {text} (Layer {layer})")
        if self.web is not None:
            self.web.broadcast({"type": "status", "status": text, "active_layer": layer})

    def _lookup_binding(self, btn_name: str) -> dict[str, Any]:
        with self._lock:
            layer = self._active_layer
            cfg = self.cfg
        if layer > 0:
            layer_map = cfg.get("layers", {}).get(str(layer), {})
            if btn_name in layer_map:
                return layer_map[btn_name]
        return cfg.get("buttons", {}).get(btn_name, {})

    def _dispatch_action(self, action: dict[str, Any]) -> None:
        kind = (action.get("type") or "").lower()
        if kind == "wheel_toggle":
            if self.ui is not None:
                self.ui.post_wheel_toggle()
            return
        if kind == "layer_toggle":
            target = int(action.get("value", 1))
            with self._lock:
                self._active_layer = 0 if self._active_layer == target else target
                new_layer = self._active_layer
                st = self._status_text
            log.info("Switched to Layer %d", new_layer)
            if self.ui is not None:
                bg = "#d97706" if new_layer > 0 else "#18181b"
                self.ui.post_status(f"Layer {new_layer}", bg=bg, auto_hide_ms=1600)
            if self.tray is not None:
                self.tray.set_state(
                    "layer1" if new_layer > 0 else ("connected" if st == "Connected" else "waiting"),
                    f"FireTalker — {st} (Layer {new_layer})",
                )
            if self.web is not None:
                self.web.broadcast({"type": "layer", "active_layer": new_layer})
            return

        threading.Thread(target=self.actions.execute, args=(action,), daemon=True).start()

    def on_button(self, evt: ButtonEvent) -> None:
        if self.web is not None:
            self.web.broadcast({"type": "button", "name": evt.name, "pressed": evt.pressed})

        if self.args.learn:
            state = "DOWN" if evt.pressed else "UP  "
            print(
                f"[LEARN] {state} name={evt.name:<18} report=0x{evt.report_id:02X} raw={evt.raw.hex(' ')}"
            )
            return

        with self._lock:
            if self._web_learn_mode:
                return

        if evt.name == "VOICE":
            return

        # Route D-pad / Select / Back to Action Wheel when open
        if evt.pressed and self.ui is not None and self.ui.is_wheel_open:
            if evt.name in ("UP", "LEFT"):
                self.ui.post_wheel_nav(-1)
                return
            if evt.name in ("DOWN", "RIGHT"):
                self.ui.post_wheel_nav(1)
                return
            if evt.name == "SELECT":
                self.ui.post_wheel_confirm()
                return
            if evt.name in ("BACK", "MENU"):
                self.ui.post_wheel_cancel()
                return

        binding = self._lookup_binding(evt.name)
        tap_act = binding.get("tap")
        hold_act = binding.get("hold")

        if not tap_act and not hold_act:
            if evt.pressed:
                log.info(
                    "Unmapped button %s (report=0x%02X raw=%s)",
                    evt.name,
                    evt.report_id,
                    evt.raw.hex(" "),
                )
            return

        # Fast path: tap-only buttons fire immediately on press (zero latency)
        if tap_act and not hold_act:
            if evt.pressed:
                self._dispatch_action(tap_act)
            return

        # Tap + Hold (or Hold-only) timer logic
        hold_ms = int(self.cfg.get("ui", {}).get("hold_ms", 420))
        if evt.pressed:
            with self._lock:
                old = self._hold_timers.pop(evt.name, None)
                if old:
                    old.cancel()
                self._hold_fired.discard(evt.name)

                def _fire_hold(name: str = evt.name, act: dict[str, Any] = hold_act) -> None:
                    with self._lock:
                        self._hold_timers.pop(name, None)
                        self._hold_fired.add(name)
                    self._dispatch_action(act)

                t = threading.Timer(hold_ms / 1000.0, _fire_hold)
                t.daemon = True
                self._hold_timers[evt.name] = t
                t.start()
        else:
            with self._lock:
                t = self._hold_timers.pop(evt.name, None)
                if t:
                    t.cancel()
                already_held = evt.name in self._hold_fired
                self._hold_fired.discard(evt.name)
            if not already_held and tap_act:
                self._dispatch_action(tap_act)

    def on_voice(self, evt: VoiceEvent) -> None:
        if self.args.learn:
            if evt.kind == "start":
                print("[LEARN] VOICE MIC START")
            elif evt.kind == "stop":
                dur = len(evt.pcm) / (16000 * 2)
                print(
                    f"[LEARN] VOICE MIC STOP  duration={dur:.2f}s rms={pcm_rms_dbfs(evt.pcm):.1f} dBFS"
                )
            return

        if evt.kind == "start":
            log.info("Voice listening (remote mic)...")
            if self.tray is not None:
                self.tray.set_state("listening", "FireTalker — Listening…")
            ok = self.bridge.send_start() if self.bridge is not None else False
            if self.ui is not None:
                if self.bridge is not None and not ok:
                    self.ui.post_status(
                        "speed_speek not running (127.0.0.1:47621)",
                        bg="#991b1b",
                        auto_hide_ms=2500,
                    )
                elif self.bridge is None:
                    self.ui.post_status("Remote Mic Live", bg="#b91c1c", auto_hide_ms=0)
        elif evt.kind == "audio":
            if self.bridge is not None:
                self.bridge.send_audio(evt.pcm)
            if self.vmic is not None:
                self.vmic.push_pcm(evt.pcm)
        elif evt.kind == "stop":
            if self.tray is not None:
                self.tray.set_state("connected", "FireTalker — Connected")
            if self.bridge is not None:
                self.bridge.send_stop()
            elif self.ui is not None:
                self.ui.post_status("FireTalker: Ready", bg="#18181b", auto_hide_ms=1000)

    def _build_transport(self):
        tcfg = self.cfg.get("transport", {})
        backend = (self.args.backend or tcfg.get("backend", "auto")).lower()
        if backend == "auto":
            backend = "bumble" if sys.platform == "win32" else "hidraw"

        remote_mac = self.args.mac or tcfg.get("remote_mac", "")
        if backend == "bumble":
            usb_spec = self.args.transport or tcfg.get("bumble_usb", "usb:0bda:a729")
            raw_keys = Path(tcfg.get("keys_file", "bumble_keys.json"))
            if not raw_keys.is_absolute():
                if raw_keys.parts and raw_keys.parts[0].lower() == "software":
                    raw_keys = Path(*raw_keys.parts[1:])
                keys_file = Path(__file__).resolve().parent.parent / raw_keys
            else:
                keys_file = raw_keys
            return BumbleTransport(
                usb_spec=usb_spec,
                remote_mac=remote_mac,
                keys_file=keys_file,
                scan_first=self.args.scan,
                on_button=self.on_button,
                on_voice=self.on_voice,
                on_status=self.on_status,
            )
        if backend == "hidraw":
            return HidrawTransport(
                remote_mac=remote_mac,
                on_button=self.on_button,
                on_voice=self.on_voice,
                on_status=self.on_status,
            )
        raise ValueError(f"Unknown transport backend: {backend}")

    def request_quit(self) -> None:
        if self._loop is not None and not self._loop.is_closed():
            self._loop.call_soon_threadsafe(self._stop_event.set)
        if self.ui is not None:
            self.ui.post_quit()

    def run(self) -> int:
        ui_cfg = self.cfg.get("ui", {})
        use_ui = bool(ui_cfg.get("enabled", True)) and not self.args.no_ui and not self.args.learn
        if use_ui:
            self.ui = OverlayUI(
                wheel_items=self.cfg.get("wheel", []),
                on_execute=self._dispatch_action,
                show_status_pill=bool(ui_cfg.get("show_status_pill", True)),
            )

        if not self.args.learn and not self.args.no_web:
            self.web = WebConfigServer(
                host=str(ui_cfg.get("web_host", "127.0.0.1")),
                port=int(ui_cfg.get("web_port", 47622)),
                get_state=self.get_web_state,
                on_save_config=self.update_config,
                on_test_action=self._dispatch_action,
                on_set_learn_mode=self.set_web_learn_mode,
            )
            self.web.start()
            if self.args.open_ui:
                webbrowser.open(self.web.url)

        if not self.args.learn and not self.args.no_tray:
            self.tray = TrayController(
                get_status=lambda: self._status_text,
                on_open_config=lambda: webbrowser.open(self.web.url) if self.web else None,
                on_toggle_wheel=lambda: self.ui.post_wheel_toggle() if self.ui else None,
                on_quit=self.request_quit,
            )
            self.tray.start()

        transport = self._build_transport()

        def _bg_main() -> None:
            loop = asyncio.new_event_loop()
            self._loop = loop
            asyncio.set_event_loop(loop)
            self._stop_event = asyncio.Event()
            try:
                loop.run_until_complete(transport.run(self._stop_event))
            finally:
                loop.close()

        bg_thread = threading.Thread(target=_bg_main, daemon=True)
        bg_thread.start()

        try:
            if self.ui is not None:
                self.ui.run()
            else:
                bg_thread.join()
        except KeyboardInterrupt:
            log.info("Shutting down...")
        finally:
            if self._loop is not None and not self._loop.is_closed():
                self._loop.call_soon_threadsafe(self._stop_event.set)
            if self.tray is not None:
                self.tray.stop()
            if self.web is not None:
                self.web.stop()
            if self.bridge is not None:
                self.bridge.close()
            if self.vmic is not None:
                self.vmic.close()
            bg_thread.join(timeout=2.0)
        return 0


def main() -> int:
    # Support silent pythonw.exe launch on Windows
    if sys.stdout is None:
        sys.stdout = open(os.devnull, "w", encoding="utf-8")
    if sys.stderr is None:
        sys.stderr = open(os.devnull, "w", encoding="utf-8")

    parser = argparse.ArgumentParser(
        prog="fire_talker",
        description="Universal Windows/Linux RemoteFlow/Vial-style controller & voice mic for Fire TV Remote",
    )
    parser.add_argument("--config", type=Path, default=DEFAULT_CONFIG_PATH, help="Path to config.json")
    parser.add_argument("--backend", choices=["auto", "bumble", "hidraw"], default=None)
    parser.add_argument("--transport", default=None, help="Override Bumble USB spec (e.g. usb:0bda:a729)")
    parser.add_argument("--mac", default=None, help="Override remote BLE MAC address")
    parser.add_argument("--scan", action="store_true", help="Scan/pair for remote first (Bumble)")
    parser.add_argument("--learn", action="store_true", help="Print all remote button names & raw codes")
    parser.add_argument("--open-ui", action="store_true", help="Open the visual remote configurator in browser")
    parser.add_argument("--no-ui", action="store_true", help="Disable Tkinter status pill & Action Wheel")
    parser.add_argument("--no-web", action="store_true", help="Disable local web configurator server")
    parser.add_argument("--no-tray", action="store_true", help="Disable system tray icon")
    parser.add_argument("--list-audio", action="store_true", help="List audio output devices for virtual_mic")
    parser.add_argument("--debug", action="store_true")
    args = parser.parse_args()

    logging.basicConfig(
        level=logging.DEBUG if args.debug else logging.INFO,
        format="%(asctime)s [%(levelname)s] %(name)s: %(message)s",
        datefmt="%H:%M:%S",
    )

    if args.list_audio:
        print("Available audio output devices (set virtual_mic.output_device in config.json):")
        for idx, name, rate in list_audio_output_devices():
            print(f"  [{idx}] {name} ({rate} Hz)")
        return 0

    cfg = load_config(args.config)
    app = FireTalkerApp(cfg, args)
    return app.run()


if __name__ == "__main__":
    raise SystemExit(main())
