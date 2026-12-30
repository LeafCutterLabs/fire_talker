"""Lightweight cross-platform Tkinter overlays: Dictation Status Pill & D-pad Action Wheel."""

from __future__ import annotations

import ctypes
import queue
import sys
import tkinter as tk
from typing import Any, Callable


def _apply_noactivate(win: tk.Toplevel) -> None:
    """Prevent overlay windows from stealing keyboard focus on Windows."""
    if sys.platform != "win32":
        return
    try:
        user32 = ctypes.windll.user32
        hwnd = user32.GetParent(win.winfo_id()) or win.winfo_id()
        GWL_EXSTYLE = -20
        WS_EX_TOOLWINDOW = 0x00000080
        WS_EX_NOACTIVATE = 0x08000000
        style = user32.GetWindowLongPtrW(hwnd, GWL_EXSTYLE)
        user32.SetWindowLongPtrW(hwnd, GWL_EXSTYLE, style | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW)
    except Exception:
        pass


def _show_noactivate(win: tk.Toplevel) -> None:
    if sys.platform == "win32":
        try:
            user32 = ctypes.windll.user32
            hwnd = user32.GetParent(win.winfo_id()) or win.winfo_id()
            _apply_noactivate(win)
            user32.ShowWindow(hwnd, 4)  # SW_SHOWNOACTIVATE
            return
        except Exception:
            pass
    win.deiconify()


class OverlayUI:
    """Thread-safe Tkinter overlay controller (must run mainloop on main thread)."""

    def __init__(
        self,
        wheel_items: list[dict[str, Any]],
        on_execute: Callable[[dict[str, Any]], None],
        show_status_pill: bool = True,
    ) -> None:
        self._wheel_items = wheel_items
        self._on_execute = on_execute
        self._show_status_pill = show_status_pill
        self._cmd_queue: queue.Queue[tuple[str, Any]] = queue.Queue()

        self._root = tk.Tk()
        self._root.withdraw()

        self._wheel_open = False
        self._wheel_index = 0
        self._pill_hide_after: str | None = None

        self._build_pill()
        self._build_wheel()
        self._poll()

    def _build_pill(self) -> None:
        self._pill = tk.Toplevel(self._root)
        self._pill.overrideredirect(True)
        self._pill.attributes("-topmost", True)
        try:
            self._pill.attributes("-alpha", 0.92)
        except tk.TclError:
            pass
        self._pill.configure(bg="#18181b")
        self._pill_label = tk.Label(
            self._pill,
            text="FireTalker ready",
            fg="#f4f4f5",
            bg="#18181b",
            font=("Segoe UI", 10, "bold"),
            padx=14,
            pady=8,
        )
        self._pill_label.pack()
        self._pill.withdraw()

    def _position_pill(self) -> None:
        self._pill.update_idletasks()
        w = self._pill.winfo_reqwidth()
        h = self._pill.winfo_reqheight()
        sw = self._root.winfo_screenwidth()
        sh = self._root.winfo_screenheight()
        self._pill.geometry(f"{w}x{h}+{sw - w - 24}+{sh - h - 64}")

    def _build_wheel(self) -> None:
        self._wheel = tk.Toplevel(self._root)
        self._wheel.overrideredirect(True)
        self._wheel.attributes("-topmost", True)
        try:
            self._wheel.attributes("-alpha", 0.95)
        except tk.TclError:
            pass
        self._wheel.configure(bg="#111114", highlightbackground="#3f3f46", highlightthickness=1)

        title = tk.Label(
            self._wheel,
            text="FireTalker Actions  (D-pad • Select • Back)",
            fg="#a1a1aa",
            bg="#111114",
            font=("Segoe UI", 9, "bold"),
            padx=16,
            pady=8,
        )
        title.pack(fill="x")

        self._wheel_frame = tk.Frame(self._wheel, bg="#111114")
        self._wheel_frame.pack(fill="x")
        self._row_labels: list[tk.Label] = []
        self._rebuild_wheel_rows()

        tk.Frame(self._wheel, bg="#111114", height=6).pack()
        self._wheel.withdraw()

    def _rebuild_wheel_rows(self) -> None:
        for child in self._wheel_frame.winfo_children():
            child.destroy()
        self._row_labels.clear()
        for item in self._wheel_items:
            lbl = tk.Label(
                self._wheel_frame,
                text=item.get("label", "Action"),
                fg="#e4e4e7",
                bg="#18181b",
                font=("Segoe UI", 11),
                anchor="w",
                padx=18,
                pady=8,
                width=26,
            )
            lbl.pack(fill="x", padx=8, pady=2)
            self._row_labels.append(lbl)
        if self._wheel_items:
            self._wheel_index = min(self._wheel_index, len(self._wheel_items) - 1)
        else:
            self._wheel_index = 0

    def _render_wheel(self) -> None:
        for idx, lbl in enumerate(self._row_labels):
            if idx == self._wheel_index:
                lbl.configure(bg="#2563eb", fg="#ffffff", font=("Segoe UI", 11, "bold"))
            else:
                lbl.configure(bg="#18181b", fg="#e4e4e7", font=("Segoe UI", 11))
        self._wheel.update_idletasks()
        w = self._wheel.winfo_reqwidth()
        h = self._wheel.winfo_reqheight()
        sw = self._root.winfo_screenwidth()
        sh = self._root.winfo_screenheight()
        self._wheel.geometry(f"{w}x{h}+{(sw - w) // 2}+{(sh - h) // 2}")

    # Thread-safe public methods
    def post_status(self, text: str, bg: str = "#18181b", auto_hide_ms: int = 2500) -> None:
        self._cmd_queue.put(("pill", (text, bg, auto_hide_ms)))

    def post_wheel_toggle(self) -> None:
        self._cmd_queue.put(("wheel_toggle", None))

    def post_wheel_nav(self, delta: int) -> None:
        self._cmd_queue.put(("wheel_nav", delta))

    def post_wheel_confirm(self) -> None:
        self._cmd_queue.put(("wheel_confirm", None))

    def post_wheel_cancel(self) -> None:
        self._cmd_queue.put(("wheel_cancel", None))

    def post_update_wheel(self, items: list[dict[str, Any]]) -> None:
        self._cmd_queue.put(("wheel_update", items))

    def post_quit(self) -> None:
        self._cmd_queue.put(("quit", None))

    @property
    def is_wheel_open(self) -> bool:
        return self._wheel_open

    def _poll(self) -> None:
        while True:
            try:
                cmd, payload = self._cmd_queue.get_nowait()
            except queue.Empty:
                break
            if cmd == "quit":
                self._root.quit()
                return
            elif cmd == "pill" and self._show_status_pill:
                text, bg, hide_ms = payload
                self._pill.configure(bg=bg)
                self._pill_label.configure(text=text, bg=bg)
                self._position_pill()
                _show_noactivate(self._pill)
                if self._pill_hide_after is not None:
                    self._root.after_cancel(self._pill_hide_after)
                    self._pill_hide_after = None
                if hide_ms > 0:
                    self._pill_hide_after = self._root.after(hide_ms, self._pill.withdraw)
            elif cmd == "wheel_toggle":
                if not self._wheel_items:
                    continue
                self._wheel_open = not self._wheel_open
                if self._wheel_open:
                    self._render_wheel()
                    _show_noactivate(self._wheel)
                else:
                    self._wheel.withdraw()
            elif cmd == "wheel_nav" and self._wheel_open and self._wheel_items:
                self._wheel_index = (self._wheel_index + payload) % len(self._wheel_items)
                self._render_wheel()
            elif cmd == "wheel_confirm" and self._wheel_open and self._wheel_items:
                item = self._wheel_items[self._wheel_index]
                self._wheel_open = False
                self._wheel.withdraw()
                self._root.after(40, lambda it=item: self._on_execute(it))
            elif cmd == "wheel_cancel" and self._wheel_open:
                self._wheel_open = False
                self._wheel.withdraw()
            elif cmd == "wheel_update":
                self._wheel_items = list(payload)
                self._rebuild_wheel_rows()
                if self._wheel_open:
                    self._render_wheel()

        self._root.after(25, self._poll)

    def run(self) -> None:
        self._root.mainloop()
