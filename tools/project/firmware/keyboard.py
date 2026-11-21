"""Provide native keyboard resources for the Sagit phone idiom."""
import hashlib
from pathlib import Path
import plistlib


BUNDLE = Path('System/Library/PreferenceBundles/KeyboardSettings.bundle')
LAYOUT_BUNDLE = Path('System/Library/PrivateFrameworks/TextInputUI.framework')
TABLET_LAYOUT = LAYOUT_BUNDLE / 'KBLayouts_iPad.dat'
PHONE_LAYOUT = LAYOUT_BUNDLE / 'KBLayouts_iPhone.dat'
TABLET_LAYOUT_HASH = '738bf9d1493b7a29f5be2d5f6581357956ea0064cf8bdf85592e2b6bb62525d9'
TABLES = {
    'Keyboard.loctable': '11296d9617f0228567542ae4b8ea6dfd11043f24b3926a5a17cb8fe81e57450c',
    'Preferences_hwr.loctable': 'f9784e2e657f2c1d6b27b415e0ab6b5b5cf888b6839303de87610265fb5ba468',
}


def checked_resource(source: Path, relative: Path, expected_hash: str) -> bytes:
    original = (source / relative).read_bytes()
    if hashlib.sha256(original).hexdigest() != expected_hash:
        raise ValueError(f'unsupported keyboard resource: {relative}')
    return original


def prepare(source: Path, overlay: Path) -> None:
    # TextInputUI selects a filename by device class. This restore's iPad
    # archive already indexes iPhone portrait and landscape QWERTY layouts.
    resources = {PHONE_LAYOUT: checked_resource(source, TABLET_LAYOUT, TABLET_LAYOUT_HASH)}
    for name, expected_hash in TABLES.items():
        relative = BUNDLE / name
        original = checked_resource(source, relative, expected_hash)
        table = plistlib.loads(original)
        # The iPad restore ships these translations under the tablet idiom.
        # Fill the unqualified locale so CFBundle can resolve it on Sagit.
        for locale, strings in list(table.items()):
            if locale.endswith('~ipad'):
                base_locale = locale.removesuffix('~ipad')
                table[base_locale] = {**strings, **table.get(base_locale, {})}
        resources[relative] = plistlib.dumps(table, fmt=plistlib.FMT_BINARY)

    for relative, data in resources.items():
        destination = overlay / relative
        destination.parent.mkdir(parents=True, exist_ok=True)
        destination.write_bytes(data)
