"""Build a RAM-only ARM64 EFI wrapper containing a checked MI6BOOT1 payload."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import tempfile

from project import ROOT
from project.build.boot_format import MAX_IMAGE, check_efi, pack_payload, unpack_payload

EDK2 = ROOT / 'boot/edk2-msm8998'
UEFI = EDK2 / 'Common/edk2'
LZMA = UEFI / 'MdeModulePkg/Library/LzmaCustomDecompressLib'
BOOT_FORMAT = EDK2 / 'Platforms/Msm8998FamilyPkg/Library/PlatformBootManagerLib'
LOADER = ROOT / 'boot/bridge/entry/ram_loader.c'

PAYLOAD_ASSEMBLY = '''\
.section .rdata,"dr"
.balign 16
.global Mi6Payload
Mi6Payload:
.quad Mi6PayloadStart
.global Mi6PayloadSha256
Mi6PayloadSha256:
.incbin "payload.sha256"
Mi6PayloadStart:
.incbin "payload.mi6"
.global Mi6PayloadEnd
Mi6PayloadEnd:
'''


def pack_ram_efi(efi: bytes, destination: Path, *, max_bytes: int = MAX_IMAGE) -> dict:
    """Write a relocatable EFI application that verifies and starts the source image in RAM."""
    if not 0 < max_bytes <= MAX_IMAGE:
        raise ValueError('RAM EFI download limit must be between 1 byte and 64 MiB')
    check_efi(efi)
    if not LOADER.is_file() or not (BOOT_FORMAT / 'XnuBootFormat.h').is_file() or \
            not (LZMA / 'Sdk/C/LzmaDec.c').is_file():
        raise ValueError('RAM EFI loader sources are missing; prepare the sagit EDK2 sources first')
    payload = pack_payload(efi)
    if len(payload) >= max_bytes:
        raise ValueError(f'compressed EFI payload is {len(payload)} bytes; Fastboot download limit is {max_bytes}')
    efi_digest = hashlib.sha256(efi).digest()
    destination = Path(destination).absolute()
    with tempfile.TemporaryDirectory(prefix='.ram-efi-', dir=destination.parent) as temporary:
        work = Path(temporary)

        def run(*command: str) -> None:
            result = subprocess.run(command, cwd=work, capture_output=True, text=True)
            if result.returncode:
                detail = result.stderr.strip() or result.stdout.strip()
                raise RuntimeError(f'RAM EFI build failed in {command[0]}: {detail}')

        (work / 'payload.mi6').write_bytes(payload)
        (work / 'payload.sha256').write_bytes(efi_digest)
        (work / 'payload.S').write_text(PAYLOAD_ASSEMBLY)

        include = UEFI / 'MdePkg/Include'
        flags = ('--target=aarch64-unknown-windows', '-ffreestanding', '-fno-builtin',
                 '-fno-stack-protector', '-fno-asynchronous-unwind-tables',
                 '-mstrict-align', '-mgeneral-regs-only', '-O2', '-I', str(include),
                 '-I', str(include / 'AArch64'), '-I', str(LZMA),
                 '-I', str(LZMA / 'Sdk/C'), '-I', str(BOOT_FORMAT))
        run('clang', *flags, '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
            '-c', str(LOADER), '-o', 'loader.obj')
        run('clang', *flags, '-include', 'Uefi.h', '-c', str(LZMA / 'Sdk/C/LzmaDec.c'),
            '-o', 'lzma.obj')
        run('clang', flags[0], '-c', 'payload.S', '-o', 'payload.obj')
        run('lld-link', '/machine:arm64', '/subsystem:efi_application', '/entry:efi_main',
            '/nodefaultlib', '/base:0', '/filealign:512', '/timestamp:0', '/out:ram.efi',
            'loader.obj', 'lzma.obj', 'payload.obj')

        packed = work / 'ram.efi'
        data = packed.read_bytes()
        check_efi(data)
        if len(data) > max_bytes:
            raise ValueError(f'packed EFI is {len(data)} bytes; Fastboot download limit is {max_bytes}')
        start = data.find(efi_digest + payload)
        if start < 0:
            raise ValueError('packed EFI does not contain the expected digest and payload')
        start += len(efi_digest)
        metadata, restored = unpack_payload(data[start:start + len(payload)])
        if restored != efi or metadata['efi_sha256'] != efi_digest.hex():
            raise ValueError('packed EFI did not round-trip')
        packed.replace(destination)

    return {'format': 'MI6BOOT1-lzma-efi', 'path': str(destination),
            'sha256': hashlib.sha256(data).hexdigest(), 'bytes': len(data),
            'efi_sha256': efi_digest.hex(), 'efi_bytes': len(efi),
            'stored_bytes': metadata['stored_bytes'], 'max_download_bytes': max_bytes}


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('input', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--max-bytes', type=int, default=MAX_IMAGE)
    args = parser.parse_args(argv)
    try:
        receipt = pack_ram_efi(args.input.read_bytes(), args.output, max_bytes=args.max_bytes)
    except (OSError, RuntimeError, ValueError) as error:
        parser.error(str(error))
    print(json.dumps(receipt, indent=2))
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
