"""RecompLauncher manifest helpers for NHL Hitz Pro.

Linux packaging imports ``manifest('linux')`` (see ``build_linux_test_installer.py``).

Windows Level 3 ZIP (Champ handoff):

    python scripts/recomplauncher_manifest.py --version 1.0.9 \\
        [--build native/build-release/Release] [--out native/installer/Output]

writes ``NHLHitzPro-v<version>-Windows-x64.zip`` (player, importer, settings program,
``recomplauncher.json``) and its ``.sha256``. The normal Inno Setup installer is unchanged
and stays the choice for players who do not use the launcher.
"""
import argparse
import hashlib
import json
import sys
import zipfile
from pathlib import Path

# Redump, Microsoft Xbox, "NHL Hitz Pro" USA, serial MW-026 (http://redump.org/disc/54211/).
# The Europe dump (disc 26938, CRC-32 eb3dea0c) is not listed: its default.xbe is unsupported.
DUMPS = [{'name': 'NHL Hitz Pro (USA)', 'size': 7825162240, 'crc32': '5133da30'}]

# Third-party licenses in the Windows ZIP (repository path, name in LICENSES/); Setup installs the same files.
LICENSE_FILES = [
    ('native/installer/licenses/THIRD-PARTY.txt', 'THIRD-PARTY.txt'),
    ('native/installer/licenses/xxHash-LICENSE.txt', 'xxHash-LICENSE.txt'),
    ('native/third_party/SDL3-3.4.20/LICENSE.txt', 'SDL3-LICENSE.txt'),
    ('native/third_party/smaa/LICENSE.txt', 'SMAA-LICENSE.txt'),
    ('tools/xboxrecomp/LICENSE', 'xboxrecomp-LICENSE.txt'),
    ('tools/xboxrecomp/NOTICE', 'xboxrecomp-NOTICE.txt'),
    ('tools/xboxrecomp/LICENSES/LGPL-2.1.txt', 'LGPL-2.1.txt'),
]

DATA_WIN = '{install}/data'  # <install folder>\data: portable, nothing in %LOCALAPPDATA%


def _setting(identifier, label, key, choices, default, help_text=None):
    row = {
        'id': identifier,
        'label': label,
        'choices': [{'label': name, 'set': {key: str(value)}} for name, value in choices],
        'defaults': {key: str(default)},
    }
    if help_text:
        row['help'] = help_text
    return row


def _linux_manifest():
    data = '{install}/data'  # portable: <install folder>/data
    toggle = [('Off', 0), ('On', 1)]
    settings = [
        _setting('scale', 'Render scale', 'display/resolution_scale',
                 [(f'{n}x', n) for n in range(1, 6)], 1),
        _setting('fullscreen', 'Fullscreen', 'display/fullscreen', toggle, 1),
        _setting('aspect', 'Aspect ratio', 'display/aspect',
                 [('Auto (match screen)', 4), ('4:3 (original)', 0), ('16:9', 1), ('16:10', 2), ('21:9', 3)], 4,
                 'Auto picks the shape closest to your screen. Widescreen shows more of the rink at the sides; '
                 'menus and the scoreboard keep their proportions.'),
        _setting('vsync', 'VSync', 'display/vsync', toggle, 1,
                 'On by default: it keeps a fast camera pan smooth. Turn it off to measure frame rates.'),
        _setting('frame-cap', 'Frame cap', 'display/frame_rate',
                 [(f'{n} FPS', n) for n in (30, 60, 120, 144, 240)], 60),
        _setting('smaa', 'SMAA', 'display/smaa', toggle, 0),
        _setting('anisotropy', 'Anisotropic filtering', 'display/anisotropy',
                 [('Off', 1)] + [(f'{n}x', n) for n in (2, 4, 8, 16)], 1),
        _setting('textures', 'Hi-res textures', 'textures/enabled', toggle, 0),
    ]
    settings[-1]['help'] = 'Requires the texture pack and a render scale of 2x or higher.'
    return {
        '$schema': 'https://recomplauncher.com/schema/recomplauncher.json',
        'format': 1,
        'name': 'NHL Hitz Pro',
        'repo': 'dalves408/nhlhitzpro-recomp',
        'game': {
            'kind': 'iso_or_folder',
            'label': 'Your NHL Hitz Pro Xbox USA disc image or extracted game folder',
            'check': {'file': 'default.xbe', 'xdvdfs': 'default.xbe'},
        },
        # the launcher updates the game itself: no update offer of the game's own
        'start': {'program': ['NHLHitzPro.AppImage'], 'args': ['--play', '--no-update-check']},
        'prepare': {
            'program': ['NHLHitzPro.AppImage'],
            'args': ['--prepare', '--game', '{game}'],
            'label': 'Verify and import NHL Hitz Pro game files',
            'timeout': 900,
        },
        'config': [{
            'format': 'ini',
            'file': [{'path': data + '/settings.ini'}],
            'new': {key: value for row in settings for key, value in row['defaults'].items()},
        }],
        'settings': settings,
        'saves': [data + '/SaveData'],
    }


def _windows_manifest():
    toggle = [('Off', 0), ('On', 1)]
    settings = [
        _setting('scale', 'Render scale', 'display/resolution_scale', [(f'{n}x', n) for n in range(1, 6)], 1,
                 '1x is the original 640x480; higher draws the game sharper but needs a faster graphics card.'),
        _setting('fullscreen', 'Fullscreen', 'display/fullscreen', toggle, 1),
        _setting('aspect', 'Aspect ratio', 'display/aspect',
                 [('Auto (match screen)', 4), ('4:3 (original)', 0), ('16:9', 1), ('16:10', 2), ('21:9', 3)], 4,
                 'Auto picks the shape closest to your screen. Widescreen shows more of the rink at the sides; '
                 'menus and the scoreboard keep their proportions.'),
        _setting('stretch', 'Stretch image', 'display/stretch', [('Off (keeps shape)', 0), ('On (fills window)', 1)], 0),
        _setting('vsync', 'VSync', 'display/vsync', toggle, 1,
                 'On by default: it keeps a fast camera pan smooth. Turn it off to measure frame rates.'),
        _setting('frame-rate', 'Frame rate', 'display/frame_rate',
                 [(f'{n} FPS', n) for n in (30, 60, 120, 144, 240)], 60,
                 '60 is the original. Higher rates run the game smoother; the intro movies always play at 60.'),
        _setting('smaa', 'SMAA anti-aliasing', 'display/smaa', toggle, 0,
                 'Smooths jagged edges with SMAA at its Ultra quality preset.'),
        _setting('anisotropy', 'Anisotropic filtering', 'display/anisotropy',
                 [('Off', 1)] + [(f'{n}x', n) for n in (2, 4, 8, 16)], 1),
        _setting('textures', 'Hi-res textures', 'textures/enabled', toggle, 1,
                 'Only has an effect when the separate hi-res texture pack is installed.'),
    ]
    return {
        '$schema': 'https://recomplauncher.com/schema/recomplauncher.json',
        'format': 1,
        'name': 'NHL Hitz Pro',
        'repo': 'dalves408/nhlhitzpro-recomp',
        'game': {
            'kind': 'iso_or_folder',
            'label': (
                'Your NHL Hitz Pro Xbox disc image (USA, serial MW-026) or the folder '
                'with its files (the one that holds default.xbe).'
            ),
            'check': {'file': 'default.xbe', 'xdvdfs': 'default.xbe'},
            'dumps': DUMPS,
        },
        'start': {'program': ['nhl_hitz_pro_recomp.exe'], 'args': ['--no-update-check']},
        'prepare': {
            'program': ['nhl_import.exe'],
            'args': ['--prepare', '{game}', '{install}/game_files'],
            'label': 'Game files from your disc',
            'timeout': 900,
        },
        'config': [{
            'format': 'ini',
            'file': [{'path': DATA_WIN + '/settings.ini'}],
            'new': {key: value for row in settings for key, value in row['defaults'].items()},
        }],
        'settings': settings,
        'saves': [DATA_WIN + '/SaveData'],
        'exit_codes': {
            '2': 'The disc image or folder could not be found.',
            '3': 'That file is not an Xbox disc image.',
            '4': 'That is not the supported version of NHL Hitz Pro (USA).',
            '5': 'The disc image is damaged or incomplete.',
            '6': 'The game files could not be written to the install folder.',
        },
        'looks': {'graphics': 'd3d11', 'lines': 480},
    }


def manifest(platform='windows'):
    """Return the RecompLauncher document for ``linux`` or ``windows``."""
    if platform == 'linux':
        return _linux_manifest()
    if platform in ('windows', 'win32', 'win'):
        return _windows_manifest()
    raise ValueError(f'unsupported platform: {platform!r}')


def main():
    here = Path(__file__).resolve().parent.parent
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--version', required=True, help='release version, e.g. 1.0.9')
    parser.add_argument('--build', type=Path, default=here / 'native' / 'build-release' / 'Release')
    parser.add_argument('--out', type=Path, default=here / 'native' / 'installer' / 'Output')
    parser.add_argument('--json-only', action='store_true', help='print recomplauncher.json and exit')
    args = parser.parse_args()
    text = json.dumps(manifest('windows'), indent=2) + '\n'
    if args.json_only:
        sys.stdout.write(text)
        return
    args.out.mkdir(parents=True, exist_ok=True)
    archive = args.out / f'NHLHitzPro-v{args.version}-Windows-x64.zip'
    with zipfile.ZipFile(archive, 'w', compression=zipfile.ZIP_DEFLATED) as package:
        for name in ('nhl_hitz_pro_recomp.exe', 'nhl_import.exe', 'config.exe', 'SDL3.dll'):
            if name == 'SDL3.dll' and not (args.build / name).exists():
                continue                      # only the 64-bit build has it
            package.write(args.build / name, name)
        # the shader starter list (native/installer/shader_keys.txt, grown by scripts/merge_shader_keys.py from
        # players' logs; not committed): built in the background at start-up
        keys = here / 'native' / 'installer' / 'shader_keys.txt'
        if keys.is_file():
            package.write(keys, 'shader_keys.txt')
        for source, name in LICENSE_FILES:   # the same LICENSES folder as Setup's (native/installer/nhl_hitz_pro.iss)
            package.write(here / source, 'LICENSES/' + name)
        package.writestr('recomplauncher.json', text)
    digest = hashlib.sha256(archive.read_bytes()).hexdigest()
    archive.with_suffix('.zip.sha256').write_text(f'{digest}  {archive.name}\n')
    print(f'RecompLauncher ZIP: {archive}\nSHA-256: {digest}')


if __name__ == '__main__':
    main()
