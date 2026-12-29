"""Build and run the standalone direct helper tests."""
import argparse
import hashlib
import hmac
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def run_suite(args, out):
    out.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, TEMP=str(out), TMP=str(out), TMPDIR=str(out))
    flags = ["-std=c11", "-Wall", "-Wextra", "-Werror", "-O2", "-fsanitize=undefined"]
    if args.asan:
        flags += ["-fsanitize=address", "-fno-omit-frame-pointer", "-fno-sanitize-recover=all"]
    else:
        flags.append("-fsanitize-trap=undefined")
    mono = "runtime/third_party/monocypher/monocypher.c"
    noise = "runtime/direct/direct_noise.c"
    for name in ("direct_proto_test", "direct_noise_test", "direct_core_test", "direct_fuzz"):
        sources = [f"tests/{name}.c"]
        if name != "direct_proto_test":
            sources.append(mono)
        if name in ("direct_core_test", "direct_fuzz"):
            sources.append(noise)
        exe = out / (name + (".exe" if os.name == "nt" else ""))
        subprocess.run([args.cc, *flags, *sources, "-o", exe], cwd=ROOT, env=env, check=True)
        if name == "direct_noise_test":
            lines = subprocess.check_output([exe], cwd=out, env=env, text=True).splitlines()
            msg = bytes(range(256)) + bytes(1)
            expected = [hmac.new(msg[:64], msg[:n], hashlib.blake2b).hexdigest() for n in range(258)]
            if lines != expected:
                raise RuntimeError("HMAC-BLAKE2b mismatch")
            print("direct_noise_test: vector and 258 HMACs ok", flush=True)
        else:
            extra = [str(args.fuzz)] if name == "direct_fuzz" else []
            subprocess.run([exe, *extra], cwd=out, env=env, check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="clang")
    parser.add_argument("--out", type=Path, help="directory for compiled test binaries (default: temporary folder)")
    parser.add_argument("--fuzz", type=int, default=1, metavar="SECONDS")
    parser.add_argument("--asan", action="store_true", help="include AddressSanitizer")
    args = parser.parse_args()
    if args.fuzz < 0:
        parser.error("--fuzz must be nonnegative")
    if args.out:
        run_suite(args, args.out.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix="spr-direct-core-") as tmp:
            run_suite(args, Path(tmp))


if __name__ == "__main__":
    main()
