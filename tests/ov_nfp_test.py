"""The amiibo reader (runtime/ov_nfp.c) on a made-up tag, without game files.

Usage: python tests/ov_nfp_test.py --cc <clang>
"""
import argparse
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[1]


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--cc', required=True)
    args = ap.parse_args()
    out = ROOT / 'build/tests/ov-nfp'
    (out / 'amiibo').mkdir(parents=True, exist_ok=True)
    for opt in ('-O0', '-O2'):
        exe = out / f'ov-nfp-{opt[1:]}.exe'
        subprocess.run([args.cc, '-std=gnu11', opt, '-Wall', '-Wextra', '-Werror', '-I', str(ROOT / 'runtime'),
                        str(ROOT / 'tests/ov_nfp_test.c'), '-o', str(exe)], check=True)
        subprocess.run([str(exe), out.as_posix()], check=True)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
