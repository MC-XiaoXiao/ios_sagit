"""WCN3990 firmware and board calibrations from the sagit NON-HLOS image."""
import hashlib
from pathlib import Path
import struct
import tempfile
import zipfile

from project.firmware.input import FAT16, FIRMWARE_SHA256


BOARD_FILES = {
    0x04: 'b04', 0x07: 'b07', 0x09: 'b09', 0x0a: 'b0a', 0x0b: 'b0b',
    0xff: 'bin', 0x102: '102', 0x104: '104', 0x105: '105',
    0x106: '106', 0x108: '108',
}
DSP_SHA256 = '59a9ba4cd8113f2ed18a0187b1e3151d791aa3a6dac844745e06ad025aab2077'
BOARD_SHA256 = 'bf30ad1d1c246a4005f44716b8783cc1438726e6574768c9c8694bb31f9b0358'


def read_staged(directory):
    directory = Path(directory)
    board = (directory / 'board-2.bin').read_bytes()
    dsp = (directory / 'wlanmdsp.mbn').read_bytes()
    if hashlib.sha256(board).hexdigest() != BOARD_SHA256 or hashlib.sha256(dsp).hexdigest() != DSP_SHA256:
        raise ValueError('WLAN board catalog or DSP differs from the pinned sagit input')
    return board, dsp


def board_catalog(fat):
    def tlv(tag, value):
        return struct.pack('<II', tag, len(value)) + value + bytes(-len(value) % 4)

    data = bytearray(b'QCA-ATH10K-BOARD\0'.ljust(20, b'\0'))
    for board_id, extension in BOARD_FILES.items():
        name = f'bus=snoc,qmi-board-id={board_id:x}'.encode('ascii')
        board = fat.read('image/bdwlan.' + extension)
        if len(board) != 19152:
            raise ValueError('unexpected sagit BDF size for ' + extension)
        data.extend(tlv(0, tlv(0, name) + tlv(1, board)))
    return bytes(data)


def prepare(archive, output):
    with Path(archive).open('rb') as source:
        if hashlib.file_digest(source, 'sha256').hexdigest() != FIRMWARE_SHA256:
            raise ValueError('WLAN requires the pinned sagit stock firmware')
        with zipfile.ZipFile(source) as package:
            fat = FAT16(package.read('firmware-update/NON-HLOS.bin'))
    dsp = fat.read('image/wlanmdsp.mbn')
    board = board_catalog(fat)
    if hashlib.sha256(dsp).hexdigest() != DSP_SHA256 or hashlib.sha256(board).hexdigest() != BOARD_SHA256:
        raise ValueError('sagit WLAN board catalog or DSP differs from the pinned input')
    output = Path(output)
    output.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output) as temporary:
        for name, data in [('wlanmdsp.mbn', dsp), ('board-2.bin', board)]:
            pending = Path(temporary) / name
            pending.write_bytes(data)
            pending.replace(output / name)
