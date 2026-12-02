"""Tell Decomp Buddy a new release is out (https://decompbuddy.com/developers).

Decomp Buddy re-reads listed projects once a day; this asks for a check now. Run it once, after the
GitHub release (and its assets) are published:

    python scripts/decompbuddy_ping.py            # sends the request
    python scripts/decompbuddy_ping.py --dry-run  # only prints what it would send

Only the project link is sent. Decomp Buddy accepts one check per project every ten minutes and
ignores extra requests. A failure here never matters for the release itself: the daily check still
picks the release up.
"""
import argparse
import sys
import urllib.parse
import urllib.request

PING_URL = 'https://tanookistudios.com/api/decomp-ping'   # as given on decompbuddy.com/developers
REPO_URL = 'https://github.com/dalves408/nhlhitzpro-recomp'


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--dry-run', action='store_true', help='print the request without sending it')
    args = parser.parse_args()
    body = urllib.parse.urlencode({'repo': REPO_URL}).encode()
    if args.dry_run:
        print(f'POST {PING_URL}\n{body.decode()}')
        return 0
    try:
        with urllib.request.urlopen(urllib.request.Request(PING_URL, data=body, method='POST'), timeout=30) as reply:
            print(f'Decomp Buddy: {reply.status} {reply.reason}')
    except Exception as error:   # never fatal: the daily check covers it
        print(f'Decomp Buddy ping failed ({error}); the daily check will pick the release up.', file=sys.stderr)
    return 0


if __name__ == '__main__':
    sys.exit(main())
