"""Pack the extracted update 65536 dump into one stored zip, and unpack it again.

The Raiders CI moves the 12.8 GiB RomFS + ExeFS between workflow runs as an artifact instead of
downloading it from archive.org every time. The zip is STORED (no compression): the game files
are already zstd-compressed, so deflating them again only costs time.

    python scripts/ci/zip_dump.py pack C:\\dump C:\\dump-cache.zip
    python scripts/ci/zip_dump.py unpack C:\\dump-cache.zip C:\\dump --expected tools/data/expected-raiders.json

Standard library only.
"""
import argparse
import hashlib
import json
import os
import sys
import zipfile
from pathlib import Path

CHUNK = 4 << 20
EXEFS_FILES = ('main', 'main.npdm', 'rtld', 'sdk', 'subsdk0')
MAX_NAME = 400


def pack(src, dst):
    src, dst = Path(src), Path(dst)
    files = []
    dump_json = src / 'dump.json'
    if dump_json.is_file():
        files.append((dump_json, 'dump.json'))
    for top in ('exefs', 'romfs'):
        root = src / top
        if not root.is_dir():
            sys.exit(f'{root} is missing: not an extracted dump folder')
        for p in sorted(root.rglob('*')):
            if p.is_file() and p.name != 'dump.json':
                files.append((p, f'{top}/{p.relative_to(root).as_posix()}'))
    romfs = sum(1 for _, arc in files if arc.startswith('romfs/'))
    if romfs < 1000:
        sys.exit(f'only {romfs} romfs files under {src}: refusing to pack an incomplete tree')
    print(f'packing {len(files)} files ({romfs} romfs) into {dst}', flush=True)
    with zipfile.ZipFile(dst, 'w', zipfile.ZIP_STORED, allowZip64=True) as zf:
        for i, (p, arc) in enumerate(files, 1):
            zf.write(p, arc)
            if i % 5000 == 0:
                print(f'  {i}/{len(files)} packed', flush=True)
    size = dst.stat().st_size
    h = hashlib.sha256()
    with open(dst, 'rb') as f:
        for chunk in iter(lambda: f.read(CHUNK), b''):
            h.update(chunk)
    print(f'wrote {dst}: {len(files)} files, {size / 2**30:.2f} GiB, sha256 {h.hexdigest()}', flush=True)


def unpack(src, dst, expected):
    src, dst = Path(src), Path(dst)
    dst.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(src) as zf:
        infos = [i for i in zf.infolist() if not i.is_dir()]
        print(f'unpacking {len(infos)} entries from {src} into {dst}', flush=True)
        done = 0
        for info in infos:
            name = info.filename.replace('\\', '/')
            if len(name) > MAX_NAME or name.startswith('/') or '..' in name.split('/'):
                continue
            if not (name == 'dump.json' or name.startswith('exefs/') or name.startswith('romfs/')):
                continue
            target = dst / name
            if target.is_file() and target.stat().st_size == info.file_size:
                done += 1
                continue
            target.parent.mkdir(parents=True, exist_ok=True)
            part = target.with_name(target.name + '.part')
            with zf.open(info) as s, open(part, 'wb') as d:
                while True:
                    buf = s.read(CHUNK)
                    if not buf:
                        break
                    d.write(buf)
            os.replace(part, target)
            done += 1
            if done % 5000 == 0:
                print(f'  {done}/{len(infos)} unpacked', flush=True)
    if not (dst / 'romfs' / 'Shader').is_dir():
        sys.exit(f'{dst}/romfs/Shader is missing: the archive is not the game dump')
    if expected:
        want = json.loads(Path(expected).read_text(encoding='utf-8'))['exefs_sha256']
        got = {}
        for name in EXEFS_FILES:
            h = hashlib.sha256()
            with open(dst / 'exefs' / name, 'rb') as f:
                for chunk in iter(lambda: f.read(CHUNK), b''):
                    h.update(chunk)
            got[name] = h.hexdigest()
        if got != {k: want.get(k) for k in want}:
            sys.exit(f'unpacked ExeFS does not match {expected}')
        print('unpacked ExeFS verified against ' + str(expected), flush=True)
    print(f'unpacked {done} files into {dst}', flush=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest='cmd', required=True)
    p = sub.add_parser('pack')
    p.add_argument('src', type=Path)
    p.add_argument('dst', type=Path)
    u = sub.add_parser('unpack')
    u.add_argument('src', type=Path)
    u.add_argument('dst', type=Path)
    u.add_argument('--expected', type=Path)
    args = ap.parse_args()
    if args.cmd == 'pack':
        pack(args.src, args.dst)
    else:
        unpack(args.src, args.dst, args.expected)


if __name__ == '__main__':
    main()
