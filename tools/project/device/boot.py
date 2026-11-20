"""Boot an explicit EFI in RAM, then collect a bounded USB diagnostic session."""
from __future__ import annotations

import argparse
import hashlib
import json
import math
from pathlib import Path
import re
import time

from project.build.boot_format import check_efi
from project.build.efi_ram import pack_ram_efi
from project.device.fastboot import Fastboot
from project.device import bridge, usb_console


def wait_product(client: Fastboot, serial: str) -> str:
    """Warm the read-only identity query; never repeat a launch or download."""
    for attempt in range(3):
        try:
            product = client.getvar(serial, 'product')
        except InterruptedError:
            raise
        except (OSError, TimeoutError):
            if attempt == 2:
                raise
            time.sleep(0.25)
            continue
        if product != 'sagit':
            raise ValueError(f'expected Mi 6 / sagit, found {product!r}; no EFI uploaded')
        return product
    raise AssertionError('unreachable product probe')


def wait_bridge(client: Fastboot, serial: str, timeout: float) -> None:
    """Catch the hosted boot menu using only a read-only service query."""
    deadline = time.monotonic() + timeout
    probe = Fastboot(timeout=min(timeout, 1), commands=client.commands)
    while time.monotonic() < deadline:
        try:
            if probe.getvar(serial, 'bridge-service') == '1':
                return
        except InterruptedError:
            raise
        except (OSError, ValueError, RuntimeError, TimeoutError):
            pass
        time.sleep(0.1)
    raise TimeoutError('bridge USB service was not verified; kernel upload and console commands were not sent')


def verify_boot_arg_command(token: str) -> str:
    # Each assignment only contributes its output when the reader succeeds.
    return ('if boot_args=$(/usr/sbin/sysctl -n kern.bootargs 2>/dev/null) || '
            'boot_args=$(command sysctl -n kern.bootargs 2>/dev/null) || '
            'boot_args=$(/usr/bin/wifictl boot-args 2>/dev/null) || '
            'boot_args=$(/System/Library/Extensions/wifictl boot-args 2>/dev/null); then '
            f'case " $boot_args " in *[[:space:]]"{token}"[[:space:]]*) true ;; '
            '*) printf "%s\\n" "Expected kernel boot argument is absent"; false ;; esac; '
            'else printf "%s\\n" "Could not read kern.bootargs"; false; fi')


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--efi', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True, help='new session directory; existing paths are refused')
    parser.add_argument('--serial', help='EDK2 Fastboot serial; auto-select only one device')
    parser.add_argument('--console-serial', help='native XNU USB serial, distinct from Fastboot serial')
    parser.add_argument('--expected-sha256', help='required identity of the EFI input')
    parser.add_argument('--receipt', type=Path, help='candidate receipt containing packed_efi_sha256')
    parser.add_argument('--kernel', type=Path, help='RAM kernel override; requires the EFI hosted bridge USB service')
    parser.add_argument('--dt', type=Path, help='RAM Apple DT override with --kernel; requires an expected DT hash')
    parser.add_argument('--expected-dt-sha256', help='required DT identity, or dt_sha256 in --receipt')
    parser.add_argument('--expected-kernel-sha256', help='required SHA256 of the kernel override')
    parser.add_argument('--expected-bridge-crc32', action='append', default=[], metavar='KIND=CRC32',
                        help='require an embedded kernel, dt, ramdisk or trustcache CRC before overrides')
    parser.add_argument('--require-boot-arg', metavar='NAME=VALUE',
                        help='verify a unique running kernel boot argument before console commands')
    parser.add_argument('--timeout', type=float, default=45, help='Fastboot deadline in seconds')
    parser.add_argument('--console-seconds', type=float, default=90, help='total console readiness and command deadline')
    parser.add_argument('--command', action='append', default=[], help='root Bash command, executed once after readiness')
    parser.add_argument('--no-console', action='store_true', help='return after the EFI launch acknowledgement')
    args = parser.parse_args(argv)
    if any(not math.isfinite(v) or v <= 0 for v in (args.timeout, args.console_seconds)):
        parser.error('timeouts must be finite and positive')
    if args.no_console and args.command:
        parser.error('--command requires console collection')
    if args.no_console and args.require_boot_arg:
        parser.error('--require-boot-arg requires console collection')
    if args.require_boot_arg and not re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9._-]*=[A-Za-z0-9._-]+',
                                                  args.require_boot_arg):
        parser.error('--require-boot-arg requires a single NAME=VALUE token')
    bridge_expected = {}
    for item in args.expected_bridge_crc32:
        kind, _, crc = item.partition('=')
        if kind not in ('kernel', 'dt', 'ramdisk', 'trustcache') or not re.fullmatch(r'[a-fA-F0-9]{8}', crc):
            parser.error('--expected-bridge-crc32 requires KIND=CRC32 with eight hexadecimal digits')
        if kind in bridge_expected:
            parser.error(f'duplicate --expected-bridge-crc32 for {kind}')
        bridge_expected[kind] = crc.lower()
    if args.expected_kernel_sha256 and not args.kernel:
        parser.error('--expected-kernel-sha256 requires --kernel')
    if args.dt and not args.kernel:
        parser.error('--dt requires --kernel to identify the complete RAM boot pair')
    if args.expected_dt_sha256 and not args.dt:
        parser.error('--expected-dt-sha256 requires --dt')
    try:
        expected_dt = args.expected_dt_sha256
        expected = args.expected_sha256
        expected_kernel = args.expected_kernel_sha256
        if args.receipt:
            receipt = json.loads(args.receipt.read_text())
            if not isinstance(receipt, dict):
                raise ValueError('candidate receipt must be a JSON object')
            if receipt.get('external_dt_required') and not args.dt:
                raise ValueError('candidate receipt requires --dt; the bundled DT has different boot arguments')
            if receipt.get('external_kernel_required') and not args.kernel:
                raise ValueError('candidate receipt requires --kernel; the EFI bundled kernel is a different candidate')
            recorded = receipt['packed_efi_sha256']
            if not isinstance(recorded, str):
                raise ValueError('receipt packed_efi_sha256 must be a string')
            if expected and expected.lower() != recorded.lower():
                raise ValueError('--receipt and --expected-sha256 disagree')
            expected = recorded
            if args.kernel:
                recorded_kernel = receipt['kernel_sha256']
                if not isinstance(recorded_kernel, str):
                    raise ValueError('receipt kernel_sha256 must be a string')
                if expected_kernel and expected_kernel.lower() != recorded_kernel.lower():
                    raise ValueError('--receipt and --expected-kernel-sha256 disagree')
                expected_kernel = recorded_kernel
            if args.dt and 'dt_sha256' in receipt:
                recorded_dt = receipt['dt_sha256']
                if not isinstance(recorded_dt, str):
                    raise ValueError('receipt dt_sha256 must be a string')
                if expected_dt and expected_dt.lower() != recorded_dt.lower():
                    raise ValueError('--receipt and --expected-dt-sha256 disagree')
                expected_dt = recorded_dt
        if args.dt and not expected_dt:
            raise ValueError('--dt requires --expected-dt-sha256 or receipt dt_sha256')
        for required in (expected, expected_kernel, expected_dt):
            if required and not re.fullmatch(r'[a-fA-F0-9]{64}', required):
                raise ValueError('expected SHA256 must contain exactly 64 hexadecimal digits')
        data = args.efi.read_bytes()
        check_efi(data)
        digest = hashlib.sha256(data).hexdigest()
        if expected and digest != expected.lower():
            raise ValueError('EFI SHA256 differs from the expected candidate; no USB operation performed')
        kernel_data = args.kernel.read_bytes() if args.kernel else None
        if kernel_data is not None:
            if not 32 <= len(kernel_data) <= 64 * 1024 * 1024 or kernel_data[:8] != bytes.fromhex('cffaedfe0c000001'):
                raise ValueError('kernel override must be an unpacked arm64 Mach-O, at most 64 MiB')
            kernel_digest = hashlib.sha256(kernel_data).hexdigest()
            if expected_kernel and kernel_digest != expected_kernel.lower():
                raise ValueError('kernel SHA256 differs from the expected candidate; no USB operation performed')
        dt_data = args.dt.read_bytes() if args.dt else None
        if dt_data is not None:
            if not 8 <= len(dt_data) <= 4 * 1024 * 1024:
                raise ValueError('DT override must be an unpacked Apple DT, at most 4 MiB')
            dt_digest = hashlib.sha256(dt_data).hexdigest()
            if dt_digest != expected_dt.lower():
                raise ValueError('DT SHA256 differs from the expected candidate; no USB operation performed')
            from project.firmware.filesystems import parse_apple_dt
            tree = parse_apple_dt(dt_data)
            chosen = [node for node in tree['children'] if node['name'] == 'chosen']
            command_line = chosen[0]['props'].get('bootargs', b'') if len(chosen) == 1 else b''
            if not command_line or len(command_line) > 1024 or command_line[-1] != 0 or b'\0' in command_line[:-1]:
                raise ValueError('DT must contain one chosen node with a terminated bootargs property of at most 1024 bytes')
        args.output.mkdir(parents=True, exist_ok=False)
    except (OSError, ValueError, KeyError, TypeError) as error:
        parser.error(str(error))
    # Stage a private snapshot: edits to the build output cannot change this run.
    snapshot = args.output / 'payload.efi'
    snapshot.write_bytes(data)
    kernel_snapshot = args.output / 'kernel.macho'
    if kernel_data is not None:
        kernel_snapshot.write_bytes(kernel_data)
    dt_snapshot = args.output / 'devicetree.apple-dt'
    if dt_data is not None:
        dt_snapshot.write_bytes(dt_data)
    client = Fastboot(timeout=args.timeout)
    report = {'success': False, 'persistent_written': False, 'uart_used': False,
              'input': str(args.efi.resolve()), 'sha256': digest, 'bytes': len(data),
              'phase': 'prepared', 'commands': client.commands, 'console_attempts': []}
    del data
    if kernel_data is not None:
        report['kernel'] = {'input': str(args.kernel.resolve()), 'sha256': kernel_digest,
                            'bytes': len(kernel_data)}
    if dt_data is not None:
        report['dt'] = {'input': str(args.dt.resolve()), 'sha256': dt_digest, 'bytes': len(dt_data)}
    if bridge_expected:
        report['bridge_crc32'] = {'expected': bridge_expected, 'observed': {}}
    if args.require_boot_arg:
        report['required_boot_arg'] = args.require_boot_arg
    def save():
        (args.output / 'session.json').write_text(json.dumps(report, indent=2) + '\n')

    def pack_oversize_efi(image: bytes, limit: int) -> Path:
        if hashlib.sha256(image).hexdigest() != digest:
            raise ValueError('EFI snapshot changed before packaging; no EFI uploaded')
        report['phase'] = 'packing-efi'
        save()
        packed = args.output / 'packed.efi'
        report['packed_efi'] = pack_ram_efi(image, packed, max_bytes=limit)
        report['phase'] = 'launch-pending'
        save()
        return packed

    client.pack_oversize_efi = pack_oversize_efi
    save()
    try:
        serial = client.select(args.serial, wait=True)
        report['serial'] = serial
        report['phase'] = 'identity-preflight'
        save()
        report['product'] = wait_product(client, serial)
        report['phase'] = 'launch-pending'
        save()
        report['crc32'] = client.launch_efi(serial, snapshot)
        report['efi_launch_acknowledged'] = True
        report['phase'] = 'efi-launch-acknowledged'
        save()
        if kernel_data is not None or bridge_expected:
            report['phase'] = 'bridge-wait'
            save()
            wait_bridge(client, serial, args.timeout)
        if bridge_expected:
            report['phase'] = 'bridge-identity-pending'
            save()
            for kind, expected_crc in bridge_expected.items():
                crc = client.getvar(serial, f'bridge-crc32:{kind}').lower()
                report['bridge_crc32']['observed'][kind] = crc
                if crc != expected_crc:
                    raise ValueError(f'embedded bridge {kind} CRC32 differs: {crc} != {expected_crc}; '
                                     'no override uploaded and boot was not continued')
            report['bridge_identity_verified'] = True
            save()
        if kernel_data is not None:
            report['phase'] = 'kernel-upload-pending'
            save()
            report['kernel']['upload'] = bridge.upload(client, serial, 'kernel', kernel_snapshot)
            report['phase'] = 'kernel-verified'
            save()
            if dt_data is not None:
                report['phase'] = 'dt-upload-pending'
                save()
                report['dt']['upload'] = bridge.upload(client, serial, 'dt', dt_snapshot)
                report['phase'] = 'dt-verified'
                save()
        if kernel_data is not None or bridge_expected:
            # No continue after an uncertain upload or failed identity check.
            client.run('continue', serial=serial)
            report['kernel_boot_acknowledged'] = True
            report['phase'] = 'kernel-boot-requested'
            save()
        if not args.no_console:
            deadline = time.monotonic() + args.console_seconds
            console_log = args.output / 'console.log'
            ready = False
            # Only this read-only root check may be repeated during early boot.
            # User commands are never retried after uncertain execution.
            while time.monotonic() < deadline:
                attempt = args.output / f'readiness-{len(report["console_attempts"])}.json'
                remaining = deadline - time.monotonic()
                options = ['--output', str(console_log), '--report', str(attempt), '--require-bash',
                           '--quiet', '--seconds', str(min(remaining, 25)), '--wait', str(min(remaining, 15)),
                           '--byte-delay', '0.01']
                if args.console_serial:
                    options += ['--serial', args.console_serial]
                input_budget_exhausted = False
                try:
                    # No user command has been sent. Cancel only an incomplete
                    # earlier readiness probe so its open quote cannot swallow
                    # every later probe. Never do this in the command batch.
                    ready = usb_console.main(options, cancel_readiness=bool(report['console_attempts'])) == 0
                except InterruptedError:
                    raise
                except usb_console.CommandInputBudgetError as error:
                    # The remaining total deadline cannot fit even the paced
                    # root probe. It sent no input; do not spin or start commands.
                    report['last_readiness_error'] = str(error)
                    input_budget_exhausted = True
                except (OSError, RuntimeError, TimeoutError) as error:
                    report['last_readiness_error'] = str(error)
                report['console_attempts'].append(str(attempt))
                save()
                if ready or input_budget_exhausted:
                    break
            if not ready:
                raise TimeoutError('EFI acknowledged, but root USB Bash was not verified before the deadline')
            report['phase'] = 'root-ready'
            report['root_bash_verified'] = True
            save()
            commands = args.command
            if args.require_boot_arg:
                # Keep the check and the caller's commands on one CDC connection.
                commands = [verify_boot_arg_command(args.require_boot_arg), *commands]
            if commands:
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise TimeoutError('console deadline expired before user commands; none sent')
                options = ['--output', str(console_log), '--report', str(args.output / 'console.json'),
                           '--require-bash', '--quiet', '--seconds', str(remaining), '--wait', str(remaining),
                           '--byte-delay', '0.01']
                if args.console_serial:
                    options += ['--serial', args.console_serial]
                report['phase'] = 'commands-pending'
                save()
                if usb_console.main([*options, *commands]):
                    raise RuntimeError('USB command batch failed; see console.json; commands were not retried')
                if args.require_boot_arg:
                    report['boot_identity_verified'] = True
            report['phase'] = 'console-complete'
        report['success'] = True
        outcome = 'RAM EFI launch acknowledged' if args.no_console else 'RAM USB diagnostic session completed'
        print(f'{outcome}: {digest}; session: {args.output / "session.json"}', flush=True)
        return 0
    except (OSError, ValueError, RuntimeError, TimeoutError) as error:
        report['error'] = str(error)
        report['operation_outcome_unknown'] = any('error' in item for item in client.commands)
        print(f'{error}; session: {args.output / "session.json"}', flush=True)
        return 1
    finally:
        save()


if __name__ == '__main__':
    raise SystemExit(main())
