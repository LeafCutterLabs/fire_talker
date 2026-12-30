"""fire_talker: Universal Windows/Linux RemoteFlow-style controller & voice mic for Fire TV Remote."""

from __future__ import annotations

from dataclasses import dataclass


@dataclass(frozen=True)
class ButtonEvent:
    name: str
    pressed: bool
    report_id: int
    raw: bytes


@dataclass(frozen=True)
class VoiceEvent:
    kind: str  # "start", "audio", "stop"
    pcm: bytes = b""
