#!/usr/bin/env python3
"""Warm the userdata IPSW cache one disk image at a time and drop each AEA archive.

`unixnu build userdata` resolves every window (OS, SystemOS, App) up front:
each AEA member is extracted to out/ipsw/<build>/, decrypted beside it, and the
encrypted archive is kept while the next window is processed.  For macOS 27.3
that leaves both archives (10.6 GiB + 2.3 GiB) and both plain disk images
(13.5 GiB + 2.7 GiB) on disk while the 16.27 GiB SHNGROOT raw image is written,
about 44 GiB in total; GitHub's hosted macOS runner ran out of space there
(OSError: [Errno 28] No space left on device).

This helper uses the pinned upstream `unixnu.ipsw` functions to do the same
extraction and decryption in the same cache layout, but deletes each .aea
archive immediately after its plain image has been verified and recorded.  The
tiny .aea.json/.dmg.json records stay, so `unixnu build userdata` later finds
the verified plain images in disk_image() without decrypting again.  Peak disk
use drops by the 13 GiB of encrypted archives.
"""
import argparse
import shutil
import sys
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--unixnu', required=True, type=Path, help='UniXNU checkout root')
    parser.add_argument('--device', required=True, type=Path, help='device repository')
    parser.add_argument('--os', required=True, help='OS profile for the unixnu context')
    args = parser.parse_args()

    sys.path.insert(0, str(args.unixnu / 'scripts'))
    from unixnu.cli import parser as cli_parser
    from unixnu.config import Context
    from unixnu import ipsw
    from unixnu.util import Error, log

    ctx = Context(cli_parser().parse_args(['status', '-D', str(args.device), '--os', args.os]))
    spec = ctx.board.get('userdata')
    if not spec:
        raise SystemExit('board.toml has no [userdata]')
    source = ipsw.Ipsw(ctx)

    def free_gib():
        root = ctx.out_root if ctx.out_root.exists() else Path.cwd()
        return shutil.disk_usage(root).free / 2**30

    log(f'userdata prefetch: {free_gib():.1f} GiB free before extraction')
    for window in spec.get('windows', []):
        component = window['component']
        try:
            name = source.member(component)
        except Error:
            if not window.get('optional'):
                raise
            log(f'userdata prefetch: {window["name"]} skipped, {component} is not in this IPSW')
            continue
        if name.endswith('.aea'):
            archive = source.extract(component)
            plain = ipsw.decrypt_aea(archive)
            if not plain.is_file():
                raise SystemExit(f'{plain} missing after AEA decryption')
            archive.unlink(missing_ok=True)
            log(f'userdata prefetch: {window["name"]} decrypted to {plain.name}; '
                f'removed {archive.name}; {free_gib():.1f} GiB free')
        else:
            path = source.extract(component)
            log(f'userdata prefetch: {window["name"]} extracted to {path.name}; {free_gib():.1f} GiB free')


if __name__ == '__main__':
    main()
