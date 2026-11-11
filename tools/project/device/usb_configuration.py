"""Recover a serial-selected native MI6 composite left unconfigured by usbmuxd."""
from __future__ import annotations

import fcntl
import hashlib
import os
from pathlib import Path
import struct


def native_console(data: bytes) -> bool:
    """Recognize the native DeviceMux + CDC configuration, without USB requests."""
    if len(data) < 27 or data[:2] != b'\x12\x01':
        return False
    if data[8:14] != bytes.fromhex('ac05ac120106') or data[17] != 1:
        return False
    config = data[18:27]
    if config[:2] != b'\x09\x02' or int.from_bytes(config[2:4], 'little') != len(data) - 18:
        return False
    if config[4:6] != b'\x03\x01':
        return False
    interfaces = []
    union = False
    offset = 27
    while offset < len(data):
        size = data[offset]
        if size < 2 or offset + size > len(data):
            return False
        item = data[offset:offset + size]
        if item[1] == 4:
            if size != 9 or item[3] != 0:
                return False
            interfaces.append((item[2], *item[5:8]))
        if item == b'\x05\x24\x06\x01\x02':
            union = True
        offset += size
    return interfaces == [(0, 0xff, 0xfe, 2), (1, 2, 2, 1), (2, 10, 0, 0)] and union


def recover(serial: str | None, attempted: set, sysfs=Path('/sys/bus/usb/devices'),
            devfs=Path('/dev/bus/usb')) -> dict | None:
    """Set configuration 1 once per enumeration; never reset or unconfigure USB."""
    if not serial:
        return None
    for device in sorted(sysfs.glob('*')):
        try:
            if (device / 'idVendor').read_text().strip() != '05ac' or \
                    (device / 'idProduct').read_text().strip() != '12ac' or \
                    (device / 'serial').read_text().strip() != serial:
                continue
            before = (device / 'bConfigurationValue').read_text().strip()
            if before not in ('', '0') or any(device.glob(device.name + ':*')):
                continue
            descriptors = (device / 'descriptors').read_bytes()
            if not native_console(descriptors):
                continue
            bus = int((device / 'busnum').read_text())
            address = int((device / 'devnum').read_text())
        except (OSError, ValueError):
            continue
        key = (bus, address)
        if key in attempted:
            continue
        path = devfs / f'{bus:03d}' / f'{address:03d}'
        try:
            fd = os.open(path, os.O_RDWR | os.O_CLOEXEC)
        except (FileNotFoundError, PermissionError):
            # udev may still be assigning permissions to a newly added device.
            continue
        result = {'serial': serial, 'device': str(path), 'before': before,
                  'descriptors_sha256': hashlib.sha256(descriptors).hexdigest(),
                  'request': 'USBDEVFS_SETCONFIGURATION(1)', 'success': False}
        attempted.add(key)
        try:
            # Linux _IOR('U', 5, unsigned int), not a bus reset or raw control URB.
            fcntl.ioctl(fd, 0x80045505, struct.pack('I', 1))
            result['after'] = (device / 'bConfigurationValue').read_text().strip()
            result['success'] = result['after'] == '1'
        except OSError as error:
            result['error'] = str(error)
        finally:
            os.close(fd)
        return result
    return None
