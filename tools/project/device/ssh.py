"""Connect OpenSSH directly to a serial-selected device over USB DeviceMux."""
import argparse
from pathlib import Path
import shlex
import shutil
import subprocess
import uuid


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--serial', required=True, help='Sagit USB serial (UUID)')
    parser.add_argument('--identity', type=Path, help='host-side OpenSSH private key')
    parser.add_argument('--known-hosts', type=Path, help='use a separate OpenSSH known_hosts file')
    actions = parser.add_subparsers(dest='action', required=True)
    actions.add_parser('shell', help='open a root shell')
    actions.add_parser('check', help='verify USB transport and root authentication')
    command = actions.add_parser('exec', help='run a quoted remote shell command')
    command.add_argument('command')
    logs = actions.add_parser('logs', help='read the GPU or display kernel log')
    logs.add_argument('scope', nargs='?', choices=('gpu', 'display'), default='gpu')
    args = parser.parse_args()
    try:
        if str(uuid.UUID(args.serial)).casefold() != args.serial.casefold():
            raise ValueError
    except ValueError:
        parser.error('--serial must be the hyphenated Sagit USB UUID')
    inetcat = shutil.which('inetcat')
    ssh = shutil.which('ssh')
    if not inetcat or not ssh:
        parser.error('install OpenSSH and the libusbmuxd inetcat utility')
    proxy = shlex.join([inetcat, '--local', '--udid', args.serial, '22'])
    argv = [ssh, '-o', f'ProxyCommand={proxy}', '-o', 'ConnectTimeout=10',
            '-o', 'ServerAliveInterval=15', '-o', 'ServerAliveCountMax=2',
            '-o', f'HostKeyAlias=mi6-usb-{args.serial.lower()}']
    if args.identity:
        argv += ['-o', 'IdentitiesOnly=yes', '-i', str(args.identity)]
    if args.known_hosts:
        argv += ['-o', 'UserKnownHostsFile=' + shlex.quote(str(args.known_hosts.resolve()))]
    argv.append('root@mi6-usb')
    if args.action == 'check':
        argv.append('test "$EUID" = 0 && printf "MI6_USB_SSH_READY\\n"')
    elif args.action == 'exec':
        argv.append(args.command)
    elif args.action == 'logs':
        argv.append('/System/Library/Extensions/gpuctl kernel-log' +
                    (' display' if args.scope == 'display' else ''))
    return subprocess.call(argv)
