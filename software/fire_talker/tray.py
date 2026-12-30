"""Cross-platform system tray icon for fire_talker using pystray + Pillow."""

from __future__ import annotations

import logging
import threading
from typing import Callable

log = logging.getLogger(__name__)


def _make_icon_image(color: str):
    from PIL import Image, ImageDraw

    img = Image.new("RGBA", (64, 64), (0, 0, 0, 0))
    draw = ImageDraw.Draw(img)
    # Rounded remote body
    draw.rounded_rectangle((16, 4, 48, 60), radius=10, fill="#181b22", outline=color, width=3)
    # Voice ring
    draw.ellipse((25, 13, 39, 27), fill=color)
    # D-pad center
    draw.ellipse((27, 34, 37, 44), fill="#cbd5e1")
    return img


class TrayController:
    """System tray icon with one-click 'Configure Remote…' and 'Quit'."""

    def __init__(
        self,
        get_status: Callable[[], str],
        on_open_config: Callable[[], None],
        on_toggle_wheel: Callable[[], None],
        on_quit: Callable[[], None],
    ) -> None:
        self._get_status = get_status
        self._on_open_config = on_open_config
        self._on_toggle_wheel = on_toggle_wheel
        self._on_quit = on_quit
        self._icon = None
        self._thread: threading.Thread | None = None

    def start(self) -> None:
        try:
            import pystray
        except ImportError:
            log.debug("pystray not installed; tray icon disabled.")
            return

        menu = pystray.Menu(
            pystray.MenuItem(lambda _i: f"Status: {self._get_status()}", None, enabled=False),
            pystray.Menu.SEPARATOR,
            pystray.MenuItem("Configure Remote…", lambda _i, _m: self._on_open_config(), default=True),
            pystray.MenuItem("Toggle Action Wheel", lambda _i, _m: self._on_toggle_wheel()),
            pystray.Menu.SEPARATOR,
            pystray.MenuItem("Quit", lambda _i, _m: self._on_quit()),
        )
        self._icon = pystray.Icon(
            "fire_talker",
            _make_icon_image("#64748b"),
            "FireTalker — Fire TV Remote",
            menu,
        )
        self._thread = threading.Thread(target=self._icon.run, name="fire-talker-tray", daemon=True)
        self._thread.start()

    def set_state(self, state: str, tooltip: str) -> None:
        if self._icon is None:
            return
        colors = {
            "connected": "#10b981",
            "listening": "#ef4444",
            "layer1": "#f59e0b",
            "waiting": "#64748b",
        }
        try:
            self._icon.icon = _make_icon_image(colors.get(state, "#64748b"))
            self._icon.title = tooltip
        except Exception:
            pass

    def stop(self) -> None:
        if self._icon is not None:
            try:
                self._icon.stop()
            except Exception:
                pass
            self._icon = None
