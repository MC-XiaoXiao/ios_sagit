"""Copy a checked display snapshot over USB, without repeating display actions."""
from dataclasses import dataclass
from collections.abc import Callable
from pathlib import Path
import argparse
import base64
import hashlib
import json
import os
import re
import secrets
import select
import struct
import time
import zlib

from project.device.usb_console import open_port, ports, run_command

MAX_BYTES = 4 * 1024 * 1024
CHUNK_BYTES = 768
READ_BYTES = 64 * CHUNK_BYTES
MAX_STREAM_WIRE_BYTES = 12 * 1024 * 1024


class SnapshotChanged(ValueError):
    """The original copied image is no longer available; never capture again."""


@dataclass(frozen=True)
class Snapshot:
    generation: int
    timestamp: int
    width: int
    height: int
    bytes: int
    crc32: int
    copied_read_lease: int


def snapshot_info(text: str) -> Snapshot:
    rows = re.findall(
        r'^SCANOUT_EXPORT version=1 generation=(\d+) timestamp=(\d+) width=(\d+) '
        r'height=(\d+) bytes=(\d+) crc32=([0-9a-f]{8}) copied_read_lease=([01]) optical_verified=0$', text, re.M)
    if len(rows) != 1:
        raise ValueError('Missing or ambiguous snapshot metadata')
    row = rows[0]
    info = Snapshot(*(int(x) for x in row[:5]), int(row[5], 16), int(row[6]))
    if not (0 < info.generation <= 0xffffffff and 0 < info.timestamp <= 0xffffffffffffffff
            and 0 < info.width <= 4096 and 0 < info.height <= 4096 and 0 < info.bytes <= MAX_BYTES):
        raise ValueError('Snapshot metadata exceeds bounds')
    return info


def range_rows(text: str, info: Snapshot, offset: int, count: int, *, stream: bool = False) -> dict[int, bytes]:
    bounded = (offset == 0 and count == info.bytes) if stream else (
        0 <= offset < info.bytes and 0 < count <= min(READ_BYTES, info.bytes - offset))
    if not (0 < info.bytes <= MAX_BYTES and bounded):
        raise ValueError('Read range exceeds copied image bounds')
    if snapshot_info(text) != info:
        raise SnapshotChanged('Snapshot generation, image checksum or metadata changed')
    ends = re.findall(r'^SCANOUT_EXPORT_END generation=(\d+) offset=(\d+) bytes=(\d+)$', text, re.M)
    if ends != [(str(info.generation), str(offset), str(count))]:
        raise ValueError('Missing or ambiguous range footer')
    expected = {at: min(CHUNK_BYTES, offset + count - at) for at in range(offset, offset + count, CHUNK_BYTES)}
    rows: dict[int, bytes] = {}
    for gen, at, size, checksum, encoded in re.findall(
            r'^SCANOUT_EXPORT_DATA generation=(\d+) offset=(\d+) bytes=(\d+) '
            r'crc32=([0-9a-f]{8}) data=([A-Za-z0-9+/=]+)$', text, re.M):
        position, size = int(at), int(size)
        if int(gen) != info.generation:
            raise SnapshotChanged('Range belongs to a different snapshot')
        if position not in expected or size != expected[position] or position in rows:
            raise ValueError('Out-of-range, duplicate or incorrectly sized row')
        try:
            payload = base64.b64decode(encoded, validate=True)
        except ValueError:
            continue
        if len(payload) == size and zlib.crc32(payload) == int(checksum, 16):
            rows[position] = payload
    return rows


def collect(info: Snapshot, read_range: Callable[[int, int], str], retries: int = 3,
            report_error: Callable[[dict], None] = lambda _: None,
            initial_rows: dict[int, bytes] | None = None) -> bytes:
    """Retry only missing/corrupt copied bytes, never the arm/input operation."""
    if not 1 <= retries <= 5:
        raise ValueError('Read attempts must be in 1..5')
    if not 0 < info.bytes <= MAX_BYTES:
        raise ValueError('Copied image exceeds bounds')
    rows: dict[int, bytes] = dict(initial_rows) if initial_rows is not None else {}
    if initial_rows is not None:
        expected = {at: min(CHUNK_BYTES, info.bytes - at) for at in range(0, info.bytes, CHUNK_BYTES)}
        if any(at not in expected or not isinstance(part, bytes) or len(part) != expected[at]
               for at, part in rows.items()):
            raise ValueError('Invalid initial copied rows')
        # Keep a damaged full-stream response from producing thousands of
        # single-row commands. The copied snapshot remains available.
        if len(expected) - len(rows) > 64:
            raise ValueError('Copied stream exceeds bounded row-repair budget')

    def read(offset, count):
        for attempt in range(retries):
            try:
                return range_rows(read_range(offset, count), info, offset, count)
            except SnapshotChanged:
                raise
            except ValueError as error:
                report_error({'offset': offset, 'bytes': count, 'attempt': attempt + 1, 'error': str(error)})
        raise ValueError('Range metadata remained corrupt; snapshot retained, no display action repeated')

    for offset in range(0, info.bytes, READ_BYTES):
        count = min(READ_BYTES, info.bytes - offset)
        if initial_rows is None:
            rows.update(read(offset, count))
        for at in range(offset, offset + count, CHUNK_BYTES):
            for attempt in range(retries):
                if at in rows:
                    break
                report_error({'offset': at, 'bytes': min(CHUNK_BYTES, info.bytes - at),
                              'attempt': attempt + 1, 'error': 'Missing/corrupt payload; re-read same copied bytes'})
                rows.update(read(at, min(CHUNK_BYTES, info.bytes - at)))
            if at not in rows:
                raise ValueError('Copied payload remained corrupt; no display action repeated')
    data = b''.join(rows[at] for at in range(0, info.bytes, CHUNK_BYTES))
    if len(data) != info.bytes or zlib.crc32(data) != info.crc32:
        raise ValueError('Whole-image checksum mismatch')
    return data


def validate_png(data: bytes, info: Snapshot) -> None:
    """Check PNG framing, all chunk CRCs and bounded RGB scanline decompression."""
    if not 0 < len(data) == info.bytes <= MAX_BYTES or not data.startswith(b'\x89PNG\r\n\x1a\n'):
        raise ValueError('Not a PNG')
    at, header, ended, idat_closed = 8, None, False, False
    compressed = bytearray()
    while at < len(data):
        if len(data) - at < 12 or ended:
            raise ValueError('Truncated PNG or bytes after IEND')
        length = struct.unpack_from('>I', data, at)[0]
        if length > len(data) - at - 12:
            raise ValueError('PNG chunk exceeds file bounds')
        kind, payload = data[at + 4:at + 8], data[at + 8:at + 8 + length]
        checksum = struct.unpack_from('>I', data, at + 8 + length)[0]
        if zlib.crc32(kind + payload) != checksum:
            raise ValueError('PNG chunk CRC mismatch')
        if header is None and kind != b'IHDR':
            raise ValueError('IHDR must be first')
        if kind == b'IHDR':
            if header is not None or length != 13:
                raise ValueError('Invalid/duplicate IHDR')
            header = struct.unpack('>IIBBBBB', payload)
            if header[:2] != (info.width, info.height) or header[2] != 8 or header[3] not in (2, 6) or header[4:] != (0, 0, 0):
                raise ValueError('Unexpected PNG dimensions or RGB encoding')
        elif kind == b'IDAT':
            if idat_closed:
                raise ValueError('Discontinuous PNG IDAT')
            compressed.extend(payload)
        elif kind == b'IEND':
            if length or not compressed:
                raise ValueError('Invalid IEND or missing image data')
            ended = True
        elif not kind[0] & 0x20 and kind != b'PLTE':
            raise ValueError('Unknown critical PNG chunk')
        if compressed and kind != b'IDAT':
            idat_closed = True
        at += length + 12
    if not ended or header is None:
        raise ValueError('Incomplete PNG')
    stride = info.width * (3 if header[3] == 2 else 4) + 1
    expected = stride * info.height
    decoder = zlib.decompressobj()
    raw = decoder.decompress(compressed, expected + 1)
    if not decoder.eof or decoder.unused_data or decoder.unconsumed_tail or len(raw) != expected:
        raise ValueError('PNG decompression size/checksum mismatch')
    if any(raw[at] > 4 for at in range(0, expected, stride)):
        raise ValueError('Invalid PNG scanline filter')


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--serial', default='14DB4B75-26C9-57EB-BDFC-0EC03EB84BA5')
    parser.add_argument('--expected-boot-uuid', required=True)
    parser.add_argument('--output', type=Path, required=True, help='new host output directory')
    parser.add_argument('--stream', action='store_true', help='encode the immutable PNG once; CRC-check all rows and repair only missing rows')
    parser.add_argument('--arm', action='store_true', help='arm exactly once before reading; requires a subsequent real display completion')
    parser.add_argument('--expected-generation', type=int, help='require this existing copied snapshot')
    parser.add_argument('--poll-seconds', type=float, default=5)
    parser.add_argument('--read-attempts', type=int, default=3)
    args = parser.parse_args(argv)
    if not re.fullmatch(r'[0-9a-fA-F]{8}(?:-[0-9a-fA-F]{4}){3}-[0-9a-fA-F]{12}', args.expected_boot_uuid):
        parser.error('Invalid boot UUID')
    if not 0 <= args.poll_seconds <= 30 or not 1 <= args.read_attempts <= 5:
        parser.error('Polling must be in 0..30 seconds and read attempts in 1..5')
    if args.expected_generation is not None and (args.arm or not 0 < args.expected_generation <= 0xffffffff):
        parser.error('--expected-generation requires a valid existing generation without --arm')
    devices = ports(args.serial)
    if len(devices) != 1:
        parser.error('Exactly one matching MI6 USB console is required')
    args.output.mkdir(parents=True, exist_ok=False)
    fd = open_port(devices[0][0])
    result = {'success': False, 'transport': 'usb', 'uart_used': False, 'persistent_written': False,
              'expected_boot_uuid': args.expected_boot_uuid, 'arm_requested': args.arm, 'stream_requested': args.stream,
              'arm_attempts': 0, 'arm_acknowledged': False, 'commands': [], 'read_errors': [],
              'scope': 'Immutable driver snapshot; copied read-lease boundary reported separately. Host PNG only, no optical presentation or performance claim'}
    guard = secrets.token_hex(16)

    def save():
        (args.output / 'result.json').write_text(json.dumps(result, indent=2) + '\n')

    with (args.output / 'console.log').open('xb', buffering=0) as log:
        received = bytearray()
        command_start = 0

        def receive(port, timeout):
            if not select.select([port], [], [], timeout)[0]:
                return b''
            data = os.read(port, 65536)
            if not data:
                raise OSError('USB console disconnected')
            if args.stream and len(received) - command_start + len(data) > MAX_STREAM_WIRE_BYTES:
                raise ValueError('Copied stream exceeds bounded wire bytes; command not repeated')
            log.write(data)
            received.extend(data)
            return data

        def command(text, allow_unavailable=False, timeout=60):
            nonlocal command_start
            start = command_start = len(received)
            started = time.monotonic()
            result['pending_command'] = text
            save()
            status = run_command(fd, text, receive, timeout, .015)
            result.pop('pending_command')
            output = bytes(received[start:])
            result['commands'].append({'command': text, 'status': status, 'response_bytes': len(output),
                                       'response_sha256': hashlib.sha256(output).hexdigest(), 'elapsed_seconds': time.monotonic() - started})
            save()
            text = re.sub(r'\x1b\[[0-?]*[ -/]*[@-~]', '', output.decode(errors='replace')).replace('\r', '')
            if status and not (allow_unavailable and status == 1 and re.search(r'^SCANOUT_EXPORT unavailable=1$', text, re.M)):
                raise RuntimeError(f'Command exited {status}; no arm/input action repeated')
            return None if status else text

        def guarded(text, **kwargs):
            return command(f'test "$_mi6_capture_guard" = {guard} && {text}', **kwargs)

        def identity():
            output = guarded('/System/Library/Extensions/gpuctl shell-info')
            if not re.search(r'^GPU_BOOT_INFO status=0 errno=0 uuid=' + re.escape(args.expected_boot_uuid) + r'\b', output, re.M | re.I):
                raise SnapshotChanged('Boot identity changed')

        try:
            save()
            os.write(fd, b'\r')
            until = time.monotonic() + 1
            while time.monotonic() < until:
                receive(fd, .1)
            command(f'test -n "$BASH_VERSION" && test "$EUID" = 0 && _mi6_capture_guard={guard}')
            identity()
            if args.arm:
                # Set before transmitting. Unknown completion must not resend it.
                result['arm_attempts'] = 1
                save()
                output = guarded('/System/Library/Extensions/displayctl scanout-arm')
                if not re.search(r'^SCANOUT_ARM result=0x0 armed=1 completed=0 optical_verified=0$', output, re.M):
                    raise ValueError('Capture arm acknowledgement missing')
                result['arm_acknowledged'] = True
                save()
            deadline = time.monotonic() + args.poll_seconds
            while True:
                text = guarded('/System/Library/Extensions/displayctl scanout-export' + ('-stream' if args.stream else ''), allow_unavailable=True, timeout=600 if args.stream else 60)
                if text is not None:
                    info = snapshot_info(text)
                    break
                if time.monotonic() >= deadline:
                    raise TimeoutError('No completed copied snapshot; arm/input not repeated')
                receive(fd, .2)
            if args.expected_generation is not None and info.generation != args.expected_generation:
                raise SnapshotChanged('Existing generation differs from requested generation')
            result['snapshot'] = info.__dict__
            initial_rows = range_rows(text, info, 0, info.bytes, stream=True) if args.stream else None
            if args.stream:
                result['stream_valid_rows'] = len(initial_rows)
                result['stream_missing_rows'] = (info.bytes + CHUNK_BYTES - 1) // CHUNK_BYTES - len(initial_rows)
            save()

            def read_range(offset, count):
                print(f'Reading copied snapshot {info.generation}: {offset}/{info.bytes}', flush=True)
                return guarded(f'/System/Library/Extensions/displayctl scanout-export {info.generation} {offset} {count}')

            def record_error(error):
                result['read_errors'].append(error)
                save()

            data = collect(info, read_range, args.read_attempts, record_error, initial_rows=initial_rows)
            validate_png(data, info)
            identity()
            destination = args.output / 'scanout.png'
            destination.write_bytes(data)
            result.update(success=True, same_boot=True, png_sha256=hashlib.sha256(data).hexdigest(), png=str(destination.resolve()))
            save()
            return 0
        except BaseException as error:
            result.update(error=str(error), execution_outcome_unknown=bool(result.get('pending_command')))
            save()
            raise
        finally:
            os.close(fd)


if __name__ == '__main__':
    raise SystemExit(main())
