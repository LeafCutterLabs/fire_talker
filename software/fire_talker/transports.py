"""Cross-platform remote transports: Bumble USB-HCI (Windows/Linux) and native Linux hidraw."""

from __future__ import annotations

import asyncio
import glob
import logging
import os
import sys
from pathlib import Path
from typing import Callable

from . import ButtonEvent, VoiceEvent
from .protocol import (
    AMAZON_VID,
    OpusStreamDecoder,
    REPORT_AUDIO,
    REPORT_MIC,
    RemoteReportParser,
)

log = logging.getLogger(__name__)


class BaseTransport:
    def __init__(
        self,
        on_button: Callable[[ButtonEvent], None],
        on_voice: Callable[[VoiceEvent], None],
        on_status: Callable[[str], None],
    ) -> None:
        self.on_button = on_button
        self.on_voice = on_voice
        self.on_status = on_status
        self._parser = RemoteReportParser()
        self._decoder = OpusStreamDecoder(sample_rate=16000)
        self._voice_down = False
        self._pcm_buf = bytearray()

    async def run(self, stop_event: asyncio.Event) -> None:
        raise NotImplementedError


class BumbleTransport(BaseTransport):
    """User-space BLE HCI transport via Google Bumble over USB (WinUSB on Windows / libusb on Linux)."""

    def __init__(
        self,
        usb_spec: str,
        remote_mac: str,
        keys_file: Path,
        scan_first: bool,
        on_button: Callable[[ButtonEvent], None],
        on_voice: Callable[[VoiceEvent], None],
        on_status: Callable[[str], None],
    ) -> None:
        super().__init__(on_button, on_voice, on_status)
        self._usb_spec = usb_spec
        self._remote_mac = remote_mac
        self._keys_file = keys_file
        self._scan_first = scan_first

    async def run(self, stop_event: asyncio.Event) -> None:
        from bumble.core import UUID
        from bumble.device import Device, Peer
        from bumble.gatt import (
            GATT_REPORT_CHARACTERISTIC,
            GATT_REPORT_REFERENCE_DESCRIPTOR,
        )
        from bumble.keys import JsonKeyStore
        from bumble.pairing import PairingConfig
        from bumble.transport import open_transport

        hid_uuid = UUID.from_16_bits(0x1812)

        self.on_status("Opening Bluetooth dongle...")
        async with await open_transport(self._usb_spec) as (hci_source, hci_sink):
            device = Device.with_hci(
                "FireTalker", "F0:F1:F2:F3:F4:F5", hci_source, hci_sink
            )
            self._keys_file.parent.mkdir(parents=True, exist_ok=True)
            device.keystore = JsonKeyStore(
                namespace="fire_talker", filename=str(self._keys_file)
            )
            device.pairing_config_factory = lambda _c: PairingConfig(
                sc=True, mitm=False, bonding=True
            )
            await device.power_on()
            log.info("Bumble HCI ready: %s", device.public_address)

            target = self._remote_mac
            need_scan = self._scan_first or not target

            while not stop_event.is_set():
                try:
                    if need_scan:
                        self.on_status("Scanning for Fire TV remote...")
                        target = await self._scan_once(device, target, stop_event)
                        if not target or stop_event.is_set():
                            continue
                        need_scan = False

                    self.on_status("Waiting for remote (tap any button)...")
                    connection = await device.connect(target, timeout=15.0)
                    log.info("Connected to %s (handle=0x%04X)", target, connection.handle)

                    try:
                        if await device.keystore.get(str(connection.peer_address)):
                            await connection.encrypt()
                        else:
                            await connection.pair()
                    except Exception as exc:
                        log.warning("Encrypt/pair warning: %s", exc)

                    peer = Peer(connection)
                    try:
                        await peer.request_mtu(247)
                    except Exception as exc:
                        log.warning("MTU request warning: %s", exc)

                    await peer.discover_services([hid_uuid])
                    svcs = peer.get_services_by_uuid(hid_uuid)
                    if not svcs:
                        log.error("0x1812 HID service missing; disconnecting")
                        await connection.disconnect()
                        await asyncio.sleep(1.0)
                        continue

                    hid_svc = svcs[0]
                    await hid_svc.discover_characteristics()

                    input_reports = {}
                    output_reports = {}
                    for ch in hid_svc.characteristics:
                        if ch.uuid != GATT_REPORT_CHARACTERISTIC:
                            continue
                        await ch.discover_descriptors()
                        rep_id = rep_type = None
                        for d in ch.descriptors:
                            if d.type == GATT_REPORT_REFERENCE_DESCRIPTOR:
                                val = await d.read_value()
                                if len(val) >= 2:
                                    rep_id, rep_type = val[0], val[1]
                        if rep_id is not None:
                            if rep_type == 1:
                                input_reports[rep_id] = ch
                            elif rep_type == 2:
                                output_reports[rep_id] = ch

                    mic_ch = output_reports.get(REPORT_MIC)

                    async def set_mic(enable: bool) -> None:
                        if mic_ch is None:
                            return
                        payload = bytes([0x01 if enable else 0x00])
                        try:
                            await mic_ch.write_value(payload, with_response=False)
                        except Exception:
                            try:
                                await mic_ch.write_value(payload, with_response=True)
                            except Exception as exc:
                                log.warning("Mic write failed: %s", exc)

                    def handle_button(evt: ButtonEvent) -> None:
                        if evt.name == "VOICE":
                            if evt.pressed and not self._voice_down:
                                self._voice_down = True
                                self._pcm_buf.clear()
                                self._decoder.reset()
                                asyncio.create_task(set_mic(True))
                                self.on_voice(VoiceEvent("start"))
                            elif not evt.pressed and self._voice_down:
                                self._voice_down = False
                                asyncio.create_task(set_mic(False))
                                self.on_voice(VoiceEvent("stop", bytes(self._pcm_buf)))
                                self._pcm_buf.clear()
                        self.on_button(evt)

                    def make_handler(rid: int):
                        def _on_notify(value: bytes) -> None:
                            if rid == REPORT_AUDIO:
                                if not self._voice_down:
                                    return
                                try:
                                    pcm = self._decoder.decode(value)
                                    if pcm:
                                        self._pcm_buf.extend(pcm)
                                        self.on_voice(VoiceEvent("audio", pcm))
                                except Exception as exc:
                                    log.debug("Opus decode error: %s", exc)
                                return
                            self._parser.feed(rid, value, handle_button)

                        return _on_notify

                    for rid, ch in sorted(input_reports.items()):
                        await ch.subscribe(make_handler(rid))

                    self.on_status("Connected")
                    disconnected = asyncio.Event()
                    connection.on("disconnection", lambda _r: disconnected.set())

                    wait_disc = asyncio.create_task(disconnected.wait())
                    wait_stop = asyncio.create_task(stop_event.wait())
                    done, pending = await asyncio.wait(
                        {wait_disc, wait_stop}, return_when=asyncio.FIRST_COMPLETED
                    )
                    for t in pending:
                        t.cancel()

                    if self._voice_down:
                        self._voice_down = False
                        self.on_voice(VoiceEvent("stop", bytes(self._pcm_buf)))
                        self._pcm_buf.clear()
                    self._parser.release_all(self.on_button)

                    if stop_event.is_set():
                        try:
                            await connection.disconnect()
                        except Exception:
                            pass
                        break
                    log.info("Remote slept/disconnected; waiting to reconnect...")

                except asyncio.TimeoutError:
                    continue
                except asyncio.CancelledError:
                    break
                except Exception as exc:
                    log.warning("Bumble connection loop error: %s", exc)
                    await asyncio.sleep(1.5)

    async def _scan_once(
        self, device, target_mac: str | None, stop_event: asyncio.Event
    ) -> str | None:
        found = asyncio.Event()
        result: list[str] = []

        def on_adv(adv):
            addr = str(adv.address)
            name = adv.data.get(0x09) or adv.data.get(0x08) or b""
            name_str = name.decode("utf-8", errors="ignore") if isinstance(name, bytes) else str(name)
            if target_mac and addr.lower().startswith(target_mac.split("/")[0].lower()):
                result.append(addr)
                found.set()
            elif not target_mac and (
                name_str.upper() in ("AR", "AMAZON REMOTE")
                or "amazon" in name_str.lower()
                or "fire" in name_str.lower()
            ):
                result.append(addr)
                found.set()

        device.on("advertisement", on_adv)
        await device.start_scanning()
        try:
            wait_found = asyncio.create_task(found.wait())
            wait_stop = asyncio.create_task(stop_event.wait())
            _done, pending = await asyncio.wait(
                {wait_found, wait_stop}, timeout=15.0, return_when=asyncio.FIRST_COMPLETED
            )
            for t in pending:
                t.cancel()
        finally:
            await device.stop_scanning()
            device.remove_listener("advertisement", on_adv)
        return result[0] if result else None


class HidrawTransport(BaseTransport):
    """Native Linux /dev/hidraw* transport (no spare USB dongle needed on Linux)."""

    def __init__(
        self,
        remote_mac: str,
        on_button: Callable[[ButtonEvent], None],
        on_voice: Callable[[VoiceEvent], None],
        on_status: Callable[[str], None],
    ) -> None:
        super().__init__(on_button, on_voice, on_status)
        self._remote_mac = remote_mac.split("/")[0].lower()

    @staticmethod
    def _find_hidraw_node(mac_lower: str) -> str | None:
        for uevent in sorted(glob.glob("/sys/class/hidraw/hidraw*/device/uevent")):
            try:
                text = Path(uevent).read_text(encoding="utf-8", errors="ignore").lower()
            except OSError:
                continue
            vid_ok = f"{AMAZON_VID:04x}" in text
            mac_ok = bool(mac_lower) and f"hid_uniq={mac_lower}" in text
            if mac_ok or (not mac_lower and vid_ok):
                node = "/dev/" + Path(uevent).parent.parent.name
                return node
        return None

    async def run(self, stop_event: asyncio.Event) -> None:
        if sys.platform == "win32":
            raise RuntimeError("HidrawTransport is Linux-only; use BumbleTransport on Windows.")

        loop = asyncio.get_running_loop()
        while not stop_event.is_set():
            node = self._find_hidraw_node(self._remote_mac)
            if not node:
                self.on_status("Waiting for Fire TV remote (/dev/hidraw)...")
                await asyncio.sleep(1.0)
                continue

            log.info("Opening %s", node)
            try:
                fd = os.open(node, os.O_RDWR | os.O_NONBLOCK)
            except OSError as exc:
                log.warning("Could not open %s: %s (check udev permissions)", node, exc)
                await asyncio.sleep(2.0)
                continue

            q: asyncio.Queue[bytes | None] = asyncio.Queue()

            def _ready() -> None:
                try:
                    data = os.read(fd, 256)
                    if data:
                        q.put_nowait(data)
                except BlockingIOError:
                    return
                except OSError:
                    q.put_nowait(None)

            loop.add_reader(fd, _ready)
            self.on_status("Connected")

            def set_mic(enable: bool) -> None:
                try:
                    os.write(fd, bytes([REPORT_MIC, 0x01 if enable else 0x00]))
                except OSError as exc:
                    log.warning("hidraw mic write failed: %s", exc)

            def handle_button(evt: ButtonEvent) -> None:
                if evt.name == "VOICE":
                    if evt.pressed and not self._voice_down:
                        self._voice_down = True
                        self._pcm_buf.clear()
                        self._decoder.reset()
                        set_mic(True)
                        self.on_voice(VoiceEvent("start"))
                    elif not evt.pressed and self._voice_down:
                        self._voice_down = False
                        set_mic(False)
                        self.on_voice(VoiceEvent("stop", bytes(self._pcm_buf)))
                        self._pcm_buf.clear()
                self.on_button(evt)

            try:
                while not stop_event.is_set():
                    try:
                        raw = await asyncio.wait_for(q.get(), timeout=0.5)
                    except asyncio.TimeoutError:
                        continue
                    if raw is None:
                        break
                    rid, payload = raw[0], raw[1:]
                    if rid == REPORT_AUDIO:
                        if self._voice_down:
                            try:
                                pcm = self._decoder.decode(payload)
                                if pcm:
                                    self._pcm_buf.extend(pcm)
                                    self.on_voice(VoiceEvent("audio", pcm))
                            except Exception as exc:
                                log.debug("Opus decode error: %s", exc)
                    else:
                        self._parser.feed(rid, payload, handle_button)
            finally:
                loop.remove_reader(fd)
                os.close(fd)
                if self._voice_down:
                    self._voice_down = False
                    self.on_voice(VoiceEvent("stop", bytes(self._pcm_buf)))
                    self._pcm_buf.clear()
                self._parser.release_all(self.on_button)
                log.info("hidraw disconnected; waiting to reconnect...")
