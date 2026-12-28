"""The amiibo outfits button (runtime/raiders_outfits.c) on a made-up save, without game files.

Usage: python tests/raiders_outfits_test.py --cc <clang> [--source-root <checkout>]
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[1]


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--cc', default=os.environ.get('CC') or shutil.which('clang'))
    ap.add_argument('--source-root', type=Path, default=ROOT, help='test this checkout\'s runtime')
    args = ap.parse_args()
    if not args.cc:
        ap.error('pass --cc with the project Clang executable')
    runtime = args.source_root.resolve() / 'runtime'
    out = ROOT / 'build/tests/raiders-outfits'
    out.mkdir(parents=True, exist_ok=True)
    # The generated layout.h needs a game; the test supplies the module base itself.
    (out / 'layout.h').write_text('#pragma once\n')
    failed = 0
    for opt in ('-O0', '-O2'):
        exe = out / f'raiders-outfits-{opt[1:]}.exe'
        subprocess.run([args.cc, '-std=gnu11', opt, '-Wall', '-Wextra', '-fno-strict-aliasing', '-I', str(out),
                        '-I', str(runtime), str(ROOT / 'tests/raiders_outfits_test.c'), '-o', str(exe)], check=True)
        failed |= subprocess.run([str(exe)], timeout=60).returncode
    return failed


if __name__ == '__main__':
    raise SystemExit(main())
