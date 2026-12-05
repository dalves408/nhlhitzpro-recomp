"""The AppImage's update helper. The game runs it in the background (src/nhl_update_linux.c) and shows the
result in its own menu, so nothing opens outside the game (Steam Big Picture and other full-screen launchers stay
in it).

  updater.py check            once a day: prints "offer <new version> <this version>" when a newer AppImage is out
  updater.py download <ver>   downloads it beside the running AppImage: "progress <done> <total>" lines, then "ready"
  updater.py install <pid>    puts it in place of the running AppImage and starts the game again once <pid> has ended
  updater.py skip <ver>       never offers <ver> again

Only for an AppImage that the user can replace (Setup's copy in the game folder; not one under RecompLauncher,
which updates the game itself, nor a packaged one in /opt or /usr): appimage.py decides and sets HITZ_UPDATE_IMAGE.
Errors are printed as "error <message>". settings.ini [update]: check (0 turns it off), last_check, skip.
For tests: NHL_UPDATE_AS_VERSION=1.1.2 acts as that version; delete last_check to check again at once.
"""
import hashlib
import json
import os
from pathlib import Path
import re
import signal
import ssl
import subprocess
import sys
import time
import urllib.request

REPO = 'dalves408/nhlhitzpro-recomp'
API = f'https://api.github.com/repos/{REPO}/releases/latest'
DOWNLOADS = f'https://github.com/{REPO}/releases/download/'
CHECK_EVERY = 20 * 60 * 60
ROOT = Path(__file__).resolve().parent
# Where distributions keep their certificate bundle, for an OpenSSL that looks elsewhere
CA_FILES = ('/etc/ssl/certs/ca-certificates.crt', '/etc/pki/tls/certs/ca-bundle.crt',
            '/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem', '/etc/ssl/ca-bundle.pem', '/etc/ssl/cert.pem')


def say(*words):
    print(*words, flush=True)


def image():
    return Path(os.environ['HITZ_UPDATE_IMAGE'])


def part_file():
    return image().parent / ('.' + image().name + '.update')


# ---- settings.ini, edited line by line so the rest of the file stays as it is ------------------------------------
def settings_path():
    return Path(os.environ.get('NHLHITZPRO_DATA', '.')) / 'settings.ini'


def setting(key, default=''):
    section = None
    try:
        lines = settings_path().read_text(errors='replace').splitlines()
    except OSError:
        return default
    for line in lines:
        s = line.strip()
        if s.startswith('['):
            section = s.strip('[]').strip().lower()
        elif section == 'update' and '=' in s and s.split('=', 1)[0].strip() == key:
            return s.split('=', 1)[1].strip()
    return default


def set_setting(key, value):
    path = settings_path()
    try:
        lines = path.read_text(errors='replace').splitlines()
    except OSError:
        lines = []
    section, end, done = None, None, False
    for i, line in enumerate(lines):
        s = line.strip()
        if s.startswith('['):
            section = s.strip('[]').strip().lower()
            if section == 'update' and end is None:
                end = i + 1
        elif section == 'update':
            if not done and '=' in s and s.split('=', 1)[0].strip() == key:
                lines[i] = f'{key}={value}'
                done = True
            if s:
                end = i + 1
    if not done:
        if end is None:
            lines += (['', '[update]'] if lines and lines[-1].strip() else ['[update]']) + [f'{key}={value}']
        else:
            lines.insert(end, f'{key}={value}')
    path.parent.mkdir(parents=True, exist_ok=True)
    temp = path.with_name(path.name + '.tmp')
    temp.write_text('\n'.join(lines) + '\n')
    os.replace(temp, path)


# ---- GitHub ------------------------------------------------------------------------------------------------------
def tls():
    context = ssl.create_default_context()
    if not context.get_ca_certs():
        for name in CA_FILES:
            if os.path.isfile(name):
                context.load_verify_locations(cafile=name)
                break
    return context


def own_version():
    if os.environ.get('NHL_UPDATE_AS_VERSION'):
        return os.environ['NHL_UPDATE_AS_VERSION']
    for path in (ROOT / 'player/version.txt', ROOT / 'version.txt'):
        if path.is_file():
            return path.read_text().strip().removesuffix('-linux')
    return ''


def numbers(version):
    return tuple(int(n) for n in re.findall(r'\d+', version.split('-')[0]))


def latest():
    """(version, url, sha256, size) of the latest release's AppImage."""
    request = urllib.request.Request(API, headers={'Accept': 'application/vnd.github+json',
                                                   'User-Agent': 'NHLHitzPro-Updater'})
    with urllib.request.urlopen(request, timeout=2.5, context=tls()) as response:
        release = json.load(response)
    tag = release.get('tag_name', '')
    if not tag.startswith('v'):
        raise ValueError('no version')
    version = tag[1:]
    name = f'NHLHitzPro-{version}-x86_64.AppImage'
    for asset in release.get('assets', []):
        if asset.get('name') == name:
            url, digest = asset.get('browser_download_url', ''), asset.get('digest') or ''
            if not url.startswith(DOWNLOADS) or not re.fullmatch(r'sha256:[0-9a-f]{64}', digest):
                raise ValueError('unexpected asset')
            return version, url, digest[7:], int(asset.get('size') or 0)
    raise ValueError('no AppImage in the release')


# ---- the commands ------------------------------------------------------------------------------------------------
def check():
    if setting('check', '1') == '0':
        return
    now = int(time.time())
    try:
        last = int(setting('last_check', '0'))
    except ValueError:
        last = 0
    if 0 < last <= now and now - last < CHECK_EVERY:
        return
    set_setting('last_check', now)             # also when offline: once a day
    have = own_version()
    try:
        version = latest()[0]
    except Exception:                           # offline, rate-limited, anything: nothing to show
        return
    if have and numbers(version) > numbers(have) and setting('skip') != version:
        say('offer', version, have)


def download(version):
    found, url, sha256, size = latest()
    if found != version:
        raise ValueError('The release changed. Try again tomorrow.')
    part = part_file()
    stop = []
    signal.signal(signal.SIGTERM, lambda *_: stop.append(1))
    request = urllib.request.Request(url, headers={'User-Agent': 'NHLHitzPro-Updater'})
    digest, done = hashlib.sha256(), 0
    try:
        with urllib.request.urlopen(request, timeout=20, context=tls()) as response, part.open('wb') as out:
            size = int(response.headers.get('Content-Length') or size)
            say('progress', 0, size)
            while not stop:
                block = response.read(1 << 16)
                if not block:
                    break
                out.write(block)
                digest.update(block)
                done += len(block)
                say('progress', done, size)
        if stop:
            part.unlink(missing_ok=True)
            return
        if digest.hexdigest() != sha256:
            part.unlink(missing_ok=True)
            raise ValueError('The download did not match the release, so it was not used.')
        part.chmod(0o755)
    except OSError as exc:
        part.unlink(missing_ok=True)
        raise ValueError('The download stopped. Check the internet connection.') from exc
    say('ready')


def host_env():
    """The caller's environment without this AppImage's Python, Tk and AppImage variables (as appimage.clean_env)."""
    env = dict(os.environ)
    for name in ('PYTHONHOME', 'PYTHONNOUSERSITE', 'PYTHONDONTWRITEBYTECODE', 'TCL_LIBRARY', 'TK_LIBRARY',
                 'APPIMAGE', 'APPDIR', 'ARGV0', 'OWD', 'NHLHITZPRO_DATA', 'HITZ_SETUP_DIR', 'HITZ_GAME_ROOT',
                 'HITZ_UPDATE_IMAGE', 'HITZ_UPDATE_PY', 'HITZ_UPDATE_SCRIPT', 'NHL_UPDATE_AS_VERSION'):
        env.pop(name, None)
    original = env.pop('HITZ_ORIG_LD_LIBRARY_PATH', None)
    if original:
        env['LD_LIBRARY_PATH'] = original
    else:
        env.pop('LD_LIBRARY_PATH', None)
    env['PATH'] = os.pathsep.join(p for p in env.get('PATH', '').split(os.pathsep) if p and not p.startswith(str(ROOT)))
    if not Path('/dev/fuse').exists():
        env['APPIMAGE_EXTRACT_AND_RUN'] = '1'
    return env


def install(pid):
    part = part_file()
    if not part.is_file():
        raise ValueError('The download is missing.')
    os.replace(part, image())                   # the running copy stays readable until the game has closed
    game_root = os.environ.get('HITZ_GAME_ROOT') or str(image().parent)
    # A shell from the system (not from this AppImage, which goes away with the game) waits for the game to end
    # and starts the new AppImage.
    script = 'while kill -0 "$1" 2>/dev/null; do sleep 0.2; done; exec "$2" --play --data-dir "$3"'
    subprocess.Popen(['/bin/sh', '-c', script, 'sh', str(pid), str(image()), game_root], env=host_env(),
                     cwd=game_root, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                     start_new_session=True)
    say('ok')


def main():
    command = sys.argv[1] if len(sys.argv) > 1 else ''
    try:
        if command == 'check':
            check()
        elif command == 'download' and len(sys.argv) == 3:
            download(sys.argv[2])
        elif command == 'install' and len(sys.argv) == 3:
            install(int(sys.argv[2]))
        elif command == 'skip' and len(sys.argv) == 3:
            set_setting('skip', sys.argv[2])
        else:
            raise ValueError('usage: updater.py check | download <version> | install <pid> | skip <version>')
    except Exception as exc:
        say('error', ' '.join(str(exc).split()) or type(exc).__name__)
        sys.exit(1)


if __name__ == '__main__':
    main()
