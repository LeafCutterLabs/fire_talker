"""Win32 BluetoothAPIs.dll GATT probe for Fire TV Remote 0x1812 HID service.

Bypasses WinRT's UWP UUID blocklist on 0x1812 by opening the Windows
'Bluetooth LE Generic Attribute Service' device interface directly via
SetupAPI + CreateFileW + BluetoothGATT*.
"""

from __future__ import annotations

import argparse
import ctypes
from ctypes import wintypes
import sys

# GUIDs
class GUID(ctypes.Structure):
    _fields_ = [
        ("Data1", wintypes.DWORD),
        ("Data2", wintypes.WORD),
        ("Data3", wintypes.WORD),
        ("Data4", ctypes.c_ubyte * 8),
    ]

    def __str__(self) -> str:
        d4 = bytes(self.Data4)
        return (
            f"{self.Data1:08x}-{self.Data2:04x}-{self.Data3:04x}-"
            f"{d4[0]:02x}{d4[1]:02x}-"
            f"{d4[2]:02x}{d4[3]:02x}{d4[4]:02x}{d4[5]:02x}{d4[6]:02x}{d4[7]:02x}"
        )


def make_guid(s: str) -> GUID:
    parts = s.strip("{}").split("-")
    d1 = int(parts[0], 16)
    d2 = int(parts[1], 16)
    d3 = int(parts[2], 16)
    d4_bytes = bytes.fromhex(parts[3] + parts[4])
    return GUID(d1, d2, d3, (ctypes.c_ubyte * 8)(*d4_bytes))


GUID_HID_GATT_SVC = make_guid("00001812-0000-1000-8000-00805F9B34FB")

# SetupAPI constants & structs
DIGCF_PRESENT = 0x00000002
DIGCF_DEVICEINTERFACE = 0x00000010
INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value
GENERIC_READ = 0x80000000
GENERIC_WRITE = 0x40000000
FILE_SHARE_READ = 0x00000001
FILE_SHARE_WRITE = 0x00000002
OPEN_EXISTING = 3
BLUETOOTH_GATT_FLAG_NONE = 0x00000000
BLUETOOTH_GATT_FLAG_FORCE_READ_FROM_CACHE = 0x00000008


class SP_DEVICE_INTERFACE_DATA(ctypes.Structure):
    _fields_ = [
        ("cbSize", wintypes.DWORD),
        ("InterfaceClassGuid", GUID),
        ("Flags", wintypes.DWORD),
        ("Reserved", ctypes.POINTER(ctypes.c_ulong)),
    ]


class BTH_LE_UUID_UNION(ctypes.Union):
    _fields_ = [
        ("ShortUuid", wintypes.USHORT),
        ("LongUuid", GUID),
    ]


class BTH_LE_UUID(ctypes.Structure):
    _fields_ = [
        ("IsShortUuid", wintypes.BOOLEAN),
        ("Value", BTH_LE_UUID_UNION),
    ]

    def __str__(self) -> str:
        if self.IsShortUuid:
            return f"0x{self.Value.ShortUuid:04X}"
        return str(self.Value.LongUuid)


class BTH_LE_GATT_SERVICE(ctypes.Structure):
    _fields_ = [
        ("ServiceUuid", BTH_LE_UUID),
        ("AttributeHandle", wintypes.USHORT),
    ]


class BTH_LE_GATT_CHARACTERISTIC(ctypes.Structure):
    _fields_ = [
        ("ServiceHandle", wintypes.USHORT),
        ("CharacteristicUuid", BTH_LE_UUID),
        ("AttributeHandle", wintypes.USHORT),
        ("CharacteristicValueHandle", wintypes.USHORT),
        ("IsBroadcastable", wintypes.BOOLEAN),
        ("IsReadable", wintypes.BOOLEAN),
        ("IsWritable", wintypes.BOOLEAN),
        ("IsWritableWithoutResponse", wintypes.BOOLEAN),
        ("IsSignedWritable", wintypes.BOOLEAN),
        ("IsNotifiable", wintypes.BOOLEAN),
        ("IsIndicatable", wintypes.BOOLEAN),
        ("HasExtendedProperties", wintypes.BOOLEAN),
    ]


class BTH_LE_GATT_DESCRIPTOR(ctypes.Structure):
    _fields_ = [
        ("ServiceHandle", wintypes.USHORT),
        ("CharacteristicHandle", wintypes.USHORT),
        ("DescriptorType", ctypes.c_int),
        ("DescriptorUuid", BTH_LE_UUID),
        ("AttributeHandle", wintypes.USHORT),
    ]


setupapi = ctypes.WinDLL("setupapi", use_last_error=True)
kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
bthapis = ctypes.WinDLL("BluetoothAPIs", use_last_error=True)

setupapi.SetupDiGetClassDevsW.argtypes = [
    ctypes.POINTER(GUID), wintypes.LPCWSTR, wintypes.HWND, wintypes.DWORD
]
setupapi.SetupDiGetClassDevsW.restype = ctypes.c_void_p

setupapi.SetupDiEnumDeviceInterfaces.argtypes = [
    ctypes.c_void_p, ctypes.c_void_p, ctypes.POINTER(GUID),
    wintypes.DWORD, ctypes.POINTER(SP_DEVICE_INTERFACE_DATA)
]
setupapi.SetupDiEnumDeviceInterfaces.restype = wintypes.BOOL

setupapi.SetupDiGetDeviceInterfaceDetailW.argtypes = [
    ctypes.c_void_p, ctypes.POINTER(SP_DEVICE_INTERFACE_DATA),
    ctypes.c_void_p, wintypes.DWORD, ctypes.POINTER(wintypes.DWORD), ctypes.c_void_p
]
setupapi.SetupDiGetDeviceInterfaceDetailW.restype = wintypes.BOOL

setupapi.SetupDiDestroyDeviceInfoList.argtypes = [ctypes.c_void_p]
setupapi.SetupDiDestroyDeviceInfoList.restype = wintypes.BOOL

kernel32.CreateFileW.argtypes = [
    wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD,
    ctypes.c_void_p, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p
]
kernel32.CreateFileW.restype = ctypes.c_void_p

kernel32.CloseHandle.argtypes = [ctypes.c_void_p]
kernel32.CloseHandle.restype = wintypes.BOOL

bthapis.BluetoothGATTGetServices.argtypes = [
    ctypes.c_void_p, wintypes.USHORT, ctypes.POINTER(BTH_LE_GATT_SERVICE),
    ctypes.POINTER(wintypes.USHORT), wintypes.ULONG
]
bthapis.BluetoothGATTGetServices.restype = ctypes.c_long

bthapis.BluetoothGATTGetCharacteristics.argtypes = [
    ctypes.c_void_p, ctypes.POINTER(BTH_LE_GATT_SERVICE), wintypes.USHORT,
    ctypes.POINTER(BTH_LE_GATT_CHARACTERISTIC), ctypes.POINTER(wintypes.USHORT),
    wintypes.ULONG
]
bthapis.BluetoothGATTGetCharacteristics.restype = ctypes.c_long

bthapis.BluetoothGATTGetDescriptors.argtypes = [
    ctypes.c_void_p, ctypes.POINTER(BTH_LE_GATT_CHARACTERISTIC), wintypes.USHORT,
    ctypes.POINTER(BTH_LE_GATT_DESCRIPTOR), ctypes.POINTER(wintypes.USHORT),
    wintypes.ULONG
]
bthapis.BluetoothGATTGetDescriptors.restype = ctypes.c_long

bthapis.BluetoothGATTGetDescriptorValue.argtypes = [
    ctypes.c_void_p, ctypes.POINTER(BTH_LE_GATT_DESCRIPTOR), wintypes.ULONG,
    ctypes.c_void_p, ctypes.POINTER(wintypes.USHORT), wintypes.ULONG
]
bthapis.BluetoothGATTGetDescriptorValue.restype = ctypes.c_long


def find_gatt_interface_paths(svc_guid: GUID, filter_substr: str = "") -> list[str]:
    hdev = setupapi.SetupDiGetClassDevsW(
        ctypes.byref(svc_guid), None, None, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE
    )
    if hdev == INVALID_HANDLE_VALUE:
        raise OSError(f"SetupDiGetClassDevsW failed: {ctypes.get_last_error()}")
    paths: list[str] = []
    try:
        idx = 0
        while True:
            did = SP_DEVICE_INTERFACE_DATA()
            did.cbSize = ctypes.sizeof(did)
            if not setupapi.SetupDiEnumDeviceInterfaces(
                hdev, None, ctypes.byref(svc_guid), idx, ctypes.byref(did)
            ):
                break
            idx += 1
            req_size = wintypes.DWORD(0)
            setupapi.SetupDiGetDeviceInterfaceDetailW(
                hdev, ctypes.byref(did), None, 0, ctypes.byref(req_size), None
            )
            if req_size.value == 0:
                continue
            buf = ctypes.create_string_buffer(req_size.value)
            # cbSize for SP_DEVICE_INTERFACE_DETAIL_DATA_W is 8 on 64-bit, 6 on 32-bit
            cb = 8 if ctypes.sizeof(ctypes.c_void_p) == 8 else 6
            ctypes.memmove(buf, ctypes.byref(wintypes.DWORD(cb)), 4)
            if setupapi.SetupDiGetDeviceInterfaceDetailW(
                hdev, ctypes.byref(did), buf, req_size.value, None, None
            ):
                raw_w = buf.raw[4:]
                path = raw_w.decode("utf-16-le").split("\x00", 1)[0]
                if not filter_substr or filter_substr.lower() in path.lower():
                    paths.append(path)
    finally:
        setupapi.SetupDiDestroyDeviceInfoList(hdev)
    return paths


def read_descriptor_raw(handle: ctypes.c_void_p, desc: BTH_LE_GATT_DESCRIPTOR) -> bytes:
    req_size = wintypes.USHORT(0)
    bthapis.BluetoothGATTGetDescriptorValue(
        handle, ctypes.byref(desc), 0, None, ctypes.byref(req_size),
        BLUETOOTH_GATT_FLAG_FORCE_READ_FROM_CACHE,
    )
    if req_size.value == 0:
        return b""
    buf = ctypes.create_string_buffer(req_size.value)
    hr = bthapis.BluetoothGATTGetDescriptorValue(
        handle, ctypes.byref(desc), req_size.value, buf, ctypes.byref(req_size),
        BLUETOOTH_GATT_FLAG_FORCE_READ_FROM_CACHE,
    )
    if hr != 0:
        return b""
    # BTH_LE_GATT_DESCRIPTOR_VALUE header: DescriptorType(4), DescriptorUuid(24), union(4?), DataSize(4), Data[...]
    # Let's return the last few bytes or inspect exact offset dynamically.
    return buf.raw[: req_size.value]


def inspect_service_path(path: str) -> None:
    print(f"Opening: {path}")
    h = kernel32.CreateFileW(
        path,
        GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        None,
        OPEN_EXISTING,
        0,
        None,
    )
    if h == INVALID_HANDLE_VALUE or not h:
        err = ctypes.get_last_error()
        print(f"  CreateFileW (RW) failed: err={err}, trying READ-only...")
        h = kernel32.CreateFileW(
            path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
            None, OPEN_EXISTING, 0, None,
        )
        if h == INVALID_HANDLE_VALUE or not h:
            print(f"  CreateFileW (RO) failed: err={ctypes.get_last_error()}")
            return
    try:
        svc_count = wintypes.USHORT(0)
        bthapis.BluetoothGATTGetServices(h, 0, None, ctypes.byref(svc_count), BLUETOOTH_GATT_FLAG_NONE)
        print(f"  Services count: {svc_count.value}")
        if svc_count.value == 0:
            return
        svcs = (BTH_LE_GATT_SERVICE * svc_count.value)()
        hr = bthapis.BluetoothGATTGetServices(
            h, svc_count.value, svcs, ctypes.byref(svc_count), BLUETOOTH_GATT_FLAG_NONE
        )
        if hr != 0:
            print(f"  BluetoothGATTGetServices hr=0x{hr & 0xFFFFFFFF:08X}")
            return
        for svc in svcs:
            print(f"  SVC {svc.ServiceUuid} handle=0x{svc.AttributeHandle:04X}")
            ch_count = wintypes.USHORT(0)
            bthapis.BluetoothGATTGetCharacteristics(
                h, ctypes.byref(svc), 0, None, ctypes.byref(ch_count), BLUETOOTH_GATT_FLAG_NONE
            )
            if ch_count.value == 0:
                continue
            chars = (BTH_LE_GATT_CHARACTERISTIC * ch_count.value)()
            hr = bthapis.BluetoothGATTGetCharacteristics(
                h, ctypes.byref(svc), ch_count.value, chars, ctypes.byref(ch_count), BLUETOOTH_GATT_FLAG_NONE
            )
            if hr != 0:
                print(f"    GetCharacteristics hr=0x{hr & 0xFFFFFFFF:08X}")
                continue
            for ch in chars:
                flags = []
                if ch.IsReadable:
                    flags.append("R")
                if ch.IsWritable:
                    flags.append("W")
                if ch.IsWritableWithoutResponse:
                    flags.append("WnR")
                if ch.IsNotifiable:
                    flags.append("N")
                if ch.IsIndicatable:
                    flags.append("I")
                print(
                    f"    CH {ch.CharacteristicUuid} attr=0x{ch.AttributeHandle:04X} "
                    f"val=0x{ch.CharacteristicValueHandle:04X} [{','.join(flags)}]"
                )
                d_count = wintypes.USHORT(0)
                bthapis.BluetoothGATTGetDescriptors(
                    h, ctypes.byref(ch), 0, None, ctypes.byref(d_count), BLUETOOTH_GATT_FLAG_NONE
                )
                if d_count.value == 0:
                    continue
                descs = (BTH_LE_GATT_DESCRIPTOR * d_count.value)()
                hr = bthapis.BluetoothGATTGetDescriptors(
                    h, ctypes.byref(ch), d_count.value, descs, ctypes.byref(d_count), BLUETOOTH_GATT_FLAG_NONE
                )
                if hr == 0:
                    for d in descs:
                        extra = ""
                        if d.DescriptorUuid.IsShortUuid and d.DescriptorUuid.Value.ShortUuid == 0x2908:
                            raw = read_descriptor_raw(h, d)
                            if len(raw) >= 2:
                                extra = f" report_id=0x{raw[-2]:02X} type={raw[-1]} (raw_len={len(raw)})"
                        print(
                            f"      DESC {d.DescriptorUuid} handle=0x{d.AttributeHandle:04X}{extra}"
                        )
    finally:
        kernel32.CloseHandle(h)


def main() -> int:
    parser = argparse.ArgumentParser(description="Win32 BluetoothAPIs.dll 0x1812 GATT probe")
    parser.add_argument("--filter", default="0171", help="Substring to match in device path")
    args = parser.parse_args()
    paths = find_gatt_interface_paths(GUID_HID_GATT_SVC, args.filter)
    print(f"Found {len(paths)} interface(s) for 0x1812 matching {args.filter!r}:")
    for p in paths:
        inspect_service_path(p)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
