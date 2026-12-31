#!/usr/bin/env python3
"""Standalone second-opinion gate for UniXNU-TB375FC boot_a images.

Re-implements every structural check on a finalized 64 MiB boot_a partition
image from the public format specs (LZ4 legacy stream, Android boot image v4,
AVBf footer, AVB0 vbmeta + RSA-2048 verify, Stage 0 S0META01 metadata, UEPL v3
container, FAT32 payload).  It deliberately shares no code with the producers
(scripts/build-stage0-boot-a.sh, ci/finalize-boot-a.py, ci/inspect_img.py):
this tool is the independent re-derivation, the producer self-checks stay the
first line of defense.  Run this before a new image enters the kit matrix.

usage:
  python3 scripts/verify-boot-a.py --image /path/unixnu-boot_a-<tag>.img [--deep]
      [--summary PATH] [--expect-sha256 HEX] [--kind auto|main|menu]
      [--flags N] [--timeout-ms N] [--stock-boot PATH] [--expect-pk-sha HEX]
      [--family-main PATH] [--json OUT.json]

Expectations are never hardcoded per image: they come from CLI options and
from the sidecar ``<image>.summary.json`` written by the finalize step (same
basename with ``.img`` replaced by ``.summary.json``).  Only device-level
design constants (DRAM base, framebuffer geometry, UEPL v3 layout, ...) are
built in; each one is overridable where it makes sense.

exit codes:  0 = every check PASS
             1 = a structural (base) check FAILed -- do not flash
             2 = base OK but a --deep check FAILed -- do not flash
"""

import argparse
import hashlib
import json
import lzma
import re
import struct
import sys
import zlib
from pathlib import Path

# ----------------------------------------------------------- design constants
PARTITION = 64 * 1024 * 1024          # boot_a partition size
VBMETA_SIZE = 1664                    # stock 091 vbmeta blob length
STOCK_VBMETA_OFF = 0xFBF000           # descriptor image_size / stock layout
SHIM_SIZE = 0x150                     # boot shim (ARM64 header) length
FD_SIZE = 8 * 1024 * 1024             # embedded UEFI FD length
STAGE0_SLOT = 0x10000                 # Stage 0 slot length in the menu stream
STAGE0_META_OFF = 0x400               # S0META01 block offset inside the slot
STAGE0_META_SIZE = 128
DRAM_BASE = 0x40000000                # stream load address
STREAM_LIMIT = 0x07B00000             # STAGE_ADDR 0x47B00000 - DRAM_BASE
FDT_HINT = 0x47C80000                 # stage0 design value
UEPL_SIZE = 256 * 1024 * 1024         # payload volume size (UEPL `size`)
UEPL_DEST = 0xC0000000                # UEPL load address
ANDROID_IMAGE_CAP = 0x2250000         # stage0 android_image_size reserve
FB_BASE, FB_W, FB_H, FB_STRIDE = 0xFC16F000, 2944, 1840, 11776
DEFAULT_TIMEOUT_MS = 5000
SLOT_TAIL_SANITY = 0x8000             # no stage0 blob byte may land beyond this
STAGE0_BLOB_MAX = SLOT_TAIL_SANITY
LZ4_LEGACY_MAGIC = b'\x02\x21\x4C\x18'  # u32 LE 0x184C2102
GZIP_MAGIC = b'\x1f\x8b'
DIGEST_INFO_SHA256 = bytes.fromhex('3031300d060960864801650304020105000420')
FLAG_NAMES = {1: 'SKIP_MENU', 2: 'SKIP_SETUP', 4: 'NO_DRAW'}


def sha(b):
    return hashlib.sha256(b).hexdigest()


def crc32(b):
    return zlib.crc32(b) & 0xFFFFFFFF


def align_up(v, a):
    return (v + a - 1) // a * a


def fmt_uuid(b16):
    h = b16.hex().upper()
    return f'{h[0:8]}-{h[8:12]}-{h[12:16]}-{h[16:20]}-{h[20:32]}'


# ---------------------------------------------------------------- LZ4 legacy
def _lz4_block_decode(src, out):
    i, n, begin = 0, len(src), len(out)
    while i < n:
        token = src[i]
        i += 1
        lit = token >> 4
        if lit == 15:
            while True:
                if i >= n:
                    raise ValueError('literal length run past end')
                b = src[i]
                i += 1
                lit += b
                if b != 255:
                    break
        if lit:
            if i + lit > n:
                raise ValueError('literals past end')
            out += src[i:i + lit]
            i += lit
        if i >= n:
            break
        if i + 2 > n:
            raise ValueError('match offset truncated')
        off = src[i] | (src[i + 1] << 8)
        i += 2
        if off == 0:
            raise ValueError('zero match offset')
        ml = (token & 15) + 4
        if (token & 15) == 15:
            while True:
                if i >= n:
                    raise ValueError('match length run past end')
                b = src[i]
                i += 1
                ml += b
                if b != 255:
                    break
        start = len(out) - off
        if start < 0:
            raise ValueError('match offset before start of output')
        if off >= ml:
            out += out[start:start + ml]
        else:
            seg = bytes(out[start:])
            while ml > 0:
                take = min(len(seg), ml)
                out += seg[:take]
                ml -= take
                seg = bytes(out[start:])
    return len(out) - begin


def lz4_legacy_decode(data):
    """Decode an LZ4 legacy frame (magic 0x184C2102, u32-LE size-prefixed blocks)."""
    if data[:4] != LZ4_LEGACY_MAGIC:
        raise ValueError(f'not an LZ4 legacy stream ({data[:4].hex()})')
    out = bytearray()
    blocks = []
    i = 4
    while i < len(data):
        if i + 4 > len(data):
            raise ValueError(f'{len(data) - i} trailing bytes after last block size')
        (bs,) = struct.unpack_from('<I', data, i)
        i += 4
        if bs == 0 or i + bs > len(data):
            raise ValueError(f'bad block size {bs} at offset {i}')
        grown = _lz4_block_decode(data[i:i + bs], out)
        blocks.append(dict(off=i, comp=bs, raw=grown))
        i += bs
    return bytes(out), blocks


# ------------------------------------------------------------ boot image v4
def parse_boot_v4(d):
    if d[:8] != b'ANDROID!':
        raise ValueError('no ANDROID! magic')
    ks, rs, osver, hs = struct.unpack_from('<4I', d, 8)
    ver = struct.unpack_from('<I', d, 40)[0]
    sig = struct.unpack_from('<I', d, 1580)[0] if len(d) >= 1584 else None
    return dict(kernel_size=ks, ramdisk_size=rs, os_version=osver, header_size=hs,
                header_version=ver, signature_size=sig)


# ------------------------------------------------------------- AVBf footer
def parse_avbf(tail):
    if tail[:4] != b'AVBf':
        raise ValueError(f'footer magic {tail[:4]!r}')
    maj, mnr = struct.unpack_from('>II', tail, 4)
    orig, voff, vsz = struct.unpack_from('>QQQ', tail, 12)
    return dict(version=f'{maj}.{mnr}', original_image_size=orig, vbmeta_offset=voff,
                vbmeta_size=vsz, reserved_zero=tail[36:] == b'\0' * 28)


# -------------------------------------------------------------- AVB0 vbmeta
def parse_avb0(blob):
    if blob[:4] != b'AVB0':
        raise ValueError('no AVB0 magic')
    maj, mnr = struct.unpack_from('>II', blob, 4)
    auth, aux, alg = struct.unpack_from('>QQI', blob, 12)
    (hash_off, hash_size, sig_off, sig_size, pk_off, pk_size,
     pkm_off, pkm_size, d_off, d_size) = struct.unpack_from('>10Q', blob, 32)
    ab = blob[256:256 + auth]
    axb = blob[256 + auth:256 + auth + aux]
    out = dict(version=f'{maj}.{mnr}', auth_size=auth, aux_size=aux, algorithm=alg,
               blob_len=256 + auth + aux, aux=axb,
               header_hash=ab[hash_off:hash_off + hash_size],
               sig=ab[sig_off:sig_off + sig_size], pk=axb[pk_off:pk_off + pk_size],
               desc=axb[d_off:d_off + d_size],
               hash_ok=hashlib.sha256(blob[:256] + axb).digest()
               == ab[hash_off:hash_off + hash_size])
    descs = []
    i = 0
    while i + 16 <= len(out['desc']):
        tag, num = struct.unpack_from('>QQ', out['desc'], i)
        body = out['desc'][i + 16:i + 16 + num]
        if tag == 2:  # AVB hash descriptor
            image_size = struct.unpack_from('>Q', body, 0)[0]
            algorithm = body[8:40].rstrip(b'\0').decode()
            nlen, slen, dlen, flags = struct.unpack_from('>4I', body, 40)
            data = body[116:116 + nlen + slen + dlen]
            descs.append(dict(image_size=image_size, algorithm=algorithm, flags=flags,
                              partition=data[:nlen].decode(errors='replace'),
                              salt=data[nlen:nlen + slen], digest=data[nlen + slen:]))
        i += 16 + num
    out['hash_descriptors'] = descs
    out['pk_sha256'] = sha(out['pk'])
    return out


def avb_rsa2048_verify(vb):
    """Pure-python PKCS#1 v1.5 / RSA-2048 (e=65537) verify over header+aux."""
    if vb['algorithm'] != 1 or len(vb['pk']) != 520 or len(vb['sig']) != 256:
        return 'skipped (alg/size)'
    bits = struct.unpack_from('>I', vb['pk'], 0)[0]
    if bits != 2048:
        return f'skipped (key bits {bits})'
    n = int.from_bytes(vb['pk'][8:8 + 256], 'big')
    s = int.from_bytes(vb['sig'], 'big')
    if not (1 < s < n):
        return 'FAIL (signature out of range)'
    m = pow(s, 65537, n).to_bytes(256, 'big')
    hh = hashlib.sha256(vb['header_blob'][:256] + vb['aux']).digest()
    em = (b'\x00\x01' + b'\xff' * (256 - 3 - len(DIGEST_INFO_SHA256) - 32) + b'\x00'
          + DIGEST_INFO_SHA256 + hh)
    return 'PASS' if m == em else 'FAIL (EM mismatch)'


def parse_avb0_full(blob):
    vb = parse_avb0(blob)
    vb['header_blob'] = blob
    return vb


# ------------------------------------------------------ Stage 0 S0META01 meta
def parse_stage0_meta(slot):
    meta = slot[STAGE0_META_OFF:STAGE0_META_OFF + STAGE0_META_SIZE]
    stored_crc = struct.unpack_from('<I', meta, 12)[0]
    calc_crc = crc32(meta[16:])
    (load_base, shim_entry, shim_payload, android_addr, android_size, android_image_size,
     android_entry_off) = struct.unpack_from('<6QI', meta, 16)
    flags = struct.unpack_from('<I', meta, 68)[0]
    fb_base = struct.unpack_from('<Q', meta, 72)[0]
    fb_w, fb_h, fb_stride, timeout = struct.unpack_from('<4I', meta, 80)
    fdt_hint = struct.unpack_from('<Q', meta, 96)[0]
    return dict(magic=meta[0:8], version=struct.unpack_from('<I', meta, 8)[0],
                crc=stored_crc, crc_ok=stored_crc == calc_crc, crc_calc=calc_crc,
                load_base=load_base, shim_entry=shim_entry, shim_payload=shim_payload,
                android_addr=android_addr, android_size=android_size,
                android_image_size=android_image_size, android_entry_off=android_entry_off,
                flags=flags, fb_base=fb_base, fb_w=fb_w, fb_h=fb_h, fb_stride=fb_stride,
                timeout_ms=timeout, fdt_hint=fdt_hint,
                pad_zero=meta[104:] == b'\0' * 24)


def branch_target(code0, pc):
    """Absolute target of an ARM64 `B` (opcode 000101) at pc, else None."""
    if (code0 >> 26) != 0x05:
        return None
    imm = code0 & 0x03FFFFFF
    if imm & 0x02000000:
        imm -= 1 << 26
    return pc + (imm << 2)


def decode_flags(flags):
    names = [n for bit, n in FLAG_NAMES.items() if flags & bit]
    return ('full menu' if not names else '+'.join(names)) + f' (raw {flags:#x})'


# ----------------------------------------------------------- UEPL container
def parse_uepl(c):
    magic, flags, size, dest = struct.unpack_from('<IIQQ', c, 0)
    fat_sha = c[24:56]
    fat_crc, data_off = struct.unpack_from('<II', c, 56)
    comp_size = struct.unpack_from('<Q', c, 64)[0]
    comp_crc = struct.unpack_from('<I', c, 72)[0]
    rsv = struct.unpack_from('<I', c, 76)[0]
    clen = data_off + align_up(comp_size, 4096)
    return dict(magic=magic, magic_ok=magic == 0x4C504555, flags=flags, size=size, dest=dest,
                fat_sha=fat_sha.hex(), fat_crc=fat_crc, data_off=data_off,
                comp_size=comp_size, comp_crc=comp_crc, rsv=rsv, container_len=clen)


def uepl_decode_fat(c):
    hdr = parse_uepl(c)
    stream = c[hdr['data_off']:hdr['data_off'] + hdr['comp_size']]
    if crc32(stream) != hdr['comp_crc']:
        raise ValueError('UEPL compressed stream CRC mismatch')
    fat = lzma.decompress(stream, format=lzma.FORMAT_ALONE)
    if len(fat) != hdr['size']:
        raise ValueError(f'FAT size {len(fat)} != UEPL header {hdr["size"]}')
    if sha(fat) != hdr['fat_sha'] or crc32(fat) != hdr['fat_crc']:
        raise ValueError('UEPL FAT sha256/crc32 mismatch')
    return fat, hdr


# --------------------------------------------------------- FAT32 (read-only)
def fat32_open(data):
    bps = struct.unpack_from('<H', data, 11)[0]
    spc = data[13]
    reserved = struct.unpack_from('<H', data, 14)[0]
    nfats = data[16]
    fat_size = struct.unpack_from('<H', data, 19)[0] or struct.unpack_from('<I', data, 36)[0]
    root_clus = struct.unpack_from('<I', data, 44)[0]
    fat = data[reserved * bps: (reserved + nfats * fat_size) * bps]
    data_off = (reserved + nfats * fat_size) * bps
    cs = spc * bps

    def read_chain(c, limit=None):
        buf = bytearray()
        while 2 <= c < 0x0FFFFFF8:
            buf += data[data_off + c * cs: data_off + (c + 1) * cs]
            c = struct.unpack_from('<I', fat, c * 4)[0] & 0x0FFFFFFF
            if limit and len(buf) >= limit:
                break
        return bytes(buf)

    def parse_dir(cluster):
        raw = read_chain(cluster)
        ents = [raw[i:i + 32] for i in range(0, len(raw), 32)]
        out = []
        for k, e in enumerate(ents):
            if len(e) < 32 or e[0] == 0:
                break
            if e[0] == 0xE5 or e[11] == 0x0F or e[11] & 0x08:
                continue
            parts = {}
            j = k - 1
            while j >= 0 and ents[j][11] == 0x0F:
                seq = ents[j][0]
                s = ents[j][1:11] + ents[j][14:26] + ents[j][28:32]
                parts[seq & 0x1F] = s.decode('utf-16le', errors='replace')
                j -= 1
            if parts:
                name = ''.join(parts[x] for x in sorted(parts)).split('\0')[0]
            else:
                base = e[0:8].decode('ascii', errors='replace').rstrip()
                ext = e[8:11].decode('ascii', errors='replace').rstrip()
                name = base + ('.' + ext if ext else '')
            if name in ('.', '..'):
                continue
            clus = (struct.unpack_from('<H', e, 20)[0] << 16) | struct.unpack_from('<H', e, 26)[0]
            size = struct.unpack_from('<I', e, 28)[0]
            out.append(dict(name=name, is_dir=bool(e[11] & 0x10), cluster=clus, size=size))
        return out

    files = {}

    def walk(cluster, prefix):
        for e in parse_dir(cluster):
            path = prefix + e['name']
            if e['is_dir']:
                if e['cluster'] >= 2:
                    walk(e['cluster'], path + '/')
            else:
                files[path] = dict(size=e['size'], cluster=e['cluster'])

    try:
        walk(root_clus, '')
    except (struct.error, MemoryError) as e:
        raise ValueError(f'FAT walk failed: {e}')
    return dict(files=files, read=read_chain)


# ------------------------------------------------------- payload text probes
KA_ANCHORS = (b'-v serial=', b'tbroot_uuid=')
KA_TOKEN = re.compile(r'^-?[A-Za-z0-9_][A-Za-z0-9_.=+-]*$')
KA_TOKEN_CHARS = frozenset(b'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.=+-')


def _extract_one_args_run(fat, anchor_pos):
    start = fat.rfind(b'-v ', max(0, anchor_pos - 512), anchor_pos + 16)
    if start < 0:
        return None
    end = start
    while end < len(fat) and (chr(fat[end]).isalnum() or fat[end] in b'=-._ '):
        end += 1
    # boot-args may be PREPENDED before `-v` (e.g. `mali=3 -v serial=...`);
    # walk backwards across the separating space and then over one contiguous
    # `key=value` token per step, so quotes/zeros stop the run naturally.
    s = start
    for _ in range(8):
        p = s - 1
        while p >= 0 and fat[p] == 0x20:
            p -= 1
        if p < 0 or fat[p] not in KA_TOKEN_CHARS:
            break
        e2 = p
        while e2 > 0 and fat[e2 - 1] in KA_TOKEN_CHARS:
            e2 -= 1
        token = fat[e2:p + 1]
        if b'=' not in token or not KA_TOKEN.match(token.decode('ascii', errors='replace')):
            break
        s = e2
    return fat[s:end].decode('ascii', errors='replace').rstrip()


def extract_kernel_args(fat):
    """All `-v serial=...` style command lines in the payload, longest first.

    Payloads carry the args more than once (ADT copy + payload.json copy, with
    different token order); the longest well-formed run is the authoritative
    one, callers compare expectations against every candidate.
    """
    runs = []
    for anchor in KA_ANCHORS:
        for m in re.finditer(re.escape(anchor), fat):
            run = _extract_one_args_run(fat, m.start())
            if run and run not in runs:
                runs.append(run)
    runs.sort(key=len, reverse=True)
    return runs


def _looks_uuid_v4(b16):
    return (b16[6] >> 4) == 4 and (b16[8] >> 6) == 2


def extract_seed_uuids(blob, limit=8):
    """Seed UUID from APFS newfs records: 16 raw bytes right before `newfs_apfs`.

    The newfs_apfs record layout is uuid16 + 16 B of record fields + the
    'newfs_apfs (version)' string, so the primary candidate sits exactly at
    occurrence-32; only if that does not decode as a v4 UUID do we scan the
    wider preceding window (and adjacent shifts are not reported).
    """
    found = []
    for m in re.finditer(rb'newfs_apfs', blob):
        if m.start() >= 32:
            b16 = blob[m.start() - 32:m.start() - 16]
            if _looks_uuid_v4(b16):
                u = fmt_uuid(b16)
                if u not in found:
                    found.append(u)
                if len(found) >= limit:
                    break
                continue
        lo = max(0, m.start() - 64)
        window = blob[lo:m.start()]
        for p in range(len(window) - 15):
            b16 = window[p:p + 16]
            if _looks_uuid_v4(b16):
                u = fmt_uuid(b16)
                if u not in found:
                    found.append(u)
        if len(found) >= limit:
            break
    return found


def find_blob(hay, ref):
    """(pos, exact) of `ref` in `hay`, anchored on its first 64 KiB."""
    pos = hay.find(ref[:65536])
    if pos < 0:
        return -1, False
    return pos, hay[pos:pos + len(ref)] == ref


# ------------------------------------------------------------ check recorder
class Checker:
    def __init__(self):
        self.results = []

    def check(self, phase, name, expected, actual, ok):
        self.results.append(dict(phase=phase, check=name, expected=str(expected),
                                 actual=str(actual), verdict='PASS' if ok else 'FAIL'))
        return bool(ok)

    def info(self, phase, name, detail):
        self.results.append(dict(phase=phase, check=name, expected='-', actual=str(detail),
                                 verdict='INFO'))

    def counts(self):
        c = dict(pass_=0, fail_base=0, fail_deep=0, info=0)
        for r in self.results:
            if r['verdict'] == 'PASS':
                c['pass_'] += 1
            elif r['verdict'] == 'INFO':
                c['info'] += 1
            elif r['phase'] == 'base':
                c['fail_base'] += 1
            else:
                c['fail_deep'] += 1
        return c

    def exit_code(self):
        c = self.counts()
        if c['fail_base']:
            return 1
        if c['fail_deep']:
            return 2
        return 0

    def report(self, title):
        width = max(len(r['check']) for r in self.results) if self.results else 20
        print(f'== {title}')
        for r in self.results:
            print(f'{r["verdict"]:<5} [{r["phase"]}] {r["check"]:<{width}}  '
                  f'{r["expected"] if r["verdict"] == "PASS" else r["expected"][:40]}'
                  f' -> {r["actual"]}')
        c = self.counts()
        print(f'\nTOTAL: {c["pass_"]} PASS / {c["fail_base"] + c["fail_deep"]} FAIL '
              f'/ {c["info"]} INFO   (base FAIL {c["fail_base"]}, deep FAIL {c["fail_deep"]})')
        code = self.exit_code()
        verdict = {0: 'OK', 1: 'STRUCTURAL FAIL -- do not flash',
                   2: 'DEEP FAIL -- do not flash'}[code]
        print(f'RESULT: {verdict} (exit {code})')
        return code


def ref_ok(_):
    return True


# ------------------------------------------------------------ summary sidecar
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
            except json.JSONDecodeError as e:
                print(f'warning: sidecar {c} is not valid JSON ({e}); ignoring', file=sys.stderr)
    return None, None


def summary_get(summary, *paths):
    """Fetch the first present dotted path ('uefi_side.fd_sha256') from a summary."""
    for path in paths:
        cur = summary
        ok = True
        for part in path.split('.'):
            if not isinstance(cur, dict) or cur.get(part) is None:
                ok = False
                break
            cur = cur[part]
        if ok:
            return cur
    return None


# ------------------------------------------------------------- base (AVB) audit
def audit_base(ck, data, summary, opts):
    phase = 'base'
    ok = ck.check(phase, 'C1 size == 64 MiB', PARTITION, len(data), len(data) == PARTITION)
    if not ok:
        return None, None, None
    h = sha(data)
    doc = opts.expect_sha256 or summary_get(summary, 'out_sha256')
    if doc:
        ck.check(phase, 'C2 sha256 == expectation', doc, h, doc == h)
    else:
        ck.info(phase, 'C2 sha256 (no expectation supplied)', h)
    if summary and summary_get(summary, 'out_bytes') is not None:
        ck.check(phase, 'C2a out_bytes == summary', summary['out_bytes'], len(data),
                 summary['out_bytes'] == len(data))
    try:
        hdr = parse_boot_v4(data)
    except ValueError as e:
        ck.check(phase, 'C3 boot header v4 parse', 'ANDROID! v4', f'error: {e}', False)
        return None, None, None
    ck.check(phase, 'C3a header_version 4 / header_size 1584', 'v4/1584',
             f'v{hdr["header_version"]}/{hdr["header_size"]}',
             hdr['header_version'] == 4 and hdr['header_size'] == 1584)
    ck.check(phase, 'C3b ramdisk_size == 0', 0, hdr['ramdisk_size'], hdr['ramdisk_size'] == 0)
    ref = summary_get(summary, 'kernel_field_bytes', 'boot_header.kernel_size')
    if ref is not None:
        ck.check(phase, 'C3c kernel_size == summary', ref, hdr['kernel_size'],
                 ref == hdr['kernel_size'])
    ref_sig = summary_get(summary, 'boot_header.signature_size')
    if ref_sig is not None:
        ck.check(phase, 'C3d signature_size == summary', ref_sig, hdr['signature_size'],
                 ref_sig == hdr['signature_size'])
    ck.info(phase, 'C3e kernel_size', hdr['kernel_size'])

    try:
        ft = parse_avbf(data[-64:])
    except ValueError as e:
        ck.check(phase, 'C4 AVBf footer parse', 'AVBf 1.0', f'error: {e}', False)
        return hdr, None, None
    voff, vsz = ft['vbmeta_offset'], ft['vbmeta_size']
    ck.check(phase, 'C4a footer magic/version', 'AVBf 1.0', f'{data[-64:][:4]} {ft["version"]}',
             data[-64:][:4] == b'AVBf' and ft['version'] == '1.0')
    align = 4096 + align_up(hdr['kernel_size'], 4096) + 4096
    ck.check(phase, 'C4b original_size == vbmeta_offset == align_up(kernel+sig,4096)',
             f'{align}', f'orig={ft["original_image_size"]} voff={voff}',
             ft['original_image_size'] == voff == align)
    ck.check(phase, 'C4c vbmeta_size == 1664', VBMETA_SIZE, vsz, vsz == VBMETA_SIZE)
    ck.check(phase, 'C4d footer reserved 28 B zero', True, ft['reserved_zero'], ft['reserved_zero'])
    lnz = len(data) - 1
    while lnz > 0 and data[lnz] == 0:
        lnz -= 1
    ck.check(phase, 'C4e last non-zero byte == footer vbmeta_size final byte',
             hex(PARTITION - 64 + 35), hex(lnz), lnz == PARTITION - 64 + 35)
    ref_voff = summary_get(summary, 'vbmeta_offset')
    if ref_voff is not None:
        ck.check(phase, 'C4f vbmeta_offset == summary', ref_voff, voff, ref_voff == voff)
    ref_vs = summary_get(summary, 'vbmeta_sha256')
    if ref_vs is not None:
        ck.check(phase, 'C4g vbmeta sha256 == summary', ref_vs, sha(data[voff:voff + vsz]),
                 ref_vs == sha(data[voff:voff + vsz]))
    ref_orig = summary_get(summary, 'original_image_size', 'boot_bytes')
    if ref_orig is not None:
        ck.check(phase, 'C4h original_image_size == summary', ref_orig,
                 ft['original_image_size'], ref_orig == ft['original_image_size'])

    if voff + vsz > len(data):
        ck.check(phase, 'C5 vbmeta in range', True, f'voff {voff} + {vsz}', False)
        return hdr, ft, None
    vb_blob = data[voff:voff + vsz]
    try:
        vb = parse_avb0_full(vb_blob)
    except ValueError as e:
        ck.check(phase, 'C5 AVB0 parse', 'AVB0 v1.0', f'error: {e}', False)
        return hdr, ft, None
    ck.check(phase, 'C5a AVB0 v1.0 alg=1 auth320/aux1088 total1664', 'v1.0/1/320/1088/1664',
             f'v{vb["version"]}/alg{vb["algorithm"]}/{vb["auth_size"]}/{vb["aux_size"]}/'
             f'{vb["blob_len"]}',
             vb['version'] == '1.0' and vb['algorithm'] == 1 and vb['blob_len'] == VBMETA_SIZE
             and vb['auth_size'] == 320 and vb['aux_size'] == 1088)
    ck.check(phase, 'C5b header_hash self-check sha256(hdr||aux)', True, vb['hash_ok'],
             vb['hash_ok'])
    verdict = avb_rsa2048_verify(vb)
    ck.check(phase, 'C5c RSA-2048 PKCS#1 v1.5 signature self-verify', 'PASS', verdict,
             verdict == 'PASS')
    if opts.expect_pk_sha:
        ck.check(phase, 'C5d AVB pubkey sha == --expect-pk-sha', opts.expect_pk_sha,
                 vb['pk_sha256'], vb['pk_sha256'] == opts.expect_pk_sha)
    else:
        ck.info(phase, 'C5d AVB pubkey sha256 (supply --expect-pk-sha to pin)', vb['pk_sha256'])
    stock = None
    if opts.stock_boot:
        try:
            stock = Path(opts.stock_boot).read_bytes()
        except OSError as e:
            ck.check(phase, 'C5e stock boot readable', opts.stock_boot, f'error: {e}', False)
    if stock is not None:
        same = vb_blob == stock[STOCK_VBMETA_OFF:STOCK_VBMETA_OFF + vsz]
        ck.check(phase, 'C5f vbmeta byte-identical to stock @0xFBF000', 'identical',
                 'identical' if same else 'DIFFERS', same)
    hd = vb['hash_descriptors']
    d0 = hd[0] if hd else None
    if d0:
        ck.check(phase, 'C5g hash descriptor boot/sha256/flags0 @0xfbf000',
                 'boot/sha256/0', f'{d0["partition"]}/{d0["algorithm"]}/{d0["flags"]}',
                 d0['partition'] == 'boot' and d0['algorithm'] == 'sha256' and d0['flags'] == 0)
        ck.info(phase, 'C5h descriptor image_size', hex(d0['image_size']))
        dig = sha(d0['salt'] + data[:d0['image_size']])
        if dig == d0['digest'].hex():
            ck.check(phase, 'C5i descriptor digest recomputed over THIS image prefix',
                     d0['digest'].hex(), dig, True)
        else:
            ck.info(phase, 'C5i descriptor digest vs this image prefix',
                    f'mismatch ({dig[:16]}... vs {d0["digest"].hex()[:16]}...) - expected for '
                    f'rebuilt boot_a: the vbmeta is stock\'s and describes the stock prefix; '
                    f'valid under orange unlock (boota-finalize.md), never re-lock')
        if stock is not None:
            dig_s = sha(d0['salt'] + stock[:d0['image_size']])
            ck.check(phase, 'C5j descriptor digest == sha256(salt||stock prefix)',
                     d0['digest'].hex(), dig_s, dig_s == d0['digest'].hex())
    else:
        ck.check(phase, 'C5g has a hash descriptor', '>=1', len(hd), bool(hd))

    k_end = 4096 + hdr['kernel_size']
    gap1 = data[k_end:voff]
    ck.check(phase, 'C6a gap kernel_end->vbmeta zero (incl. signature page)',
             '0 nonzero', f'{len(gap1)} B, nonzero={sum(1 for b in gap1 if b)}',
             all(b == 0 for b in gap1))
    gap2 = data[voff + vsz:PARTITION - 64]
    ck.check(phase, 'C6b gap vbmeta_end->footer zero', '0 nonzero',
             f'{len(gap2)} B, nonzero={sum(1 for b in gap2 if b)}',
             all(b == 0 for b in gap2))
    ref_free = summary_get(summary, 'partition_free_bytes_after_vbmeta')
    if ref_free is not None:
        ck.check(phase, 'C6c partition free bytes == summary', ref_free, len(gap2),
                 ref_free == len(gap2))
    inner_ref = summary_get(summary, 'boot_sha256', 'boot_img_sha256',
                            'finalize_report.boot_sha256')
    if inner_ref is not None:
        ck.check(phase, 'C7 inner boot region sha == summary', inner_ref,
                 sha(data[:voff]), sha(data[:voff]) == inner_ref)
    if opts.kind_explicit and summary_get(summary, 'kernel_compression'):
        ref_comp = summary_get(summary, 'kernel_compression')
        expect = {'lz4-legacy': 'menu', 'gzip': 'main'}.get(ref_comp)
        if expect:
            ck.check(phase, 'C8 summary kernel_compression vs --kind', opts.kind_explicit,
                     f'{ref_comp} ({expect})', expect == opts.kind_explicit)
    return hdr, ft, vb


# ------------------------------------------------------------ stream decoding
def decode_stream(data, hdr, ck, summary, opts):
    """Return (kind, stream, container) or (kind, None, None) on failure."""
    kernel = data[4096:4096 + hdr['kernel_size']]
    phase = 'deep'
    if kernel[:4] == LZ4_LEGACY_MAGIC:
        kind = 'menu'
    elif kernel[:2] == GZIP_MAGIC:
        kind = 'main'
    else:
        ck.check(phase, 'D0 kernel field magic', 'gzip or LZ4 legacy', kernel[:4].hex(), False)
        return None, None, None
    if opts.kind != 'auto' and opts.kind != kind:
        ck.check(phase, 'D0 kind vs --kind', opts.kind, kind, False)
    try:
        if kind == 'main':
            d = zlib.decompressobj(16 + zlib.MAX_WBITS)
            stream = d.decompress(kernel)
            ck.check(phase, 'D1 gzip stream complete', 'eof reached', d.eof, d.eof)
            dtb = d.unused_data
            ok_dtb = dtb[:4] == b'\xd0\x0d\xfe\xed' and \
                struct.unpack_from('>I', dtb, 4)[0] == len(dtb)
            ck.check(phase, 'D2 tail DTB magic + totalsize self-consistent',
                     f'd00dfeed len={len(dtb)}',
                     f'{dtb[:4].hex()} len_field={struct.unpack_from(">I", dtb, 4)[0]}',
                     ok_dtb)
            ref_dtb = summary_get(summary, 'boot_header.dtb_bytes')
            if ref_dtb is not None:
                ck.check(phase, 'D2b appended DTB size == summary', ref_dtb, len(dtb),
                         ref_dtb == len(dtb))
            ref = summary_get(summary, 'inflated_kernel_bytes')
            if ref is not None:
                ck.check(phase, 'D3 inflated length == summary', ref, len(stream),
                         ref == len(stream))
            ck.info(phase, 'D4 decoded kernel stream length', len(stream))
        else:
            stream, blocks = lz4_legacy_decode(kernel)
            consumed = 4 + sum(4 + b['comp'] for b in blocks)
            ck.check(phase, 'D1 LZ4 legacy stream fully consumed',
                     f'{len(kernel)} B, 0 trailing',
                     f'{len(blocks)} blocks, {consumed} B consumed',
                     consumed == len(kernel) and len(blocks) >= 10)
            ck.check(phase, 'D2 max compressed block <= 8 MiB', True,
                     max(b['comp'] for b in blocks),
                     max(b['comp'] for b in blocks) <= 8 * 1024 * 1024)
            try:
                import lz4.block as _lb
                mism, pos = 0, 0
                for b in blocks:
                    cdec = _lb.decompress(kernel[b['off']:b['off'] + b['comp']],
                                          uncompressed_size=b['raw'])
                    if cdec != stream[pos:pos + b['raw']]:
                        mism += 1
                    pos += b['raw']
                ck.check(phase, 'D2b per-block cross-check against liblz4 (C)',
                         '0 mismatching blocks',
                         f'{mism} mismatching of {len(blocks)}', mism == 0)
            except ImportError:
                ck.info(phase, 'D2b liblz4 cross-check',
                        'skipped (python-lz4 not installed; bundled decoder only)')
            except Exception as e:
                ck.check(phase, 'D2b liblz4 cross-check', '0 mismatch', f'error {e}', False)
            ck.info(phase, 'D3 LZ4 blocks', len(blocks))
    except (ValueError, zlib.error, lzma.LZMAError) as e:
        ck.check(phase, 'D1 stream decode', 'success', f'error: {e}', False)
        return kind, None, None
    text_offset = struct.unpack_from('<Q', stream, 8)[0]
    ck.check(phase, 'D5 shim ARMd@56, text_offset == DRAM base', 'ARMd/0x40000000',
             f'{stream[56:60]}/{hex(text_offset)}',
             stream[56:60] == b'ARMd' and text_offset == DRAM_BASE)
    fd = stream[SHIM_SIZE:SHIM_SIZE + FD_SIZE]
    ref_fd = summary_get(summary, 'inputs.fd_sha256', 'uefi_side.fd_sha256')
    if ref_fd is not None:
        ck.check(phase, 'D6 embedded FD sha256 == summary', ref_fd, sha(fd), ref_fd == sha(fd))
    else:
        ck.info(phase, 'D6 embedded FD sha256 (no summary anchor)', sha(fd))
    cont = stream[SHIM_SIZE + FD_SIZE:]
    try:
        clen = parse_uepl(cont)['container_len']
    except (ValueError, struct.error):
        clen = None
    if clen is None or clen > len(cont):
        ck.check(phase, 'D8 UEPL container bounded inside stream', 'valid header',
                 f'container_len {clen}', False)
        return kind, stream, None
    cont = cont[:clen]
    if kind == 'main':
        ck.check(phase, 'D8 stream total == shim+FD+container', len(stream),
                 SHIM_SIZE + FD_SIZE + clen, len(stream) == SHIM_SIZE + FD_SIZE + clen)
    ref_cont = summary_get(summary, 'uefi_side.uepl_container_sha256')
    if ref_cont is not None:
        ref_len = summary_get(summary, 'uefi_side.uepl_container_bytes')
        ck.check(phase, 'D7 embedded UEPL container == summary (len+sha)',
                 f'{ref_len} B {ref_cont[:16]}...',
                 f'{len(cont)} B {sha(cont)[:16]}...',
                 ref_cont == sha(cont) and (ref_len is None or ref_len == len(cont)))
    return kind, stream, cont


def audit_payload_common(ck, cont, summary, opts):
    """UEPL container self-checks + payload decode + in-payload probes."""
    phase = 'deep'
    try:
        u = parse_uepl(cont)
    except (ValueError, struct.error) as e:
        ck.check(phase, 'E1 UEPL header parse', 'UEPL v3', f'error: {e}', False)
        return None
    ck.check(phase, 'E1 UEPL magic/dest/data_off/rsv0',
             f'UEPL dest={hex(UEPL_DEST)} off={hex(4096)} rsv=0',
             f'{u["magic"]:#x} dest={hex(u["dest"])} off={hex(u["data_off"])} rsv={u["rsv"]}',
             u['magic_ok'] and u['dest'] == UEPL_DEST and u['data_off'] == 4096 and u['rsv'] == 0)
    ref_size = summary_get(summary, 'payload_json.payload_bytes', 'uefi_side.payload_img_bytes')
    size_exp = ref_size if ref_size is not None else UEPL_SIZE
    ck.check(phase, 'E2 UEPL size == payload volume', size_exp, u['size'], u['size'] == size_exp)
    ref_cont = summary_get(summary, 'uefi_side.uepl_container_sha256')
    if ref_cont is not None:
        ck.check(phase, 'E3 UEPL container sha256 == summary', ref_cont, sha(cont),
                 ref_cont == sha(cont))
    else:
        ck.info(phase, 'E3 UEPL container', f'{len(cont)} B sha {sha(cont)}')
    try:
        fat, hdr = uepl_decode_fat(cont)
    except (ValueError, lzma.LZMAError) as e:
        ck.check(phase, 'E4 UEPL LZMA payload decode + sha/crc self-check', 'success',
                 f'error: {e}', False)
        return None
    ck.check(phase, 'E4 UEPL LZMA payload decode; comp CRC + FAT sha/crc self-checks',
             f'fat sha {u["fat_sha"][:16]}...', f'{len(fat)} B, all match', True)
    ref_pay = summary_get(summary, 'payload_json.payload_sha256', 'uefi_side.payload_img_sha256',
                          'payload_img_sha256')
    if ref_pay is not None:
        ck.check(phase, 'E5 decoded payload sha256 == summary', ref_pay, sha(fat),
                 ref_pay == sha(fat))
    else:
        ck.info(phase, 'E5 decoded payload sha256 (no summary anchor)', sha(fat))
    ck.check(phase, 'E6 payload FAT boot sector sig/FAT32/label',
             '55AA/FAT32/TB375FC',
             f'sig={fat[510:512].hex()} fs={fat[82:87]} label={fat[71:82]}',
             fat[510:512] == b'\x55\xaa' and fat[82:87] == b'FAT32'
             and fat[71:82].startswith(b'TB375FC'))
    try:
        vol = fat32_open(fat)
        names = sorted(vol['files'])
        ck.info(phase, 'E7 payload FAT files',
                f'{len(names)} entries: '
                + '; '.join(f'{n}({vol["files"][n]["size"]})' for n in names[:14])
                + (' ...' if len(names) > 14 else ''))
    except ValueError as e:
        ck.check(phase, 'E7 payload FAT walk', 'ok', f'error: {e}', False)
    ka_runs = extract_kernel_args(fat)
    ka = ka_runs[0] if ka_runs else None
    ref_ka = summary_get(summary, 'payload_json.kernel_args')
    if ref_ka:
        ck.check(phase, 'E8 kernel_args inside payload == summary', ref_ka, ka, ka == ref_ka)
    elif ka:
        ck.info(phase, 'E8 kernel_args extracted from payload', f'{len(ka)} B: {ka[:80]}...')
    else:
        ck.check(phase, 'E8 kernel_args found in payload', 'present', 'not found', False)
    gate = summary_get(summary, 'kernel_args_mali_gate')
    if gate and ka_runs:
        got = [f'mali={m.group(1)}' for r in ka_runs
               if (m := re.search(r'mali=(\d+)', r)) is not None]
        ck.check(phase, 'E8b kernel_args carry the summary mali gate', gate,
                 got[:2] if got else 'no mali=', gate in got)
    uuids = extract_seed_uuids(fat)
    ref_uuid = summary_get(summary, 'data_volume_uuid')
    if ref_uuid:
        ck.check(phase, 'E9 payload seed UUID == summary data_volume_uuid', ref_uuid,
                 f'{uuids[:3]}' if uuids else 'none found', ref_uuid in uuids)
    elif uuids:
        ck.info(phase, 'E9 payload seed UUID(s) (newfs_apfs records)', uuids[:3])
    else:
        ck.info(phase, 'E9 payload seed UUID', 'none located (no newfs_apfs record)')
    ck.info(phase, 'E10 NGPUADD2 addon marker count in payload', fat.count(b'NGPUADD2'))
    return fat


def audit_menu_stage0(ck, stream, summary, opts):
    """Menu-only: Stage 0 slot, metadata, android image, DRAM budget."""
    phase = 'deep'
    code0 = struct.unpack_from('<I', stream, 0)[0]
    image_size = struct.unpack_from('<Q', stream, 16)[0]
    ck.check(phase, 'G1 ARM64 image_size field == decoded length', len(stream), image_size,
             image_size == len(stream))
    ref_inf = summary_get(summary, 'inflated_bytes')
    if ref_inf is not None:
        ck.check(phase, 'G2 decoded length == summary inflated_bytes', ref_inf, len(stream),
                 ref_inf == len(stream))
    target = branch_target(code0, DRAM_BASE)
    off_stage0 = target - DRAM_BASE if target is not None else None
    ck.check(phase, 'G3 code0 branch decodes to a page-aligned Stage 0 slot',
             'valid B, page-aligned, past FD+container',
             f'{code0:#010x} -> stream off {hex(off_stage0) if off_stage0 is not None else "?"}',
             target is not None and off_stage0 is not None and off_stage0 % 4096 == 0
             and off_stage0 > SHIM_SIZE + FD_SIZE)
    if off_stage0 is None:
        return
    cont = stream[SHIM_SIZE + FD_SIZE:]
    try:
        cont = cont[:parse_uepl(cont)['container_len']]
    except (ValueError, struct.error):
        pass
    exp_slot = align_up(SHIM_SIZE + FD_SIZE + len(cont), 4096)
    ck.check(phase, 'G3b slot offset == align_up(shim+FD+container, 4096)', hex(exp_slot),
             hex(off_stage0), exp_slot == off_stage0)
    gap = stream[SHIM_SIZE + FD_SIZE + len(cont):off_stage0]
    ck.check(phase, 'G3c gap container_end -> stage0 slot zero', '0 nonzero',
             f'{len(gap)} B, nonzero={sum(1 for b in gap if b)}', all(b == 0 for b in gap))
    ref_slot = None
    layout = (summary or {}).get('layout') or {}
    m = re.search(r'(0x[0-9A-Fa-f]+)', str(layout.get('stage0', '')))
    if m:
        ref_slot = int(m.group(1), 16) - DRAM_BASE
        ck.check(phase, 'G4 slot offset == summary layout.stage0', hex(ref_slot),
                 hex(off_stage0), ref_slot == off_stage0)
    off_android = off_stage0 + STAGE0_SLOT
    if len(stream) < off_stage0 + STAGE0_SLOT:
        ck.check(phase, 'G5 stream covers stage0 slot', f'>= {off_stage0 + STAGE0_SLOT}',
                 len(stream), False)
        return
    slot = stream[off_stage0:off_stage0 + STAGE0_SLOT]
    meta = parse_stage0_meta(slot)
    ck.check(phase, 'G6 metadata magic S0META01 version 1', 'S0META01 v1',
             f'{meta["magic"]} v{meta["version"]}',
             meta['magic'] == b'S0META01' and meta['version'] == 1)
    ck.check(phase, 'G7 metadata CRC-32 self-check',
             f'crc32(meta[16:128]) = {meta["crc_calc"]:#x}', f'{meta["crc"]:#x}', meta['crc_ok'])
    ref_crc = summary_get(summary, 'stage0_meta_crc32')
    if ref_crc is not None:
        ck.check(phase, 'G8 metadata CRC == summary', f'{ref_crc:#x}', f'{meta["crc"]:#x}',
                 ref_crc == meta['crc'])
    bad = []
    if meta['load_base'] != DRAM_BASE:
        bad.append(f'load_base {meta["load_base"]:#x}')
    if meta['shim_entry'] != DRAM_BASE + 0x40:
        bad.append(f'shim_entry {meta["shim_entry"]:#x}')
    if meta['shim_payload'] != DRAM_BASE + SHIM_SIZE:
        bad.append(f'shim_payload {meta["shim_payload"]:#x}')
    if meta['android_addr'] != DRAM_BASE + off_android:
        bad.append(f'android_addr {meta["android_addr"]:#x} != {DRAM_BASE + off_android:#x}')
    if meta['android_image_size'] != ANDROID_IMAGE_CAP:
        bad.append(f'android_image_size {meta["android_image_size"]:#x}')
    if meta['android_entry_off'] != 0:
        bad.append(f'android_entry_off {meta["android_entry_off"]:#x}')
    if meta['fdt_hint'] != FDT_HINT:
        bad.append(f'fdt_hint {meta["fdt_hint"]:#x}')
    if (meta['fb_base'], meta['fb_w'], meta['fb_h'], meta['fb_stride']) != \
            (FB_BASE, FB_W, FB_H, FB_STRIDE):
        bad.append(f'fb {meta["fb_base"]:#x}/{meta["fb_w"]}/{meta["fb_h"]}/{meta["fb_stride"]}')
    if not meta['pad_zero']:
        bad.append('meta[104:128] not zero')
    ck.check(phase, 'G9 metadata geometry consistent with decoded layout', 'all match',
             '; '.join(bad) if bad else 'all match', not bad)
    ref_asz = summary_get(summary, 'android_image_bytes')
    asz_exp = ref_asz if ref_asz is not None else len(stream) - off_android
    ck.check(phase, 'G10 metadata android_size == payload region', asz_exp, meta['android_size'],
             meta['android_size'] == asz_exp)
    exp_flags = opts.flags
    if exp_flags is None:
        exp_flags = summary_get(summary, 'stage0_flags')
    if exp_flags is not None:
        ck.check(phase, 'G11 stage0 flags == expectation', f'{exp_flags} ({decode_flags(exp_flags)})',
                 f'{meta["flags"]} ({decode_flags(meta["flags"])})', meta['flags'] == exp_flags)
    else:
        ck.info(phase, 'G11 stage0 flags', decode_flags(meta['flags']))
    exp_to = opts.timeout_ms
    if exp_to is None:
        exp_to = summary_get(summary, 'timeout_ms')
    if exp_to is not None:
        ck.check(phase, 'G12 timeout_ms == expectation', exp_to, meta['timeout_ms'],
                 meta['timeout_ms'] == exp_to)
    else:
        ck.info(phase, 'G12 timeout_ms', meta['timeout_ms'])
    nz = STAGE0_SLOT - 1
    while nz > 0 and slot[nz] == 0:
        nz -= 1
    ck.check(phase, f'G13 slot content within first {STAGE0_BLOB_MAX // 1024} KiB, tail zero',
             f'last byte < {hex(STAGE0_BLOB_MAX)}',
             f'last non-zero at {hex(nz)}',
             nz < STAGE0_BLOB_MAX)
    ck.info(phase, 'G14 stage0 slot code sha (head+code, metadata excluded)',
            sha(slot[:STAGE0_META_OFF] + slot[STAGE0_META_OFF + STAGE0_META_SIZE:]))
    android = stream[off_android:off_android + meta['android_size']]
    if len(android) != meta['android_size']:
        ck.check(phase, 'G15 android image present in stream', meta['android_size'],
                 len(android), False)
        return
    ref_asha = summary_get(summary, 'android_image_sha256')
    if ref_asha:
        ck.check(phase, 'G15 android image sha256 == summary', ref_asha, sha(android),
                 ref_asha == sha(android))
    else:
        ck.info(phase, 'G15 android image sha256 (no summary anchor)', sha(android))
    a_text, a_isz = struct.unpack_from('<QQ', android, 8)
    ck.check(phase, 'G16 android header text_offset=0 image_size=cap ARMd',
             f'0/{hex(ANDROID_IMAGE_CAP)}/ARMd',
             f'{a_text}/{hex(a_isz)}/{android[56:60]}',
             a_text == 0 and a_isz == ANDROID_IMAGE_CAP and android[56:60] == b'ARMd')
    ck.check(phase, 'G17 stream total == slot + 64 KiB + android image', len(stream),
             off_android + meta['android_size'], len(stream) == off_android + meta['android_size'])
    margin = STREAM_LIMIT - len(stream)
    ref_margin = summary_get(summary, 'inflated_margin_bytes')
    if ref_margin is not None:
        ck.check(phase, 'G18 DRAM margin == summary', ref_margin, margin, ref_margin == margin)
    else:
        ck.info(phase, 'G18 DRAM margin', f'{margin} B ({margin / 1048576:.2f} MiB)')
    ck.check(phase, 'G19 DRAM margin positive', '> 0', margin, margin > 0)


def audit_family_container(ck, stream, opts):
    if not opts.family_main:
        return
    phase = 'deep'
    try:
        main_bytes = Path(opts.family_main).read_bytes()
        mhdr = parse_boot_v4(main_bytes)
        _, mstream = decode_stream_quiet(main_bytes, mhdr)
    except (OSError, ValueError) as e:
        ck.check(phase, 'H1 family main image readable/decodable', opts.family_main,
                 f'error: {e}', False)
        return
    if mstream is None:
        ck.check(phase, 'H1 family main image readable/decodable', opts.family_main,
                 'decode failed', False)
        return
    cont = stream[SHIM_SIZE + FD_SIZE:]
    mcont = mstream[SHIM_SIZE + FD_SIZE:]
    try:
        cont = cont[:parse_uepl(cont)['container_len']]
        mcont = mcont[:parse_uepl(mcont)['container_len']]
    except (ValueError, struct.error):
        pass
    ck.check(phase, 'H1 UEPL container byte-identical to family main image',
             f'{len(mcont)} B {sha(mcont)[:16]}...',
             f'{len(cont)} B {sha(cont)[:16]}...', cont == mcont)


def decode_stream_quiet(data, hdr):
    kernel = data[4096:4096 + hdr['kernel_size']]
    try:
        if kernel[:4] == LZ4_LEGACY_MAGIC:
            stream, _ = lz4_legacy_decode(kernel)
        elif kernel[:2] == GZIP_MAGIC:
            d = zlib.decompressobj(16 + zlib.MAX_WBITS)
            stream = d.decompress(kernel)
        else:
            return None, None
    except (ValueError, zlib.error):
        return None, None
    return 'ok', stream


# ------------------------------------------------------------------- payload-only
def payload_from_image(data, hdr):
    """Deep-decode down to the payload FAT (shared by pair-check).

    Returns (kind, stream, fat); raises ValueError on any structural problem.
    """
    kernel = data[4096:4096 + hdr['kernel_size']]
    if kernel[:4] == LZ4_LEGACY_MAGIC:
        kind = 'menu'
    elif kernel[:2] == GZIP_MAGIC:
        kind = 'main'
    else:
        raise ValueError(f'kernel field is neither gzip nor LZ4 legacy ({kernel[:4].hex()})')
    try:
        if kind == 'main':
            d = zlib.decompressobj(16 + zlib.MAX_WBITS)
            stream = d.decompress(kernel)
        else:
            stream, _ = lz4_legacy_decode(kernel)
        fat, _ = uepl_decode_fat(stream[SHIM_SIZE + FD_SIZE:])
        return kind, stream, fat
    except (ValueError, zlib.error, lzma.LZMAError) as e:
        raise ValueError(f'payload decode failed: {e}') from e


# ----------------------------------------------------------------------- main
def main(argv=None):
    ap = argparse.ArgumentParser(
        description='Independent structural + deep verification of a boot_a image.')
    ap.add_argument('--image', required=True, help='boot_a partition image (64 MiB)')
    ap.add_argument('--deep', action='store_true',
                    help='also decode the inner streams (LZ4/gzip + UEPL payload)')
    ap.add_argument('--summary', help='sidecar summary.json (default: <image>.summary.json)')
    ap.add_argument('--expect-sha256', help='expected whole-image sha256 (else summary)')
    ap.add_argument('--kind', choices=['auto', 'main', 'menu'], default='auto',
                    help='main = direct gzip kernel, menu = stage0 LZ4 stream')
    ap.add_argument('--flags', type=lambda x: int(x, 0), default=None,
                    help='expected stage0 flags (menu images)')
    ap.add_argument('--timeout-ms', type=int, default=None, help='expected stage0 timeout_ms')
    ap.add_argument('--stock-boot', help='stock boot.img: enables vbmeta byte-identity '
                                        'and descriptor digest recompute vs stock')
    ap.add_argument('--expect-pk-sha', help='expected AVB pubkey sha256')
    ap.add_argument('--family-main', help='family main image: menu container identity check')
    ap.add_argument('--json', dest='json_out', help='also write results as JSON')
    opts = ap.parse_args(argv)

    path = Path(opts.image)
    data = path.read_bytes() if path.exists() else None
    summary, sum_path = load_summary(opts.image, opts.summary)
    ck = Checker()
    if data is None:
        ck.check('base', 'C0 image file exists', str(path), 'MISSING', False)
        return ck.report(f'{path} (missing)')
    opts.kind_explicit = opts.kind if opts.kind != 'auto' else None
    if opts.kind == 'auto':
        ref_comp = summary_get(summary, 'kernel_compression')
        opts.kind = {'lz4-legacy': 'menu', 'gzip': 'main'}.get(ref_comp, 'auto')
    if opts.kind == 'auto' and data:
        k = data[4096:4100]
        if k[:4] == LZ4_LEGACY_MAGIC:
            opts.kind = 'menu'
        elif k[:2] == GZIP_MAGIC:
            opts.kind = 'main'
    title = (f'{path.name}  kind={opts.kind}  '
             f'summary={sum_path.name if sum_path else "none"}  deep={bool(opts.deep)}')
    hdr, ft, vb = audit_base(ck, data, summary, opts)
    if opts.deep and hdr is not None:
        kind, stream, cont = decode_stream(data, hdr, ck, summary, opts)
        if stream is not None:
            if kind == 'menu':
                audit_menu_stage0(ck, stream, summary, opts)
            audit_family_container(ck, stream, opts)
            if cont is not None:
                audit_payload_common(ck, cont, summary, opts)
    code = ck.report(title)
    if opts.json_out:
        Path(opts.json_out).write_text(json.dumps(dict(
            image=str(path), kind=opts.kind,
            summary=str(sum_path) if sum_path else None,
            results=ck.results, counts=ck.counts(), exit_code=code), indent=1))
    return code


if __name__ == '__main__':
    sys.exit(main())
