"""Grows the shader starter list (native/installer/shader_keys.txt) from players' logs.

    python scripts/merge_shader_keys.py <play.log, key list or folder> [...] [--base native/installer/shader_keys.txt] [--out <file>]

At each start the game builds every shader in the shipped shader_keys.txt and in the PC's own list
(data/cache/hitz_prewarm.txt), then writes into its log every shader that PC has built which the
shipped list does not have, one "[SHADER-KEY] HZK1 <key>" line each; a shader built for the first
time during play is logged the same way at once (src/gl_shader_prewarm.inc). Logs sent with reports
therefore carry the player's whole collection. This reads any number of logs, key lists (a shipped
shader_keys.txt or a player's hitz_prewarm.txt) and folders of them, drops duplicates, and writes the
base list followed by the new keys in the order they were first seen. Vertex programs (V) come before
the combiner programs (Q) that use them.

A key is only the register-combiner and vertex-program state the game set: no paths, names or
hardware details. The list ships with the Linux AppImage and the Windows Setup; it is not committed.
"""
import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TAG = '[SHADER-KEY] HZK1 '
HEADER = '# HZK1 NHL Hitz Pro shader keys (scripts/merge_shader_keys.py)'
HEX = re.compile(r'^[0-9a-f]+$')


def valid(key):
    """A well-formed V or Q line in the current format."""
    f = key.split()
    if not f:
        return False
    if f[0] == 'V':
        if len(f) < 5 or not all(x.isdigit() for x in f[1:5]):
            return False
        nslots = int(f[3])
        return len(f) == 5 + 4 * nslots and all(HEX.match(x) for x in f[5:])
    if f[0] == 'Q':
        ref_ok = f[1] == 'c' or re.match(r'^\d+/[0-9a-f]+/\d+$', f[1]) is not None
        return len(f) == 38 and ref_ok and all(HEX.match(x) for x in f[2:])
    return False


def read_any(path):
    """Keys from a log ([SHADER-KEY] lines) or a key list (plain V/Q lines)."""
    keys, bad, old = [], 0, 0
    with open(path, 'r', encoding='utf-8', errors='replace') as f:
        for line in f:
            at = line.find(TAG)
            text = line[at + len(TAG):] if at >= 0 else line
            text = ' '.join(text.split())
            if not text or text.startswith('#'):
                continue
            if at < 0 and text.startswith('P '):
                old += 1                 # pre-HZK1 per-PC line: the game converts these on its next start
                continue
            if at < 0 and not text.startswith(('V ', 'Q ')):
                continue                 # other log lines
            if valid(text):
                keys.append(text)
            else:
                bad += 1
    return keys, bad, old


def expand(paths):
    for p in paths:
        if p.is_dir():
            yield from sorted(x for x in p.rglob('*') if x.suffix.lower() in ('.log', '.txt') and x.is_file())
        else:
            yield p


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('inputs', nargs='+', type=Path, help='game logs, key lists, or folders of them')
    ap.add_argument('--base', type=Path, default=ROOT / 'native' / 'installer' / 'shader_keys.txt',
                    help='the current list (default native/installer/shader_keys.txt); its keys come first')
    ap.add_argument('--out', type=Path, help='where to write (default: the base list)')
    args = ap.parse_args()

    base = read_any(args.base)[0] if args.base.is_file() else []
    seen, merged = set(), []
    for k in base:
        if k not in seen:
            seen.add(k)
            merged.append(k)
    print(f'{args.base}: {len(merged)} keys' if base else f'{args.base}: none yet')

    added = 0
    for path in expand(args.inputs):
        if path.resolve() == args.base.resolve():
            continue
        keys, bad, old = read_any(path)
        new = 0
        for k in keys:
            if k not in seen:
                seen.add(k)
                merged.append(k)
                new += 1
        added += new
        notes = []
        if bad:
            notes.append(f'{bad} damaged lines skipped')
        if old:
            notes.append(f'{old} old-format lines skipped (start the game once to convert them)')
        if keys or notes:
            print(f'{path}: {len(keys)} keys, {new} new' + (f' ({"; ".join(notes)})' if notes else ''))

    if not merged:
        sys.exit('no keys found')
    vs = [k for k in merged if k.startswith('V ')]
    qs = [k for k in merged if k.startswith('Q ')]
    out = args.out or args.base
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(HEADER + '\n' + ''.join(k + '\n' for k in vs + qs), encoding='utf-8', newline='\n')
    print(f'{out}: {len(merged)} keys ({len(vs)} vertex, {len(qs)} combiner; {added} new)')


if __name__ == '__main__':
    main()
