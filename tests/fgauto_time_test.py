"""The times of frame generation auto (runtime/fgauto_time.h) on a synthetic clock, without game files or a GPU.

Usage: python tests/fgauto_time_test.py --cxx <clang++>
"""
import argparse
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[1]


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--cxx', required=True)
    args = ap.parse_args()
    out = ROOT / 'build/tests/fgauto-time'
    out.mkdir(parents=True, exist_ok=True)
    for opt in ('-O0', '-O2'):
        exe = out / f'fgauto-time-{opt[1:]}.exe'
        subprocess.run([args.cxx, '-std=c++20', opt, '-Wall', '-Wextra', '-Werror', '-I', str(ROOT / 'runtime'),
                        str(ROOT / 'tests/fgauto_time_test.cpp'), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
