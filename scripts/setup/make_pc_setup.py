"""Assemble raiders-pc-setup-<version>.zip: the upstream SPR-Setup folder plus the PC wrapper.

The upstream setup zip (tools/make_release.py --game raiders --zip) carries the installer, the
llvm-mingw toolchain, Python 3.14 and the shader translator; this adds Setup-Raiders-PC.ps1,
spr-pc.ini, Play.bat and README-PC.md under one root folder and writes the sha256 beside the zip.

    python scripts/setup/make_pc_setup.py --setup build/release/SPR-Setup-0.6.0+abc-windows.zip \
        --version 0.6.0+abc1234 --out build/release/raiders-pc-setup-0.6.0+abc1234.zip

Standard library only.
"""
import argparse
import hashlib
import sys
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
EXTRAS = ('Setup.bat', 'Setup-Wizard.ps1', 'Controls-Window.ps1', 'Get-Dump.bat', 'Setup-Raiders-PC.ps1', 'spr-pc.ini', 'Play.bat')
# Unpacker for the setup window's file download: the CI's zip_dump.py, shipped as zip_dump.py at the zip root.
UPLOADS = {'zip_dump.py': REPO / 'scripts' / 'ci' / 'zip_dump.py'}
README = REPO / 'README-PC.md'
ROOT = 'raiders-pc-setup'
NEEDED = ('python/python.exe', 'SPR-Setup.exe', 'spr.ini.example')


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--setup', type=Path, required=True, help='the upstream SPR-Setup-*-windows.zip')
    ap.add_argument('--version', required=True, help='the version stamp for the file name')
    ap.add_argument('--out', type=Path, required=True)
    args = ap.parse_args()

    if not args.setup.is_file():
        sys.exit(f'no upstream setup zip at {args.setup}')
    args.out.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(args.setup) as src:
        names = src.namelist()
        # The upstream zip may hold its files at the root or inside one top folder; find where the
        # setup lives and strip that prefix so our root folder wraps everything once.
        prefix = ''
        for want in NEEDED:
            if want not in names:
                hit = next((n for n in names if n.endswith('/' + want)), None)
                if hit is None:
                    sys.exit(f'{args.setup} lacks {want}: not an SPR-Setup zip')
                prefix = hit[:-len(want)]
                break
        print(f'upstream zip: {len(names)} entries, prefix {prefix!r}', flush=True)
        count = 0
        with zipfile.ZipFile(args.out, 'w', zipfile.ZIP_DEFLATED, compresslevel=6) as dst:
            for info in src.infolist():
                if info.is_dir() or not info.filename.startswith(prefix):
                    continue
                rel = info.filename[len(prefix):]
                if not rel or '..' in rel.split('/'):
                    continue
                out_info = zipfile.ZipInfo(f'{ROOT}/{rel}', date_time=info.date_time)
                out_info.external_attr = info.external_attr
                out_info.compress_type = zipfile.ZIP_DEFLATED
                with src.open(info) as fsrc, dst.open(out_info, 'w') as fdst:
                    while True:
                        buf = fsrc.read(1 << 20)
                        if not buf:
                            break
                        fdst.write(buf)
                count += 1
            for name in EXTRAS:
                p = HERE / name
                if not p.is_file():
                    sys.exit(f'missing {p}')
                dst.write(p, f'{ROOT}/{name}')
                count += 1
            for name, p in UPLOADS.items():
                if not p.is_file():
                    sys.exit(f'missing {p}')
                dst.write(p, f'{ROOT}/{name}')
                count += 1
            # official game art shown in the setup and controls windows (optional at run time)
            art = HERE / 'assets'
            if art.is_dir():
                for p in sorted(art.iterdir()):
                    if p.is_file():
                        dst.write(p, f'{ROOT}/assets/{p.name}')
                        count += 1
            if not README.is_file():
                sys.exit(f'missing {README}')
            dst.write(README, f'{ROOT}/README-PC.md')
            count += 1

    h = hashlib.sha256()
    with open(args.out, 'rb') as f:
        for chunk in iter(lambda: f.read(1 << 20), b''):
            h.update(chunk)
    digest = h.hexdigest()
    args.out.with_name(args.out.name + '.sha256').write_text(f'{digest}  {args.out.name}\n', encoding='utf-8')
    size_mb = args.out.stat().st_size / 2**20
    print(f'wrote {args.out} ({count} files, {size_mb:.1f} MiB)')
    print(f'sha256 {digest}')


if __name__ == '__main__':
    main()
