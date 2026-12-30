"""Cross-platform (Windows/Linux) hardware probe for Amazon Fire TV Voice Remote.

Enumerates HID collections, logs button HID reports, enables the remote's
built-in microphone via HID output report 0xF2, captures 16 kHz Opus audio
frames from input report 0xF0, decodes them to PCM via PyAV (libopus), and
writes a WAV file for verification.
"""

from __future__ import annotations

import argparse
import array
import math
import queue
import sys
import threading
import time
import wave
from dataclasses import dataclass
from pathlib import Path

import av
import hid

AMAZON_VID = 0x0171
REPORT_CONSUMER = 0x02
REPORT_AUDIO = 0xF0
REPORT_MIC = 0xF2
VOICE_USAGE = 0x0221  # Consumer Control: AC Search (Voice button on Fire TV remote)

KNOWN_CONSUMER_USAGES = {
    0x0030: "POWER",
    0x0040: "MENU",
    0x0041: "SELECT",
    0x0042: "UP",
    0x0043: "DOWN",
    0x0044: "LEFT",
    0x0045: "RIGHT",
    0x00B3: "FAST_FORWARD",
    0x00B4: "REWIND",
    0x00CD: "PLAY_PAUSE",
    0x00E2: "MUTE",
    0x00E9: "VOL_UP",
    0x00EA: "VOL_DOWN",
    0x0221: "VOICE (AC Search)",
    0x0223: "HOME (AC Home)",
    0x0224: "BACK (AC Back)",
}


class OpusStreamDecoder:
    """Decodes raw 16 kHz mono Opus frames from Fire TV remote into s16le PCM."""

    def __init__(self, sample_rate: int = 16000) -> None:
        self.sample_rate = sample_rate
        codec_name = "libopus"
        try:
            self._ctx = av.CodecContext.create(codec_name, "r")
        except Exception:
            self._ctx = av.CodecContext.create("opus", "r")
        self._ctx.sample_rate = sample_rate
        self._ctx.layout = "mono"
        self._resampler = av.AudioResampler(
            format="s16", layout="mono", rate=sample_rate
        )

    def decode(self, payload: bytes) -> bytes:
        pkt = av.Packet(payload)
        pcm_chunks: list[bytes] = []
        for frame in self._ctx.decode(pkt):
            for resampled in self._resampler.resample(frame):
                pcm_chunks.append(bytes(resampled.planes[0]))
        return b"".join(pcm_chunks)


@dataclass
class CollectionHandle:
    info: dict
    dev: hid.device
    label: str


def format_device(info: dict) -> str:
    vid = info.get("vendor_id", 0)
    pid = info.get("product_id", 0)
    up = info.get("usage_page", 0)
    u = info.get("usage", 0)
    iface = info.get("interface_number", -1)
    prod = info.get("product_string") or ""
    mfg = info.get("manufacturer_string") or ""
    path = info.get("path", b"")
    if isinstance(path, bytes):
        path_str = path.decode("utf-8", errors="replace")
    else:
        path_str = str(path)
    return (
        f"VID=0x{vid:04X} PID=0x{pid:04X} "
        f"usage_page=0x{up:04X} usage=0x{u:04X} iface={iface} "
        f"mfg={mfg!r} product={prod!r} path={path_str}"
    )


def is_candidate_remote(info: dict, vid: int | None, pid: int | None) -> bool:
    if vid is not None and info.get("vendor_id") != vid:
        return False
    if pid is not None and info.get("product_id") != pid:
        return False
    if vid is not None or pid is not None:
        return True
    if info.get("vendor_id") == AMAZON_VID:
        return True
    text = f"{info.get('manufacturer_string', '')} {info.get('product_string', '')}".lower()
    return any(tok in text for tok in ("fire", "alexa", "amazon"))


def list_devices(show_all: bool) -> list[dict]:
    devices = hid.enumerate()
    if not devices:
        print("No HID devices found.")
        return []
    matches = [d for d in devices if show_all or is_candidate_remote(d, None, None)]
    header = "All HID devices" if show_all else "Candidate Fire TV / Amazon HID devices"
    print(f"=== {header} ({len(matches)} found) ===")
    for idx, d in enumerate(matches):
        print(f"  [{idx}] {format_device(d)}")
    if not show_all and not matches:
        print("  (None matched Amazon VID 0x0171 or 'fire'/'alexa'/'amazon'.)")
        print("  Tip: Pair the remote in OS Bluetooth settings, or run with --all to inspect all HID devices.")
    return matches


def decode_consumer_slots(data: bytes) -> list[str]:
    if len(data) < 5:
        return []
    slots = [data[1] | (data[2] << 8), data[3] | (data[4] << 8)]
    names = []
    for code in slots:
        if code == 0:
            continue
        label = KNOWN_CONSUMER_USAGES.get(code, f"0x{code:04X}")
        names.append(f"{label} (0x{code:04X})")
    return names


def pcm_stats(pcm: bytes) -> tuple[float, float]:
    """Return (rms_dbfs, peak_dbfs) for 16-bit signed little-endian PCM."""
    if len(pcm) < 2:
        return -96.0, -96.0
    samples = array.array("h")
    samples.frombytes(pcm[: len(pcm) - (len(pcm) % 2)])
    if not samples:
        return -96.0, -96.0
    peak = max(abs(s) for s in samples)
    mean_sq = sum(s * s for s in samples) / len(samples)
    rms = math.sqrt(mean_sq)
    peak_db = 20.0 * math.log10(peak / 32768.0) if peak > 0 else -96.0
    rms_db = 20.0 * math.log10(rms / 32768.0) if rms > 0 else -96.0
    return rms_db, peak_db


def write_wav(path: Path, pcm: bytes, sample_rate: int = 16000) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    with wave.open(str(path), "wb") as wf:
        wf.setnchannels(1)
        wf.setsampwidth(2)
        wf.setframerate(sample_rate)
        wf.writeframes(pcm)


def send_mic_enable(handles: list[CollectionHandle], enable: bool) -> bool:
    """Send output report 0xF2 to enable/disable the Fire TV remote microphone."""
    val = 0x01 if enable else 0x00
    # Prefer vendor-defined collections (usage_page >= 0xFF00) first, then try all.
    ordered = sorted(
        handles,
        key=lambda h: (0 if h.info.get("usage_page", 0) >= 0xFF00 else 1),
    )
    for h in ordered:
        for payload in (bytes([REPORT_MIC, val]), bytes([REPORT_MIC, val, 0x00])):
            try:
                written = h.dev.write(payload)
                if written > 0:
                    print(
                        f"[MIC] Sent 0xF2={val:#04x} ({len(payload)}B -> wrote {written}B) on {h.label}"
                    )
                    return True
            except OSError:
                continue
    print(f"[MIC] WARNING: Failed to write 0xF2={val:#04x} to any open collection.")
    return False


def reader_loop(
    handle: CollectionHandle,
    out_queue: queue.Queue[tuple[CollectionHandle, bytes]],
    stop_event: threading.Event,
) -> None:
    while not stop_event.is_set():
        try:
            data = handle.dev.read(256, timeout_ms=100)
        except OSError as exc:
            if not stop_event.is_set():
                print(f"[ERR] Read error on {handle.label}: {exc}")
            break
        if data:
            out_queue.put((handle, bytes(data)))


def run_probe(args: argparse.Namespace) -> int:
    all_devs = hid.enumerate()
    targets = [d for d in all_devs if is_candidate_remote(d, args.vid, args.pid)]
    if not targets:
        print("No matching Fire TV remote HID device found.")
        print("Run with --list --all to inspect all connected HID devices.")
        return 1

    print(f"Found {len(targets)} HID collection(s) for remote:")
    handles: list[CollectionHandle] = []
    for idx, info in enumerate(targets):
        label = (
            f"col{idx}(up=0x{info.get('usage_page', 0):04X},"
            f"u=0x{info.get('usage', 0):04X})"
        )
        print(f"  {label}: {format_device(info)}")
        dev = hid.device()
        try:
            dev.open_path(info["path"])
            handles.append(CollectionHandle(info=info, dev=dev, label=label))
        except OSError as exc:
            print(f"    -> Could not open {label}: {exc}")

    if not handles:
        print("Could not open any HID collections for the remote.")
        return 1

    out_queue: queue.Queue[tuple[CollectionHandle, bytes]] = queue.Queue()
    stop_event = threading.Event()
    threads = [
        threading.Thread(
            target=reader_loop, args=(h, out_queue, stop_event), daemon=True
        )
        for h in handles
    ]
    for t in threads:
        t.start()

    decoder = OpusStreamDecoder(sample_rate=16000)
    voice_down = False
    pcm_buf = bytearray()
    raw_frames: list[bytes] = []
    recording_index = 0
    out_dir = Path(args.out_dir)

    print("\nListening for remote buttons and voice audio. Press Ctrl+C to stop.")
    if args.force_mic > 0:
        print(f"--force-mic active: enabling mic immediately for {args.force_mic:.1f}s...")
        send_mic_enable(handles, True)
        voice_down = True
        force_deadline = time.monotonic() + args.force_mic
    else:
        force_deadline = None

    try:
        while True:
            if force_deadline is not None and time.monotonic() >= force_deadline:
                send_mic_enable(handles, False)
                break

            try:
                handle, data = out_queue.get(timeout=0.1)
            except queue.Empty:
                continue

            report_id = data[0]

            if report_id == REPORT_AUDIO:
                payload = data[1:]
                raw_frames.append(payload)
                try:
                    pcm_chunk = decoder.decode(payload)
                    pcm_buf.extend(pcm_chunk)
                except Exception as exc:
                    if len(raw_frames) <= 3:
                        print(
                            f"[AUDIO] Opus decode error on frame {len(raw_frames)} "
                            f"(len={len(payload)}, hex={payload[:12].hex()}): {exc}"
                        )
                if len(raw_frames) in (1, 10, 50) or len(raw_frames) % 100 == 0:
                    print(
                        f"[AUDIO] {handle.label} frames={len(raw_frames)} "
                        f"last_len={len(payload)} pcm_bytes={len(pcm_buf)}"
                    )
                continue

            # Log non-audio reports (buttons)
            extra = ""
            if report_id == REPORT_CONSUMER:
                names = decode_consumer_slots(data)
                extra = f" -> {', '.join(names) if names else 'RELEASE'}"

                slots = (
                    (data[1] | (data[2] << 8), data[3] | (data[4] << 8))
                    if len(data) >= 5
                    else ()
                )
                voice_pressed = VOICE_USAGE in slots
                if voice_pressed and not voice_down:
                    voice_down = True
                    pcm_buf.clear()
                    raw_frames.clear()
                    decoder = OpusStreamDecoder(sample_rate=16000)
                    print(f"[BTN]   {handle.label} report=0x{report_id:02X} {data.hex(' ')}{extra}")
                    send_mic_enable(handles, True)
                    continue
                elif voice_down and not voice_pressed:
                    voice_down = False
                    print(f"[BTN]   {handle.label} report=0x{report_id:02X} {data.hex(' ')}{extra}")
                    send_mic_enable(handles, False)
                    recording_index += 1
                    _save_capture(out_dir, recording_index, bytes(pcm_buf), raw_frames)
                    continue

            print(f"[BTN]   {handle.label} report=0x{report_id:02X} len={len(data)} {data.hex(' ')}{extra}")

    except KeyboardInterrupt:
        print("\nStopping probe...")
        if voice_down:
            send_mic_enable(handles, False)
    finally:
        stop_event.set()
        for t in threads:
            t.join(timeout=0.5)
        for h in handles:
            try:
                h.dev.close()
            except OSError:
                pass
        if raw_frames and args.force_mic > 0:
            _save_capture(out_dir, 1, bytes(pcm_buf), raw_frames)

    return 0


def _save_capture(
    out_dir: Path, idx: int, pcm: bytes, raw_frames: list[bytes]
) -> None:
    if not raw_frames:
        print("[AUDIO] No 0xF0 audio frames received during this press.")
        return
    duration_s = len(pcm) / (16000 * 2) if pcm else 0.0
    rms_db, peak_db = pcm_stats(pcm)
    wav_path = out_dir / f"probe_recording_{idx}.wav"
    if pcm:
        write_wav(wav_path, pcm, sample_rate=16000)
        print(
            f"[AUDIO] Saved {wav_path} | frames={len(raw_frames)} "
            f"duration={duration_s:.2f}s rms={rms_db:.1f} dBFS peak={peak_db:.1f} dBFS"
        )
    else:
        raw_path = out_dir / f"probe_raw_{idx}.bin"
        raw_path.parent.mkdir(parents=True, exist_ok=True)
        raw_path.write_bytes(b"".join(raw_frames))
        print(
            f"[AUDIO] Decoded 0 PCM bytes from {len(raw_frames)} frames; "
            f"saved raw payload to {raw_path} for inspection."
        )


def parse_hex_int(value: str) -> int:
    return int(value, 0)


def main() -> int:
    parser = argparse.ArgumentParser(description="Fire TV Voice Remote HID/Opus probe")
    parser.add_argument("--list", action="store_true", help="List HID devices and exit")
    parser.add_argument("--all", action="store_true", help="Show all HID devices with --list")
    parser.add_argument("--vid", type=parse_hex_int, default=None, help="Override VID (e.g. 0x0171)")
    parser.add_argument("--pid", type=parse_hex_int, default=None, help="Override PID")
    parser.add_argument(
        "--force-mic",
        type=float,
        default=0.0,
        help="Immediately send 0xF2=1 and record for N seconds",
    )
    parser.add_argument(
        "--out-dir",
        default="media",
        help="Directory to write recorded WAV files (default: media)",
    )
    args = parser.parse_args()

    if args.list:
        list_devices(show_all=args.all)
        return 0
    return run_probe(args)


if __name__ == "__main__":
    raise SystemExit(main())
