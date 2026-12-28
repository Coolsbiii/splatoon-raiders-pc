"""The F1 menu's updater (runtime/updater.c): builds tests/updater_test.c with the platform layer and runs it.

    python tests/updater_test.py --cc <clang>

No network and no game files. It also runs plat_run on the system's tar, the way the updater unpacks a setup.
"""
import argparse
import os
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--cc', default='clang')
    args = ap.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        exe = tmp / 'updater_test.exe'
        layer = {'win32': 'win32.c', 'darwin': 'darwin.c'}.get(sys.platform, 'linux.c')
        cmd = [args.cc, '-std=gnu23', '-O1', '-Wall', '-Iruntime', 'tests/updater_test.c', 'runtime/sha256.c',
               f'runtime/platform/{layer}', '-o', str(exe)]
        cmd += [f'-l{n}' for n in ('ole32', 'shell32', 'user32', 'advapi32', 'bcrypt', 'winmm', 'dbghelp', 'version',
                                   'synchronization', 'ntdll')] if os.name == 'nt' else ['-lm', '-lpthread', '-ldl']
        subprocess.run(cmd, cwd=ROOT, check=True)
        work = tmp / 'work'
        work.mkdir()
        failed = subprocess.run([str(exe), str(work)]).returncode
        if os.name == 'nt':
            box = tmp / 'a folder é'
            box.mkdir()
            with zipfile.ZipFile(box / 'setup.zip', 'w') as z:
                z.writestr('SPR-Setup/SPR-Setup.exe', 'x')
            tar = Path(os.environ['SystemRoot']) / 'System32' / 'tar.exe'
            # the test's own argv is in the system's code page, not UTF-8: the folder is given as '.'
            out = subprocess.run([str(exe), '--run', '.', str(tar), '-xf', 'setup.zip'], cwd=box, capture_output=True, text=True)
            ok = out.stdout.strip() == 'exit 0' and (box / 'SPR-Setup' / 'SPR-Setup.exe').is_file()
            print('plat_run with tar:', 'ok' if ok else f'FAILED {out.stdout} {out.stderr}')
            failed |= not ok
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
