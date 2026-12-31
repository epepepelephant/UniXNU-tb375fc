#!/usr/bin/env python3
"""Exam-week anti-cross-flash gate: does this data.dbr belong to this boot_a image?

Every boot_a image carries a Data seed (a run-specific data.dbr blob) inside its
UEPL payload.  Flashing an image without initializing Data with the SAME run's
data.dbr leaves a unit that cannot mount Data (the seed identities of different
kernel generations do not interoperate; see docs/ready-to-flash-kit.md matrix).

This tool decodes the image payload (gzip or LZ4 legacy stream -> UEPL v3 ->
LZMA FAT), locates the candidate data.dbr inside it byte-for-byte, reports the
seed family UUID on both sides and prints a PAIRABLE / NOT PAIRABLE verdict.

usage:
  python3 scripts/pair-check.py --image <boot_a.img> --data-dbr <data.dbr> [--summary PATH]

exit codes:  0 = PAIRABLE   (candidate is byte-identical to the blob in this image)
             1 = NOT PAIRABLE (reasons printed; never flash this combination)
             2 = could not decode / bad input
"""

import argparse
import hashlib
import importlib.util
import json
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
_spec = importlib.util.spec_from_file_location('verify_boot_a', HERE / 'verify-boot-a.py')
vba = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(vba)

SHA = hashlib.sha256


def load_summary(image, explicit):
    candidates = []
    if explicit:
        candidates.append(Path(explicit))
    p = Path(image)
    if str(p).endswith('.img'):
        candidates.append(Path(str(p)[:-4] + '.summary.json'))
    candidates.append(Path(str(p) + '.summary.json'))
    for c in candidates:
        if c.exists():
            try:
                return json.loads(c.read_text()), c
            except json.JSONDecodeError:
                pass
    return None, None


def main(argv=None):
    ap = argparse.ArgumentParser(
        description='Check that a candidate data.dbr is the same-run Data seed of a boot_a image.')
    ap.add_argument('--image', required=True, help='boot_a partition image (64 MiB)')
    ap.add_argument('--data-dbr', required=True, help='candidate runtime/data.dbr from a CI run')
    ap.add_argument('--summary', help='sidecar summary.json (default: <image>.summary.json)')
    ap.add_argument('--json', dest='json_out', help='also write the report as JSON')
    opts = ap.parse_args(argv)

    report = {}
    img_path, dbr_path = Path(opts.image), Path(opts.data_dbr)
    if not img_path.exists() or not dbr_path.exists():
        print(f'FAIL: missing input (image={img_path.exists()} data.dbr={dbr_path.exists()})')
        return 2

    cand = dbr_path.read_bytes()
    cand_sha = SHA(cand).hexdigest()
    print(f'image    : {img_path.name}')
    print(f'data.dbr : {dbr_path}  ({len(cand)} B, sha256 {cand_sha})')
    if cand[:8] != b'DBRDISK1':
        print(f'warning  : candidate does not start with DBRDISK1 magic ({cand[:8]!r}); '
              f'continuing anyway')
    cand_uuids = vba.extract_seed_uuids(cand)
    print(f'candidate seed UUID (newfs_apfs records): {cand_uuids or "none located"}')
    report['candidate'] = dict(path=str(dbr_path), size=len(cand), sha256=cand_sha,
                               seed_uuids=cand_uuids)

    try:
        data = img_path.read_bytes()
        hdr = vba.parse_boot_v4(data)
        _kind, _stream, fat = vba.payload_from_image(data, hdr)
    except (ValueError, OSError) as e:
        print(f'FAIL: cannot decode image payload: {e}')
        report['error'] = str(e)
        if opts.json_out:
            Path(opts.json_out).write_text(json.dumps(report, indent=1))
        return 2

    summary, sum_path = load_summary(img_path, opts.summary)
    sum_uuid = summary.get('data_volume_uuid') if summary else None
    img_uuids = vba.extract_seed_uuids(fat)
    print(f'image summary sidecar: {sum_path.name if sum_path else "none"}'
          + (f'  data_volume_uuid {sum_uuid}' if sum_uuid else ''))
    print(f'image payload seed UUID (newfs_apfs records): {img_uuids or "none located"}')

    pos, exact = vba.find_blob(fat, cand)
    print('candidate located in payload: '
          + (f'offset {pos}, byte-identical={exact}' if pos >= 0 else 'NOT FOUND'))

    reasons = []
    verdict = 'PAIRABLE'
    if pos < 0:
        verdict = 'NOT PAIRABLE'
        reasons.append('candidate data.dbr is not contained in this image payload '
                       '(different run / different kernel generation)')
    elif not exact:
        verdict = 'NOT PAIRABLE'
        reasons.append(f'anchor found at offset {pos} but the full {len(cand)} B region '
                       f'differs (same family, different run, or corrupted candidate)')
    img_seed = sum_uuid or (img_uuids[0] if img_uuids else None)
    cand_seed = cand_uuids[0] if cand_uuids else None
    if img_seed and cand_seed and img_seed != cand_seed:
        verdict = 'NOT PAIRABLE'
        reasons.append(f'seed identity mismatch: image {img_seed} vs candidate {cand_seed}')
    if verdict == 'PAIRABLE':
        reasons.append(f'candidate is byte-identical to the Data seed embedded in this image '
                       f'(payload offset {pos}, {len(cand)} B, sha256 {cand_sha[:16]}...)')
        if img_seed and cand_seed:
            reasons.append(f'seed identity agrees: {img_seed}')

    print(f'\nVERDICT: {verdict}')
    for r in reasons:
        print(f'  - {r}')
    if verdict == 'PAIRABLE':
        print('OK: init Data for this unit from THIS data.dbr; never mix with other runs.')
    else:
        print('DO NOT FLASH this image with this data.dbr. Use the data.dbr of the same '
              'CI run as the image (see docs/ready-to-flash-kit.md matrix).')
    report.update(dict(image=str(img_path), image_seed_uuid=img_seed,
                       image_payload_seed_uuids=img_uuids,
                       candidate_offset_in_payload=pos, candidate_byte_identical=exact,
                       verdict=verdict, reasons=reasons))
    if opts.json_out:
        Path(opts.json_out).write_text(json.dumps(report, indent=1))
    return 0 if verdict == 'PAIRABLE' else 1


if __name__ == '__main__':
    sys.exit(main())
