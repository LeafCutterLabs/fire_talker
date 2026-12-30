"""Audio routing for fire_talker: speed_speek TCP bridge + optional virtual mic output."""

from __future__ import annotations

import logging
import queue
import socket
import struct
import threading

log = logging.getLogger(__name__)

MSG_START = 0x01
MSG_AUDIO = 0x02
MSG_STOP = 0x03
MSG_CANCEL = 0x04
_HDR_FMT = "!BI"


def list_audio_output_devices() -> list[tuple[int, str, int]]:
    import sounddevice as sd

    devices = sd.query_devices()
    out = []
    for idx, dev in enumerate(devices):
        if dev["max_output_channels"] > 0:
            out.append((idx, dev["name"], int(dev["default_samplerate"])))
    return out


class SpeedSpeekBridgeClient:
    """Streams live 16 kHz mono s16le PCM & start/stop events to speed_speek over TCP."""

    def __init__(
        self,
        host: str = "127.0.0.1",
        port: int = 47621,
        source_label: str = "Fire TV Remote",
    ) -> None:
        self.host = host
        self.port = port
        self.source_label = source_label
        self._lock = threading.Lock()
        self._sock: socket.socket | None = None

    def _ensure_connected(self) -> bool:
        if self._sock is not None:
            return True
        try:
            sock = socket.create_connection((self.host, self.port), timeout=1.0)
            sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            self._sock = sock
            log.info("Connected to speed_speek bridge at %s:%d", self.host, self.port)
            return True
        except OSError as exc:
            log.warning(
                "Could not reach speed_speek at %s:%d (%s) — is speed_speek running?",
                self.host,
                self.port,
                exc,
            )
            return False

    def _send(self, msg_type: int, payload: bytes = b"", reconnect: bool = False) -> bool:
        frame = struct.pack(_HDR_FMT, msg_type, len(payload)) + payload
        with self._lock:
            if self._sock is None and reconnect:
                if not self._ensure_connected():
                    return False
            if self._sock is None:
                return False
            try:
                self._sock.sendall(frame)
                return True
            except OSError:
                self._close_locked()
                if reconnect and self._ensure_connected():
                    try:
                        assert self._sock is not None
                        self._sock.sendall(frame)
                        return True
                    except OSError:
                        self._close_locked()
                return False

    def send_start(self) -> bool:
        return self._send(MSG_START, self.source_label.encode("utf-8"), reconnect=True)

    def send_audio(self, pcm_s16le: bytes) -> bool:
        if not pcm_s16le:
            return True
        return self._send(MSG_AUDIO, pcm_s16le, reconnect=False)

    def send_stop(self) -> bool:
        return self._send(MSG_STOP, b"", reconnect=False)

    def send_cancel(self) -> bool:
        return self._send(MSG_CANCEL, b"", reconnect=False)

    def _close_locked(self) -> None:
        if self._sock is not None:
            try:
                self._sock.close()
            except OSError:
                pass
            self._sock = None

    def close(self) -> None:
        with self._lock:
            self._close_locked()


class VirtualMicOutput:
    """Streams live 16 kHz mono s16le PCM to a virtual audio cable / PipeWire sink."""

    def __init__(self, device_substring: str, sample_rate: int = 16000) -> None:
        self._device_substring = device_substring
        self._sample_rate = sample_rate
        self._queue: queue.Queue[bytes | None] = queue.Queue(maxsize=200)
        self._stop = threading.Event()
        self._thread: threading.Thread | None = None
        self._device_index: int | None = None

    def start(self) -> bool:
        import sounddevice as sd

        target = self._device_substring.strip().lower()
        for idx, dev in enumerate(sd.query_devices()):
            if dev["max_output_channels"] <= 0:
                continue
            if not target or target in dev["name"].lower():
                self._device_index = idx
                log.info("Virtual mic output -> [%d] %s", idx, dev["name"])
                break

        if self._device_index is None:
            log.warning(
                "Virtual mic output device %r not found; virtual mic disabled.",
                self._device_substring,
            )
            return False

        self._stop.clear()
        self._thread = threading.Thread(target=self._run, daemon=True)
        self._thread.start()
        return True

    def push_pcm(self, pcm_s16le: bytes) -> None:
        if self._thread is None or not pcm_s16le:
            return
        try:
            self._queue.put_nowait(pcm_s16le)
        except queue.Full:
            pass

    def _run(self) -> None:
        import sounddevice as sd

        try:
            with sd.RawOutputStream(
                samplerate=self._sample_rate,
                device=self._device_index,
                channels=1,
                dtype="int16",
                blocksize=320,
            ) as stream:
                while not self._stop.is_set():
                    try:
                        chunk = self._queue.get(timeout=0.1)
                    except queue.Empty:
                        continue
                    if chunk is None:
                        break
                    stream.write(chunk)
        except Exception:
            log.exception("Virtual mic stream error")

    def close(self) -> None:
        self._stop.set()
        try:
            self._queue.put_nowait(None)
        except queue.Full:
            pass
        if self._thread is not None:
            self._thread.join(timeout=1.0)
            self._thread = None
