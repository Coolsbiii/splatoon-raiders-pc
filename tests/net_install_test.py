"""Offline tests for runtime/net_install.c. No Steam SDK or HTTP access."""

import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from lan_test import platform_sources

ROOT = Path(__file__).resolve().parents[1]
RT = ROOT / 'runtime'
WIN = sys.platform == 'win32'

CASES = (
    'manual',
    'state',
    'override',
    'eos_state',
    'independent',
    'planted_dll',
    'direct_state',
    'success',
    'preserve_wrong',
    'hash',
    'short',
    'long',
    'read_error',
    'cancel',
    'race',
)

HELPER = 'spr-steam-bridge.exe' if WIN else 'spr-steam-bridge'
DLL = 'steam_api64.dll' if WIN else ('libsteam_api.dylib' if sys.platform == 'darwin' else 'libsteam_api.so')
APPID = 'steam_appid.txt'
EOS_HELPER = 'spr-eos-bridge.exe' if WIN else 'spr-eos-bridge'
EOS_DLL = 'EOSSDK-Win64-Shipping.dll' if WIN else ('libEOSSDK-Mac-Shipping.dylib' if sys.platform == 'darwin' else 'libEOSSDK-Linux-Shipping.so')
EOS_CFG = 'eos_config.ini'
DIRECT_HELPER = 'spr-direct-bridge.exe' if WIN else 'spr-direct-bridge'


def build(cc, opt, output):
    sources, libraries = platform_sources()
    objects = []

    common = [
        cc, '-std=gnu11', opt, '-march=x86-64-v3',
        '-Wall', '-I', str(RT),
    ]

    for source in sources:
        obj = output / (Path(source).stem + '.o')
        subprocess.run([*common, '-c', source, '-o', str(obj)], check=True)
        objects.append(str(obj))

    suffix = '.exe' if WIN else ''
    exe = output / ('net_install_test' + suffix)

    subprocess.run([
        *common,
        '-Wextra', '-Werror',
        '-DNET_INSTALL_TEST=1',
        str(ROOT / 'tests/net_install_test.c'),
        str(RT / 'net_install.c'),
        str(RT / 'sha256.c'),
        *objects, *libraries,
        '-o', str(exe),
    ], check=True)

    # Also compile the production runtime/net_install.c (without NET_INSTALL_TEST) to verify WinHTTP stays unloaded.
    prod_c = output / 'prod_check.c'
    prod_c.write_text(
        '#ifdef _WIN32\n'
        '#define WIN32_LEAN_AND_MEAN\n'
        '#include <windows.h>\n'
        '#endif\n'
        '#include <stdint.h>\n'
        '#include <stdio.h>\n'
        '#include "net_install.h"\n'
        '#include "platform/platform.h"\n'
        '#include "sha256.h"\n'
        'void rt_log(const char *fmt, ...) { (void)fmt; }\n'
        'void rt_sha256(const void *p, size_t n, uint8_t out[32]) { sha256(p, n, out); }\n'
        'int main(int argc, char **argv) {\n'
        '    int pct = -1;\n'
        '    (void)argv;\n'
        '    if (argc > 1) {   // --download: the real pinned file, over the internet\n'
        '        if (!net_install_start(NET_FW_EOS)) return 20;\n'
        '        int s;\n'
        '        for (int i = 0; (s = net_install_state(NET_FW_EOS, &pct)) == NET_FW_LOADING && i < 1200; i++) plat_sleep_ms(100);\n'
        '        printf("state %d, error \\"%s\\", still missing: %s\\n", s, net_install_error(), net_install_problem(NET_FW_EOS));\n'
        '        return s == NET_FW_PARTIAL && !*net_install_error() ? 0 : 21;\n'
        '    }\n'
        '    if (net_install_state(NET_FW_STEAM, &pct) != NET_FW_NONE || pct != 0) return 1;\n'
        '    if (net_install_state(NET_FW_EOS, &pct) != NET_FW_NONE || pct != 0) return 11;\n'
        '    if (net_install_can_download(NET_FW_STEAM) != 0) return 2;\n'
        '    if (net_install_can_download(NET_FW_DIRECT) != 0 || net_install_start(NET_FW_DIRECT) != 0) return 5;\n'
        '#ifdef _WIN32\n'
        '    if (net_install_can_download(NET_FW_EOS) != 1) return 12;   // offered, but nothing starts by itself\n'
        '#else\n'
        '    if (net_install_can_download(NET_FW_EOS) != 0) return 12;\n'
        '    if (net_install_start(NET_FW_EOS) != 0) return 13;\n'
        '#endif\n'
        '    if (net_install_start(NET_FW_STEAM) != 0) return 3;\n'
        '#ifdef _WIN32\n'
        '    if (GetModuleHandleW(L"winhttp.dll") != NULL) return 4;\n'
        '#endif\n'
        '    puts("prod net_install passed");\n'
        '    return 0;\n'
        '}\n',
        encoding='utf-8',
    )
    prod_exe = output / ('net_install_prod' + suffix)
    subprocess.run([
        *common,
        '-Wextra', '-Werror',
        str(prod_c),
        str(RT / 'net_install.c'),
        str(RT / 'sha256.c'),
        *objects, *libraries,
        '-o', str(prod_exe),
    ], check=True)

    return exe, prod_exe


def run_case(source, parent, name):
    with tempfile.TemporaryDirectory(prefix=f'net-{name}-', dir=parent) as temp:
        base = Path(temp)
        game = base / 'game folder'
        cwd = base / 'unrelated cwd'
        game.mkdir()
        cwd.mkdir()

        suffix = '.exe' if WIN else ''
        exe = game / ('test' + suffix)
        shutil.copy2(source, exe)

        env = {
            k: v for k, v in os.environ.items()
            if not k.startswith(('TOTK_', 'DKB_', 'SPR_TEST_'))
        }

        result = subprocess.run(
            [str(exe), name],
            cwd=cwd,
            env=env,
            capture_output=True,
            text=True,
            timeout=25,
        )

        if result.returncode:
            raise AssertionError(
                f'{name} exited {result.returncode}\n{result.stdout}{result.stderr}'
            )

        if f'net_install {name} passed' not in result.stdout:
            raise AssertionError(result.stdout + result.stderr)

        # Resolving the framework relative to cwd is a regression.
        if list(cwd.iterdir()):
            raise AssertionError(f'{name} wrote into the working directory')

        folder = game / 'net' / 'steam'
        eos_folder = game / 'net' / 'eos'
        direct_folder = game / 'net' / 'direct'

        expected = set()
        expected_eos = set()
        if name == 'override':
            expected = {HELPER, DLL, APPID, 'custom' + suffix}
        elif name == 'independent':
            expected = {HELPER, DLL, APPID}
            expected_eos = {EOS_HELPER, EOS_DLL}
        elif name == 'planted_dll':
            expected = {HELPER, DLL, APPID}
            expected_eos = {EOS_HELPER, EOS_DLL, EOS_CFG}
        elif name in ('success', 'race', 'preserve_wrong'):
            expected = {HELPER, DLL, APPID}
        elif name not in ('manual', 'state', 'eos_state', 'direct_state'):
            expected = {DLL, APPID}

        actual = {p.relative_to(folder).as_posix() for p in folder.rglob('*')}
        if actual != expected:
            raise AssertionError(f'{name} steam left {sorted(actual)}, expected {sorted(expected)}')

        actual_eos = {p.relative_to(eos_folder).as_posix() for p in eos_folder.rglob('*')}
        if actual_eos != expected_eos:
            raise AssertionError(f'{name} eos left {sorted(actual_eos)}, expected {sorted(expected_eos)}')

        actual_direct = {p.relative_to(direct_folder).as_posix() for p in direct_folder.rglob('*')}
        if actual_direct != ({DIRECT_HELPER, 'local.txt'} if name == 'direct_state' else set()):
            raise AssertionError(f'{name} direct left {sorted(actual_direct)}')

        outside = {
            p.relative_to(game).as_posix()
            for p in game.rglob('*')
            if p.is_file() and p != exe and not {folder, eos_folder, direct_folder} & set(p.parents)
        }
        if outside:
            raise AssertionError(f'{name} left unexpected files {outside}')

        if name == 'success' and (folder / HELPER).read_bytes() != b'abc':
            raise AssertionError('verified bytes changed during publication')

        if name == 'preserve_wrong' and (folder / HELPER).read_bytes() != b'old':
            raise AssertionError('custom build was overwritten')

        if name == 'race' and (folder / HELPER).read_bytes() != b'owner':
            raise AssertionError('manual installation was overwritten')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cc', required=True)
    parser.add_argument('--download', action='store_true', help='also fetch the pinned EOS library (19 MB) from the internet')
    parser.add_argument('--out', type=Path, default=ROOT / 'build/tests', help='where the test programs go')
    args = parser.parse_args()

    output = args.out.resolve()
    output.mkdir(parents=True, exist_ok=True)

    with tempfile.TemporaryDirectory(prefix='net-install-', dir=output) as scratch:
        scratch = Path(scratch)
        for opt in ('-O0', '-O2'):
            build_dir = scratch / opt.lstrip('-')
            build_dir.mkdir()
            exe, prod_exe = build(args.cc, opt, build_dir)
            subprocess.run([str(prod_exe)], check=True, timeout=15)
            print(f'{opt} prod_winhttp_unloaded: passed')
            if args.download and WIN and opt == '-O2':
                subprocess.run([str(prod_exe), 'download'], check=True, timeout=180)
                got = build_dir / 'net' / 'eos' / EOS_DLL
                print(f'pinned download: {got.stat().st_size} bytes; folder {sorted(p.name for p in got.parent.iterdir())}')
            for name in CASES:
                if name == 'success' and not WIN:   # the game downloads only on Windows
                    print(f'{opt} {name}: skipped, Windows only')
                    continue
                run_case(exe, scratch, name)
                print(f'{opt} {name}: passed')

    print(f'{(len(CASES) + (1 if WIN else 0)) * 2} offline installer cases passed')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
