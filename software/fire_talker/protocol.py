"""Fire TV Voice Remote HID report parser and Opus audio decoder."""

from __future__ import annotations

import array
import math
from typing import Callable

import av

from . import ButtonEvent

AMAZON_VID = 0x0171
REPORT_KEYBOARD = 0x01
REPORT_CONSUMER = 0x02
REPORT_VENDOR = 0xEF
REPORT_AUDIO = 0xF0
REPORT_MIC = 0xF2
VOICE_USAGE = 0x0221

# USB HID Keyboard Usage Page (0x07) codes sent on report 0x01 by Fire TV remotes
KEYBOARD_USAGES: dict[int, str] = {
    0x28: "SELECT",
    0x29: "BACK",
    0x4F: "RIGHT",
    0x50: "LEFT",
    0x51: "DOWN",
    0x52: "UP",
    0x58: "SELECT",  # Center button on B0CJZFM5NB (Keypad Enter)
    0x65: "MENU",
    0xF1: "BACK",    # Back button on B0CJZFM5NB
}

# USB HID Consumer Control Usage Page (0x0C) codes sent on report 0x02
CONSUMER_USAGES: dict[int, str] = {
    0x0030: "POWER",
    0x0040: "MENU",
    0x0041: "SELECT",
    0x0042: "UP",
    0x0043: "DOWN",
    0x0044: "LEFT",
    0x0045: "RIGHT",
    0x008D: "TV_GUIDE",  # TV icon button on B0CJZFM5NB
    0x00B3: "FAST_FORWARD",
    0x00B4: "REWIND",
    0x00CD: "PLAY_PAUSE",
    0x00E2: "MUTE",
    0x00E9: "VOL_UP",
    0x00EA: "VOL_DOWN",
    0x0221: "VOICE",
    0x0223: "HOME",
    0x0224: "BACK",
}

# Vendor report 0xEF app shortcut buttons (first byte) on B0CJZFM5NB
VENDOR_EF_USAGES: dict[int, str] = {
    0xA1: "APP_PRIME",
    0xA2: "APP_NETFLIX",
    0xA3: "APP_DISNEY",
    0xA4: "APP_PEACOCK",
}


class OpusStreamDecoder:
    """Decodes raw 16 kHz mono Opus packets from Fire TV remote into s16le PCM."""

    def __init__(self, sample_rate: int = 16000) -> None:
        self.sample_rate = sample_rate
        try:
            self._ctx = av.CodecContext.create("libopus", "r")
        except Exception:
            self._ctx = av.CodecContext.create("opus", "r")
        self._ctx.sample_rate = sample_rate
        self._ctx.layout = "mono"
        self._resampler = av.AudioResampler(
            format="s16", layout="mono", rate=sample_rate
        )

    def reset(self) -> None:
        self.__init__(self.sample_rate)

    def decode(self, payload: bytes) -> bytes:
        pkt = av.Packet(payload)
        chunks: list[bytes] = []
        for frame in self._ctx.decode(pkt):
            for resampled in self._resampler.resample(frame):
                chunks.append(bytes(resampled.planes[0]))
        return b"".join(chunks)


def pcm_rms_dbfs(pcm: bytes) -> float:
    if len(pcm) < 2:
        return -96.0
    samples = array.array("h")
    samples.frombytes(pcm[: len(pcm) - (len(pcm) % 2)])
    if not samples:
        return -96.0
    mean_sq = sum(s * s for s in samples) / len(samples)
    rms = math.sqrt(mean_sq)
    return 20.0 * math.log10(rms / 32768.0) if rms > 0 else -96.0


class RemoteReportParser:
    """Stateful parser tracking pressed buttons across HID reports 0x01, 0x02, 0xEF."""

    def __init__(self) -> None:
        self._active_by_report: dict[int, set[str]] = {}

    def feed(
        self,
        report_id: int,
        payload: bytes,
        on_button: Callable[[ButtonEvent], None],
    ) -> None:
        """Parse a non-audio HID report payload (without report_id byte) and emit press/release events."""
        current: set[str] = set()

        if report_id == REPORT_KEYBOARD:
            for b in payload:
                if b != 0:
                    current.add(KEYBOARD_USAGES.get(b, f"KEY_0x{b:02X}"))
        elif report_id == REPORT_CONSUMER and len(payload) >= 4:
            slots = (
                payload[0] | (payload[1] << 8),
                payload[2] | (payload[3] << 8),
            )
            for code in slots:
                if code != 0:
                    current.add(CONSUMER_USAGES.get(code, f"CONSUMER_0x{code:04X}"))
        elif report_id == REPORT_VENDOR and payload:
            if any(b != 0 for b in payload):
                code = payload[0]
                current.add(
                    VENDOR_EF_USAGES.get(code, f"VENDOR_{report_id:02X}_{payload.hex().upper()}")
                )
        else:
            if any(b != 0 for b in payload):
                current.add(f"VENDOR_{report_id:02X}_{payload.hex().upper()}")

        prev = self._active_by_report.get(report_id, set())
        released = prev - current
        pressed = current - prev

        for name in sorted(released):
            on_button(ButtonEvent(name=name, pressed=False, report_id=report_id, raw=payload))
        for name in sorted(pressed):
            on_button(ButtonEvent(name=name, pressed=True, report_id=report_id, raw=payload))

        self._active_by_report[report_id] = current

    def release_all(self, on_button: Callable[[ButtonEvent], None]) -> None:
        for report_id, names in list(self._active_by_report.items()):
            for name in sorted(names):
                on_button(ButtonEvent(name=name, pressed=False, report_id=report_id, raw=b""))
            names.clear()
