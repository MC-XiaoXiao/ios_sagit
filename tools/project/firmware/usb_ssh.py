"""Build the optional key-only USB SSH service for development images."""
import base64
import hashlib
import os
from pathlib import Path
import plistlib
import shlex
import subprocess
import tarfile

from project import ROOT


VERSION = '2026.94'
ARCHIVE = f'dropbear-{VERSION}.tar.bz2'
URL = f'https://matt.ucc.asn.au/dropbear/releases/{ARCHIVE}'
SHA256 = 'e098034a843699200c8c977a991fff73159735bf795d5f72ef672c41a6b1ae81'
SERVICE = 'org.mi6.debug.usb-ssh'
SERVER = '/usr/libexec/mi6-dropbear'
KEY_DIRECTORY = '/private/etc/mi6-usb-ssh'


def public_key(path: Path) -> str:
    fields = path.read_text(encoding='ascii').strip().splitlines()
    if len(fields) != 1:
        raise ValueError('USB SSH requires one OpenSSH Ed25519 public key')
    fields = fields[0].split(maxsplit=2)
    if len(fields) < 2 or fields[0] != 'ssh-ed25519':
        raise ValueError('USB SSH requires one OpenSSH Ed25519 public key')
    data = base64.b64decode(fields[1], validate=True)
    prefix = b'\x00\x00\x00\x0bssh-ed25519\x00\x00\x00\x20'
    if not data.startswith(prefix) or len(data) != len(prefix) + 32:
        raise ValueError('invalid Ed25519 public key payload')
    return 'ssh-ed25519 ' + base64.b64encode(data).decode('ascii') + '\n'


def prepare(work: Path, overlay: Path, key: str) -> None:
    work.mkdir(parents=True)
    cached = ROOT / 'build/cache/usb-ssh' / ARCHIVE
    archive = cached if cached.is_file() else work / ARCHIVE
    if archive != cached:
        subprocess.run(['curl', '--fail', '--location', '--silent', '--show-error',
                        '--max-time', '180', '-o', str(archive), URL], check=True)
    if hashlib.sha256(archive.read_bytes()).hexdigest() != SHA256:
        raise ValueError('Dropbear release SHA-256 mismatch')
    with tarfile.open(archive, 'r:bz2') as tar:
        tar.extractall(work, filter='data')
    source = work / f'dropbear-{VERSION}'
    session = source / 'src/common-session.c'
    code = session.read_text()
    start = code.find('const char* get_user_shell() {\n')
    end = code.find('\nvoid fill_passwd(', start)
    if start < 0 or end < 0:
        raise ValueError('Dropbear shell entry differs from the pinned source')
    # Only root uses this development key. Its stock passwd shell is /bin/sh,
    # while the firmware overlay installs Bash at /usr/bin/bash.
    shell = 'const char* get_user_shell() {\n    return "/usr/bin/bash";\n}\n'
    code = code[:start] + shell + code[end:]
    lookup = 'pw = getpwnam(username);'
    if code.count(lookup) != 1:
        raise ValueError('Dropbear account lookup differs from the pinned source')
    session.write_text(code.replace(lookup, 'pw = strcmp(username, "root") == 0 ? getpwnam(username) : NULL;'))
    build = work / 'build'
    build.mkdir()
    sdk = ROOT / 'tools/sdk/iPhoneOS18.6.sdk'
    env = dict(os.environ, CC=shlex.join(['clang', '--target=arm64-apple-ios18.6',
        '-isysroot', str(sdk), '-fuse-ld=lld']), AR='llvm-ar', RANLIB='llvm-ranlib',
        CFLAGS='-Oz -Wno-nullability-completeness -Wno-unused-command-line-argument',
        LDFLAGS='-Wl,-adhoc_codesign')
    subprocess.run([str(source / 'configure'), '--host=aarch64-apple-darwin',
                    '--disable-zlib', '--disable-shadow', '--disable-syslog',
                    '--disable-lastlog', '--disable-utmp', '--disable-utmpx',
                    '--disable-wtmp', '--disable-wtmpx'], cwd=build, env=env, check=True)
    (build / 'localoptions.h').write_text('''#define DROPBEAR_DEFADDRESS "127.0.0.1"
#define DROPBEAR_SVR_MULTIUSER 1
/* Darwin has no setresgid for the optional saved utmp group. */
#define DROPBEAR_SVR_DROP_PRIVS 0
#define DROPBEAR_SVR_PASSWORD_AUTH 0
#define DROPBEAR_SVR_PAM_AUTH 0
#define DROPBEAR_SVR_LOCALTCPFWD 0
#define DROPBEAR_SVR_REMOTETCPFWD 0
#define DROPBEAR_SVR_LOCALSTREAMFWD 0
#define DROPBEAR_SVR_REMOTESTREAMFWD 0
#define DROPBEAR_SVR_AGENTFWD 0
#define DROPBEAR_RSA 0
#define DROPBEAR_ECDSA 0
#define ED25519_PRIV_FILENAME "/private/var/db/mi6-usb-ssh-ed25519"
''')
    subprocess.run(['make', '-j', str(min(os.cpu_count() or 1, 8)),
                    'PROGRAMS=dropbear'], cwd=build, env=env, check=True)

    relative = SERVER.lstrip('/')
    binary = overlay / relative
    binary.parent.mkdir(parents=True, exist_ok=True)
    binary.write_bytes((build / 'dropbear').read_bytes())
    binary.chmod(0o755)
    license_path = overlay / 'usr/share/doc/mi6-dropbear/LICENSE'
    license_path.parent.mkdir(parents=True)
    license_path.write_bytes((source / 'LICENSE').read_bytes())
    keys = overlay / KEY_DIRECTORY.lstrip('/') / 'authorized_keys'
    keys.parent.mkdir(parents=True)
    keys.write_text(key, encoding='ascii')
    daemon = overlay / 'System/Library/LaunchDaemons' / (SERVICE + '.plist')
    daemon.parent.mkdir(parents=True, exist_ok=True)
    daemon.write_bytes(plistlib.dumps({
        'Label': SERVICE, 'UserName': 'root', 'LimitLoadToSessionType': 'System',
        'ProgramArguments': [SERVER, '-F', '-R', '-p', '127.0.0.1:22',
                             '-P', '/private/var/run/mi6-usb-ssh.pid', '-D', KEY_DIRECTORY],
        'RunAtLoad': True, 'KeepAlive': True, 'ThrottleInterval': 10,
    }))
