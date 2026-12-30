"""Cross-platform (Windows/Linux) keyboard, macro, clipboard, URL, and command actions."""

from __future__ import annotations

import logging
import subprocess
import time
import webbrowser
from typing import Any

import pyperclip
from pynput.keyboard import Controller, Key

log = logging.getLogger(__name__)

SPECIAL_KEYS: dict[str, Key] = {
    "ctrl": Key.ctrl,
    "control": Key.ctrl,
    "alt": Key.alt,
    "shift": Key.shift,
    "cmd": Key.cmd,
    "win": Key.cmd,
    "meta": Key.cmd,
    "super": Key.cmd,
    "enter": Key.enter,
    "return": Key.enter,
    "tab": Key.tab,
    "space": Key.space,
    "backspace": Key.backspace,
    "delete": Key.delete,
    "esc": Key.esc,
    "escape": Key.esc,
    "up": Key.up,
    "down": Key.down,
    "left": Key.left,
    "right": Key.right,
    "home": Key.home,
    "end": Key.end,
    "page_up": Key.page_up,
    "page_down": Key.page_down,
    "media_play_pause": Key.media_play_pause,
    "media_next": Key.media_next,
    "media_previous": Key.media_previous,
    "volume_up": Key.media_volume_up,
    "volume_down": Key.media_volume_down,
    "volume_mute": Key.media_volume_mute,
}
for _i in range(1, 13):
    SPECIAL_KEYS[f"f{_i}"] = getattr(Key, f"f{_i}")


class ActionExecutor:
    """Executes RemoteFlow/Vial-style actions: keystrokes, macros, text, URLs, commands."""

    def __init__(self) -> None:
        self._kb = Controller()

    def send_keystroke(self, combo: str) -> None:
        parts = [p.strip().lower() for p in combo.split("+") if p.strip()]
        if not parts:
            return
        keys = [SPECIAL_KEYS.get(p, p) for p in parts]
        modifiers = keys[:-1]
        main_key = keys[-1]
        for mod in modifiers:
            self._kb.press(mod)
        try:
            self._kb.press(main_key)
            self._kb.release(main_key)
        finally:
            for mod in reversed(modifiers):
                self._kb.release(mod)

    def paste_text(
        self, text: str, auto_enter: bool = False, trailing_space: bool = False
    ) -> None:
        if not text:
            return
        out = text + (" " if trailing_space else "")
        old_clip = None
        try:
            old_clip = pyperclip.paste()
        except Exception:
            pass
        try:
            pyperclip.copy(out)
            time.sleep(0.03)
            self.send_keystroke("ctrl+v")
            if auto_enter:
                time.sleep(0.03)
                self.send_keystroke("enter")
            time.sleep(0.08)
        finally:
            if old_clip is not None:
                try:
                    pyperclip.copy(old_clip)
                except Exception:
                    pass

    def run_macro(self, steps: list[dict[str, Any]]) -> None:
        for step in steps:
            if not isinstance(step, dict):
                continue
            kind = (step.get("kind") or "").lower()
            if kind == "keystroke" and isinstance(step.get("value"), str):
                self.send_keystroke(step["value"])
                time.sleep(0.03)
            elif kind == "text" and isinstance(step.get("value"), str):
                self.paste_text(step["value"])
            elif kind == "delay":
                ms = max(0, min(10000, int(step.get("ms", 100))))
                time.sleep(ms / 1000.0)
            elif kind == "url" and isinstance(step.get("value"), str):
                webbrowser.open(step["value"])
            elif kind == "command" and isinstance(step.get("value"), str):
                subprocess.Popen(step["value"], shell=True)

    def execute(self, action: dict[str, Any]) -> None:
        kind = (action.get("type") or "").lower()
        val = action.get("value")
        try:
            if kind in ("", "none"):
                return
            elif kind == "keystroke" and isinstance(val, str):
                self.send_keystroke(val)
            elif kind == "sequence" and isinstance(val, list):
                for step in val:
                    if isinstance(step, str):
                        self.send_keystroke(step)
                        time.sleep(0.04)
            elif kind == "macro" and isinstance(action.get("steps"), list):
                self.run_macro(action["steps"])
            elif kind == "text" and isinstance(val, str):
                self.paste_text(val)
            elif kind == "url" and isinstance(val, str):
                webbrowser.open(val)
            elif kind == "command" and isinstance(val, str):
                subprocess.Popen(val, shell=True)
            else:
                log.debug("Unhandled action: %r", action)
        except Exception:
            log.exception("Action execution failed: %r", action)
