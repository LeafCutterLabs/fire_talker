"""Bumble (user-space BLE HCI over USB/WinUSB) probe for Amazon Fire TV Remote.

Connects directly to the Fire TV Voice Remote over a dedicated USB Bluetooth
dongle (bound to WinUSB on Windows via Zadig, or libusb on Linux), pairs/bonds
via SMP (persisting keys in software/bumble_keys.json), subscribes to ALL 0x1812
HID input reports (buttons + 0xF0 Opus audio), enables the remote mic via 0xF2
on Voice button hold, decodes 16 kHz mono Opus via PyAV (libopus), and writes
verified WAV recordings to media/.
"""

from __future__ import annotations

import argparse
import asyncio
import logging
from pathlib import Path

from bumble.core import UUID
from bumble.device import Device, Peer
from bumble.gatt import GATT_REPORT_CHARACTERISTIC, GATT_REPORT_REFERENCE_DESCRIPTOR
from bumble.keys import JsonKeyStore
from bumble.pairing import PairingConfig
from bumble.transport import open_transport

from probe_remote import (
    KNOWN_CONSUMER_USAGES,
    OpusStreamDecoder,
    REPORT_AUDIO,
    REPORT_CONSUMER,
    REPORT_MIC,
    VOICE_USAGE,
    pcm_stats,
    write_wav,
)

HID_SERVICE_UUID = UUID.from_16_bits(0x1812)
DEFAULT_KEYS_PATH = Path(__file__).with_name("bumble_keys.json")


def decode_consumer_slots_raw(payload: bytes) -> list[str]:
    """Decode 4-byte consumer control payload (without report ID prefix)."""
    if len(payload) < 4:
        return []
    slots = [payload[0] | (payload[1] << 8), payload[2] | (payload[3] << 8)]
    names = []
    for code in slots:
        if code == 0:
            continue
        label = KNOWN_CONSUMER_USAGES.get(code, f"0x{code:04X}")
        names.append(f"{label} (0x{code:04X})")
    return names


async def scan_for_remote(device: Device, target_addr: str | None, timeout: float) -> str:
    found_event = asyncio.Event()
    found_addr: list[str] = []

    def on_adv(adv):
        addr = str(adv.address)
        name = adv.data.get(0x09) or adv.data.get(0x08) or b""
        if isinstance(name, bytes):
            name_str = name.decode("utf-8", errors="ignore")
        else:
            name_str = str(name)
        if target_addr:
            if addr.lower().startswith(target_addr.lower()):
                print(f"[SCAN] Matched target {addr} name={name_str!r} rssi={adv.rssi}")
                found_addr.append(addr)
                found_event.set()
            return
        if name_str.upper() in ("AR", "AMAZON REMOTE") or "fire" in name_str.lower() or "amazon" in name_str.lower():
            print(f"[SCAN] Found candidate {addr} name={name_str!r} rssi={adv.rssi}")
            found_addr.append(addr)
            found_event.set()

    device.on("advertisement", on_adv)
    print(
        f"[SCAN] Scanning for {timeout:.0f}s... "
        "(Hold Home on the remote for 10s if not yet bonded with this dongle, or tap any button if already bonded.)"
    )
    await device.start_scanning()
    try:
        await asyncio.wait_for(found_event.wait(), timeout=timeout)
    finally:
        await device.stop_scanning()
        device.remove_listener("advertisement", on_adv)

    return found_addr[0]


async def run(args: argparse.Namespace) -> int:
    print(f"Opening HCI transport: {args.transport}")
    async with await open_transport(args.transport) as (hci_source, hci_sink):
        device = Device.with_hci(
            "FireTalker",
            "F0:F1:F2:F3:F4:F5",
            hci_source,
            hci_sink,
        )
        device.keystore = JsonKeyStore(
            namespace="fire_talker", filename=str(Path(args.keys))
        )
        device.pairing_config_factory = lambda _conn: PairingConfig(
            sc=True, mitm=False, bonding=True
        )
        await device.power_on()
        print(f"HCI powered on. Controller address: {device.public_address}")

        target = args.mac
        if args.scan or not target:
            target = await scan_for_remote(device, args.mac, args.scan_timeout)

        print(f"Connecting to {target}...")
        connection = await device.connect(target, timeout=20.0)
        print(f"Connected! handle=0x{connection.handle:04X}")

        try:
            print("Encrypting / pairing link...")
            if await device.keystore.get(str(connection.peer_address)):
                await connection.encrypt()
            else:
                await connection.pair()
            print("Link encrypted & bonded!")
        except Exception as exc:
            print(f"[WARN] Encrypt/pair returned: {exc} (continuing to GATT discovery)")

        peer = Peer(connection)
        try:
            mtu = await peer.request_mtu(247)
            print(f"Negotiated ATT MTU: {mtu}")
        except Exception as exc:
            print(f"[WARN] MTU negotiation skipped: {exc}")
        await peer.discover_services([HID_SERVICE_UUID])
        hid_services = peer.get_services_by_uuid(HID_SERVICE_UUID)
        if not hid_services:
            print("ERROR: 0x1812 HID service not found on remote.")
            return 1

        hid_svc = hid_services[0]
        await hid_svc.discover_characteristics()

        input_reports: dict[int, object] = {}
        output_reports: dict[int, object] = {}

        for ch in hid_svc.characteristics:
            if ch.uuid != GATT_REPORT_CHARACTERISTIC:
                continue
            await ch.discover_descriptors()
            rep_id = None
            rep_type = None
            for d in ch.descriptors:
                if d.type == GATT_REPORT_REFERENCE_DESCRIPTOR:
                    val = await d.read_value()
                    if len(val) >= 2:
                        rep_id, rep_type = val[0], val[1]
            print(
                f"  HID Report ch handle=0x{ch.handle:04X} props={ch.properties} "
                f"report_id={f'0x{rep_id:02X}' if rep_id is not None else 'None'} type={rep_type}"
            )
            if rep_id is not None:
                if rep_type == 1:  # Input report
                    input_reports[rep_id] = ch
                elif rep_type == 2:  # Output report
                    output_reports[rep_id] = ch

        mic_ch = output_reports.get(REPORT_MIC)
        print(
            f"\nMapped input reports: {[f'0x{k:02X}' for k in sorted(input_reports)]} | "
            f"output reports: {[f'0x{k:02X}' for k in sorted(output_reports)]}"
        )

        voice_down = False
        decoder = OpusStreamDecoder(sample_rate=16000)
        pcm_buf = bytearray()
        raw_frames: list[bytes] = []
        rec_idx = 0
        out_dir = Path(args.out_dir)

        async def set_mic(enable: bool) -> None:
            if mic_ch is None:
                print("[MIC] WARNING: Output report 0xF2 characteristic not found.")
                return
            payload = bytes([0x01 if enable else 0x00])
            try:
                await mic_ch.write_value(payload, with_response=False)
                print(f"[MIC] Wrote 0xF2 = {payload.hex()} (write_without_response)")
            except Exception:
                await mic_ch.write_value(payload, with_response=True)
                print(f"[MIC] Wrote 0xF2 = {payload.hex()} (write_with_response)")

        def save_capture() -> None:
            nonlocal rec_idx
            if not raw_frames:
                print("[AUDIO] No 0xF0 frames received during this press.")
                return
            rec_idx += 1
            dur = len(pcm_buf) / (16000 * 2) if pcm_buf else 0.0
            rms_db, peak_db = pcm_stats(bytes(pcm_buf))
            wav_path = out_dir / f"probe_recording_{rec_idx}.wav"
            if pcm_buf:
                write_wav(wav_path, bytes(pcm_buf), sample_rate=16000)
                print(
                    f"[AUDIO] Saved {wav_path} | frames={len(raw_frames)} "
                    f"duration={dur:.2f}s rms={rms_db:.1f} dBFS peak={peak_db:.1f} dBFS"
                )
            else:
                raw_path = out_dir / f"probe_raw_{rec_idx}.bin"
                raw_path.parent.mkdir(parents=True, exist_ok=True)
                raw_path.write_bytes(b"".join(raw_frames))
                print(f"[AUDIO] 0 PCM bytes decoded; saved raw frames to {raw_path}")

        def make_handler(rep_id: int):
            def on_notify(value: bytes) -> None:
                nonlocal voice_down, decoder
                if rep_id == REPORT_AUDIO:
                    raw_frames.append(value)
                    try:
                        pcm_buf.extend(decoder.decode(value))
                    except Exception as exc:
                        if len(raw_frames) <= 3:
                            print(
                                f"[AUDIO] Opus decode err frame {len(raw_frames)} "
                                f"len={len(value)} hex={value[:12].hex()}: {exc}"
                            )
                    if len(raw_frames) in (1, 10, 50) or len(raw_frames) % 100 == 0:
                        print(
                            f"[AUDIO] 0xF0 frames={len(raw_frames)} "
                            f"last_len={len(value)} pcm_bytes={len(pcm_buf)}"
                        )
                    return

                extra = ""
                if rep_id == REPORT_CONSUMER:
                    names = decode_consumer_slots_raw(value)
                    extra = f" -> {', '.join(names) if names else 'RELEASE'}"
                    slots = (
                        (value[0] | (value[1] << 8), value[2] | (value[3] << 8))
                        if len(value) >= 4
                        else ()
                    )
                    pressed = VOICE_USAGE in slots
                    if pressed and not voice_down:
                        voice_down = True
                        pcm_buf.clear()
                        raw_frames.clear()
                        decoder = OpusStreamDecoder(sample_rate=16000)
                        print(f"[BTN] report=0x{rep_id:02X} {value.hex(' ')}{extra}")
                        asyncio.create_task(set_mic(True))
                        return
                    if voice_down and not pressed:
                        voice_down = False
                        print(f"[BTN] report=0x{rep_id:02X} {value.hex(' ')}{extra}")
                        asyncio.create_task(set_mic(False))
                        save_capture()
                        return

                print(f"[BTN] report=0x{rep_id:02X} len={len(value)} {value.hex(' ')}{extra}")

            return on_notify

        for rep_id, ch in sorted(input_reports.items()):
            try:
                await ch.subscribe(make_handler(rep_id))
                print(f"[SUB] Subscribed to input report 0x{rep_id:02X}")
            except Exception as exc:
                print(f"[SUB] Failed on 0x{rep_id:02X}: {exc}")

        print("\nListening for buttons and Voice hold! Press Ctrl+C to quit.")
        disconnected = asyncio.Event()
        connection.on("disconnection", lambda _reason: disconnected.set())
        try:
            await disconnected.wait()
            print("Remote disconnected.")
        except (KeyboardInterrupt, asyncio.CancelledError):
            pass
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="Bumble USB-HCI probe for Fire TV Remote")
    parser.add_argument(
        "--transport",
        default="usb:0bda:a729",
        help="Bumble HCI transport (default: usb:0bda:a729)",
    )
    parser.add_argument(
        "--mac",
        default="",
        help="Remote BLE MAC address (omit with --scan to auto-discover)",
    )
    parser.add_argument(
        "--scan",
        action="store_true",
        help="Scan for the remote first (use on first pair with this dongle)",
    )
    parser.add_argument("--scan-timeout", type=float, default=20.0)
    parser.add_argument("--keys", default=str(DEFAULT_KEYS_PATH))
    parser.add_argument("--out-dir", default="media")
    parser.add_argument("--debug", action="store_true")
    args = parser.parse_args()

    logging.basicConfig(level=logging.DEBUG if args.debug else logging.WARNING)
    try:
        return asyncio.run(run(args))
    except KeyboardInterrupt:
        return 0


if __name__ == "__main__":
    raise SystemExit(main())
