"""Windows WinRT BLE GATT probe for paired Amazon Fire TV Remote.

Connects to an already-paired Amazon Remote by MAC address, subscribes to
vendor GATT notifications (5de20000, fe151500, cfbfa000), and simultaneously
watches whether Windows' HID driver exposes HID collections when the remote wakes.
"""

from __future__ import annotations

import argparse
import asyncio
import time

import hid
from winrt.windows.devices.bluetooth import BluetoothConnectionStatus, BluetoothLEDevice
from winrt.windows.devices.bluetooth.genericattributeprofile import (
    GattClientCharacteristicConfigurationDescriptorValue,
    GattCommunicationStatus,
    GattCharacteristicProperties,
)
from winrt.windows.storage.streams import DataReader

VENDOR_SERVICES = {
    "5de20000-5e8d-11e6-8b77-86f30ca893d3",
    "fe151500-5e8d-11e6-8b77-86f30ca893d3",
    "cfbfa000-762c-4912-a043-20e3ecde0a2d",
}


def mac_to_int(mac: str) -> int:
    return int(mac.replace(":", "").replace("-", ""), 16)


def read_ibuffer(buf) -> bytes:
    if buf is None or buf.length == 0:
        return b""
    reader = DataReader.from_buffer(buf)
    return bytes(reader.read_byte() for _ in range(buf.length))


def check_amazon_hid() -> list[dict]:
    return [d for d in hid.enumerate() if d.get("vendor_id") == 0x0171]


async def run(mac: str, duration: float) -> None:
    addr = mac_to_int(mac)
    dev = await BluetoothLEDevice.from_bluetooth_address_async(addr)
    if dev is None:
        print(f"Could not open BluetoothLEDevice for {mac}")
        return

    print(f"Opened: name={dev.name!r} status={dev.connection_status} id={dev.device_id}")

    def on_conn_changed(sender, _args):
        print(f"[CONN] status -> {sender.connection_status}")

    conn_token = dev.add_connection_status_changed(on_conn_changed)

    subscribed = []
    services_res = await dev.get_gatt_services_async()
    if services_res.status != GattCommunicationStatus.SUCCESS:
        print(f"get_gatt_services_async failed: {services_res.status}")
        return

    for svc in services_res.services:
        suuid = str(svc.uuid).lower()
        if suuid not in VENDOR_SERVICES:
            continue
        cres = await svc.get_characteristics_async()
        if cres.status != GattCommunicationStatus.SUCCESS:
            print(f"[SVC] {suuid} chars failed: {cres.status}")
            continue
        for ch in cres.characteristics:
            cuuid = str(ch.uuid).lower()
            props = ch.characteristic_properties
            if props & GattCharacteristicProperties.NOTIFY:
                def make_cb(uuid_str: str):
                    def _cb(_sender, args):
                        raw = read_ibuffer(args.characteristic_value)
                        print(f"[NOTIFY {uuid_str[:8]}] len={len(raw)} {raw.hex(' ')}")
                    return _cb

                tok = ch.add_value_changed(make_cb(cuuid))
                st = await ch.write_client_characteristic_configuration_descriptor_async(
                    GattClientCharacteristicConfigurationDescriptorValue.NOTIFY
                )
                print(f"[SUB] {cuuid[:8]} ({suuid[:8]}) -> status={st}")
                subscribed.append((ch, tok))

    print(f"\nListening for {duration:.0f}s... Press buttons & hold Voice on the remote!")
    last_hid_count = -1
    deadline = time.monotonic() + duration
    try:
        while time.monotonic() < deadline:
            hdevs = check_amazon_hid()
            if len(hdevs) != last_hid_count:
                last_hid_count = len(hdevs)
                print(f"[HID] Amazon VID=0x0171 HID collections visible: {len(hdevs)}")
                for d in hdevs:
                    print(
                        f"  PID=0x{d['product_id']:04X} up=0x{d['usage_page']:04X} "
                        f"u=0x{d['usage']:04X} path={d['path']}"
                    )
            await asyncio.sleep(0.5)
    finally:
        for ch, tok in subscribed:
            try:
                ch.remove_value_changed(tok)
            except Exception:
                pass
        try:
            dev.remove_connection_status_changed(conn_token)
        except Exception:
            pass
        print("Done.")


def main() -> None:
    parser = argparse.ArgumentParser(description="WinRT BLE GATT probe for Amazon Remote")
    parser.add_argument("--mac", required=True, help="Remote BLE MAC address (e.g. AA:BB:CC:DD:EE:FF)")
    parser.add_argument("--duration", type=float, default=20.0, help="Listen seconds")
    args = parser.parse_args()
    asyncio.run(run(args.mac, args.duration))


if __name__ == "__main__":
    main()
