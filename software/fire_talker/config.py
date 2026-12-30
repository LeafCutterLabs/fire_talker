"""Configuration loading, normalization, and saving for fire_talker."""

from __future__ import annotations

import copy
import json
from pathlib import Path
from typing import Any

DEFAULT_CONFIG_PATH = Path(__file__).resolve().parent.parent / "config.json"

ALL_BUTTON_IDS = [
    "POWER",
    "VOICE",
    "UP",
    "DOWN",
    "LEFT",
    "RIGHT",
    "SELECT",
    "BACK",
    "HOME",
    "MENU",
    "REWIND",
    "PLAY_PAUSE",
    "FAST_FORWARD",
    "MUTE",
    "VOL_UP",
    "VOL_DOWN",
    "TV_GUIDE",
    "APP_PRIME",
    "APP_NETFLIX",
    "APP_DISNEY",
    "APP_PEACOCK",
]

DEFAULT_CONFIG: dict[str, Any] = {
    "transport": {
        "backend": "auto",  # "auto" (bumble on Windows, hidraw on Linux), "bumble", or "hidraw"
        "bumble_usb": "usb:0bda:a729",
        "remote_mac": "",
        "keys_file": "bumble_keys.json",
    },
    "speed_speek": {
        "enabled": True,
        "host": "127.0.0.1",
        "port": 47621,
        "source_label": "Fire TV Remote",
    },
    "virtual_mic": {
        "enabled": False,
        "output_device": "",
        "sample_rate": 16000,
    },
    "ui": {
        "enabled": True,
        "show_status_pill": True,
        "web_host": "127.0.0.1",
        "web_port": 47622,
        "hold_ms": 420,
    },
    "buttons": {
        "UP": {"tap": {"type": "keystroke", "value": "up"}},
        "DOWN": {"tap": {"type": "keystroke", "value": "down"}},
        "LEFT": {"tap": {"type": "keystroke", "value": "left"}},
        "RIGHT": {"tap": {"type": "keystroke", "value": "right"}},
        "SELECT": {"tap": {"type": "keystroke", "value": "enter"}},
        "BACK": {"tap": {"type": "keystroke", "value": "backspace"}},
        "PLAY_PAUSE": {"tap": {"type": "keystroke", "value": "media_play_pause"}},
        "REWIND": {"tap": {"type": "keystroke", "value": "ctrl+z"}},
        "FAST_FORWARD": {"tap": {"type": "keystroke", "value": "ctrl+y"}},
        "VOL_UP": {"tap": {"type": "keystroke", "value": "volume_up"}},
        "VOL_DOWN": {"tap": {"type": "keystroke", "value": "volume_down"}},
        "MUTE": {"tap": {"type": "keystroke", "value": "volume_mute"}},
        "MENU": {"tap": {"type": "wheel_toggle"}},
        "HOME": {
            "tap": {"type": "sequence", "value": ["ctrl+a", "ctrl+c"]},
            "hold": {"type": "layer_toggle", "value": 1},
        },
        "TV_GUIDE": {"tap": {"type": "keystroke", "value": "alt+tab"}},
        "APP_PRIME": {"tap": {"type": "keystroke", "value": "ctrl+c"}},
        "APP_NETFLIX": {"tap": {"type": "keystroke", "value": "ctrl+a"}},
        "APP_DISNEY": {"tap": {"type": "keystroke", "value": "ctrl+v"}},
        "APP_PEACOCK": {"tap": {"type": "keystroke", "value": "esc"}},
    },
    "layers": {
        "1": {
            "UP": {"tap": {"type": "keystroke", "value": "page_up"}},
            "DOWN": {"tap": {"type": "keystroke", "value": "page_down"}},
            "LEFT": {"tap": {"type": "keystroke", "value": "home"}},
            "RIGHT": {"tap": {"type": "keystroke", "value": "end"}},
            "SELECT": {"tap": {"type": "keystroke", "value": "ctrl+enter"}},
            "BACK": {"tap": {"type": "keystroke", "value": "delete"}},
            "HOME": {"tap": {"type": "layer_toggle", "value": 0}},
        }
    },
    "wheel": [
        {"label": "Select All", "type": "keystroke", "value": "ctrl+a"},
        {"label": "Copy", "type": "keystroke", "value": "ctrl+c"},
        {"label": "Paste", "type": "keystroke", "value": "ctrl+v"},
        {"label": "Undo", "type": "keystroke", "value": "ctrl+z"},
        {"label": "New Tab", "type": "keystroke", "value": "ctrl+t"},
        {"label": "GitHub", "type": "url", "value": "https://github.com"},
    ],
}


def normalize_button_binding(raw: Any) -> dict[str, Any]:
    """Normalize legacy flat action dicts into {'tap': ..., 'hold': ...} format."""
    if not isinstance(raw, dict):
        return {}
    if "tap" in raw or "hold" in raw:
        out: dict[str, Any] = {}
        if isinstance(raw.get("tap"), dict) and raw["tap"].get("type"):
            out["tap"] = raw["tap"]
        if isinstance(raw.get("hold"), dict) and raw["hold"].get("type"):
            out["hold"] = raw["hold"]
        return out
    if raw.get("type"):
        return {"tap": raw}
    return {}


def normalize_config(data: dict[str, Any]) -> dict[str, Any]:
    merged = copy.deepcopy(DEFAULT_CONFIG)
    for key, value in data.items():
        if key == "buttons" and isinstance(value, dict):
            merged["buttons"] = {
                btn: normalize_button_binding(binding)
                for btn, binding in value.items()
                if normalize_button_binding(binding)
            }
        elif key == "layers" and isinstance(value, dict):
            norm_layers: dict[str, dict[str, Any]] = {}
            for layer_id, lmap in value.items():
                if isinstance(lmap, dict):
                    norm_layers[str(layer_id)] = {
                        btn: normalize_button_binding(binding)
                        for btn, binding in lmap.items()
                        if normalize_button_binding(binding)
                    }
            merged["layers"] = norm_layers
        elif isinstance(value, dict) and isinstance(merged.get(key), dict):
            merged[key].update(value)
        else:
            merged[key] = value
    return merged


def load_config(path: Path = DEFAULT_CONFIG_PATH) -> dict[str, Any]:
    if not path.exists():
        path.parent.mkdir(parents=True, exist_ok=True)
        save_config(DEFAULT_CONFIG, path)
        return copy.deepcopy(DEFAULT_CONFIG)
    data = json.loads(path.read_text(encoding="utf-8"))
    return normalize_config(data)


def save_config(cfg: dict[str, Any], path: Path = DEFAULT_CONFIG_PATH) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(cfg, indent=2) + "\n", encoding="utf-8")
