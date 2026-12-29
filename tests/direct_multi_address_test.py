"""The host of a direct connection answers from the address the friend wrote to (direct_route.h), as a computer with a VPN or
two adapters needs it. Linux only, on loopback: a copy of the helper listens on every address, the friend writes to
127.0.0.2. The control copy answers with a plain sendto, from 127.0.0.1, and must fail.

    python3 tests/direct_multi_address_test.py --cc clang
"""
import argparse
import pathlib
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tests'))
import direct_net_test as T


def run_test(cc, out):
    out.mkdir(parents=True, exist_ok=True)
    d = ROOT / 'runtime/direct'
    src = (d / 'direct_main.c').read_text(encoding='utf-8')
    wild = src.replace('htonl(INADDR_LOOPBACK)', 'htonl(INADDR_ANY)')
    assert wild != src
    assert wild.count('if (CMSG_SPACE(sizeof(struct in_pktinfo)) > 128) return 0;') == 1
    res = {}
    for name, text in (('with', wild),
                       ('without', wild.replace('if (CMSG_SPACE(sizeof(struct in_pktinfo)) > 128) return 0;', 'return 0;'))):
        f = out / (name + '.c')
        f.write_text(text.replace('#include "', '#include "' + str(d) + '/').replace(str(d) + '/../', str(d.parent) + '/'),
                     encoding='utf-8')
        exe = out / name
        subprocess.run([
            cc, '-std=c11', '-D_GNU_SOURCE', '-DDIRECT_TEST', '-O1', '-I', str(d), str(f),
            *[str(d / x) for x in ('direct_core.c', 'direct_noise.c', 'direct_sandbox_linux.c')],
            str(ROOT / 'runtime/third_party/monocypher/monocypher.c'), '-o', str(exe),
        ], check=True)
        host = T.BridgeProc(exe, 'host')
        fr = T.BridgeProc(exe, 'friend')
        try:
            port = T.free_udp_port()
            host.hello()
            host.host(port, confirm=False)
            _, inv = host.new_invite(port, ip=0x7f000002)
            fr.hello()
            fr.join(inv)
            try:
                fr.wait_lobby(expect_member=None, timeout=6)
                res[name] = 'connected'
            except Exception as e:
                res[name] = 'no answer: ' + type(e).__name__ + ' ' + str(e)[:80]
        finally:
            for p in (fr, host):
                try:
                    p.close(check_silent=False)
                except Exception:
                    pass
    print(res)
    return 0 if res['with'] == 'connected' and res['without'] != 'connected' else 1


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--cc', default='clang', help='C compiler path (default: clang)')
    ap.add_argument('--out', type=pathlib.Path, help='output directory (default: temporary folder)')
    args = ap.parse_args()
    if args.out:
        return run_test(args.cc, args.out.resolve())
    with tempfile.TemporaryDirectory(prefix='spr-direct-multi-') as tmp:
        return run_test(args.cc, pathlib.Path(tmp))


if __name__ == '__main__':
    raise SystemExit(main())
