"""Refuse files that look like game content, keys or generated game code.

Runs in CI on every push and pull request, and locally as the pre-commit hook
(.githooks/pre-commit). With no arguments it checks every tracked file; with
--staged it checks the files staged for the next commit.

Standard library only, so it runs before any environment is set up.
"""

import argparse
import base64
import re
import subprocess
import sys
from pathlib import Path

MAX_BYTES = 1024 * 1024

# Switch containers, executables and game data formats.
BLOCKED_SUFFIXES = {
    ".xci", ".xcz", ".nsp", ".nsz", ".nca", ".ncz", ".tik", ".cert",
    ".nso", ".nro", ".nrr", ".npdm", ".keys",
    ".bfres", ".bntx", ".bnsh", ".sarc", ".szs", ".zs", ".pack", ".byml",
    ".bgyml", ".msbt", ".bars", ".bwav", ".bfwav", ".bfstm", ".bfttf",
    ".bfotf", ".sharcb", ".webm", ".dkntex",
}

# ExeFS modules carry no extension; also refuse proprietary Steamworks / EOS files and credentials.
BLOCKED_NAMES = {
    "main", "sdk", "rtld", "subsdk0", "subsdk1", "main.npdm",
    "steam_appid.txt", "spr-steam-bridge", "spr-steam-bridge.exe",
    "steam_api64.dll", "libsteam_api.so", "libsteam_api.dylib",
}
# eos_bridge.h is this project's own GPL header; every other eos_*.h is Epic's proprietary SDK header.
# eos_config.example.ini is the empty template; any other eos_config* file (e.g. eos_config.ini, .bak) is blocked.
BLOCKED_NAME_RE = re.compile(
    r"^(((lib)?steam_api.*|steamclient.*|spr-steam-bridge.*|isteam.*\.h)|"
    r"eos_(?!bridge\.h$).*\.h|eos_config(?!\.example\.ini$).*|(lib)?EOSSDK-.*|spr-eos-bridge.*)$",
    re.IGNORECASE,
)
EOS_SECRET_LINE = re.compile(
    r"^[ \t]*(product_id|sandbox_id|deployment_id|client_id|client_secret|encryption_key)[ \t]*=[ \t]*\S+",
    re.IGNORECASE | re.MULTILINE,
)

# The same names with a filled-in value in any file that can hold settings or notes: Epic's values are 20 characters or more,
# and a template has <...>, spaces or nothing there.
EOS_SECRET_ANYWHERE = re.compile(
    r"\b(product_?id|sandbox_?id|deployment_?id|client_?id|client_?secret|encryption_?key)\b[\"'`*]*[ \t]*[:=][ \t]*[\"'`*]*"
    r"(?=[A-Za-z0-9+/_-]*[0-9])[A-Za-z0-9+/_-]{20,}",
    re.IGNORECASE,
)
# An invitation to a direct connection (runtime/direct/direct_invite.h): it names the host's address and lets somebody in.
INVITATION = re.compile(rb"(?=SPRD1-([A-Za-z0-9_-]{104}))")
# What stands between the pieces of one that is wrapped over lines, quoted, commented or split into several strings. The
# zero is for UTF-16.
INVITATION_GAPS = b" \t\r\n\0\"'`\\+,>*#/|()"
# The game keeps the player's address there (lan_direct_bridge.c); the .tmp is a save that was cut off.
ADDRESS_FILE = re.compile(r"local\.txt(\..*\.tmp)?", re.IGNORECASE)
SOURCE_SUFFIXES = {".c", ".cc", ".cpp", ".cs", ".h", ".hpp", ".inc", ".js", ".m", ".mm", ".py"}

# Written by the code generator into every file it emits.
GENERATED_MARKER = "TOTK_RECOMP_" + "GENERATED_FROM_GAME_CODE"

# A prod.keys / title.keys line: name containing key, kek or seed, then hex.
KEY_LINE = re.compile(
    r"^\s*[A-Za-z0-9_]*(key|kek|seed)[A-Za-z0-9_]*\s*=\s*[0-9A-Fa-f]{32,}\s*$",
    re.MULTILINE,
)


def has_invitation(data: bytes) -> bool:
    if any(len(set(m[1])) > 1 for m in INVITATION.finditer(data)):   # not a placeholder such as SPRD1-xxxx
        return True
    # Without the gaps ordinary words run together too, so the first bytes must be those of an invitation: version 1, a
    # number from 1 to 127, kind 1 or 2, 0.
    for m in INVITATION.finditer(data.translate(None, INVITATION_GAPS)):
        version, number, kind, zero = base64.urlsafe_b64decode(m[1][:8])[:4]
        if version == 1 and 1 <= number <= 127 and kind in (1, 2) and not zero:
            return True
    return False


def list_files(staged: bool) -> list[Path]:
    if staged:
        cmd = ["git", "diff", "--cached", "--name-only", "--diff-filter=ACMR", "-z"]
    else:
        # Tracked files plus untracked ones that are not ignored: everything a commit could pick up.
        cmd = ["git", "ls-files", "-z", "--cached", "--others", "--exclude-standard"]
    out = subprocess.run(cmd, check=True, capture_output=True).stdout
    return [Path(p) for p in out.decode("utf-8").split("\0") if p]


def problems_for(path: Path, allow_large: bool = False, *, staged: bool = False) -> list[str]:
    """allow_large: files over MAX_BYTES (toolchain binaries in a release folder) are checked for the generated marker
    only, not refused. staged reads the index blob, even when the working file is missing or different."""
    found = []
    if path.suffix.lower() in BLOCKED_SUFFIXES:
        found.append(f"blocked file type {path.suffix}")
    if path.name.lower() in BLOCKED_NAMES or BLOCKED_NAME_RE.match(path.name):
        found.append("blocked executable or proprietary SDK file name")
    if [part.lower() for part in path.parts[-3:-1]] == ["net", "direct"] and ADDRESS_FILE.fullmatch(path.name):
        found.append("a player's own internet address")
    if staged:
        revision = f":{path.as_posix()}"
        size = int(subprocess.run(["git", "cat-file", "-s", revision], check=True, capture_output=True).stdout)
    else:
        if not path.is_file():
            return found
        size = path.stat().st_size
    if size > MAX_BYTES and not allow_large:
        found.append(f"{size // 1024} KiB, over the {MAX_BYTES // 1024} KiB limit")
        return found
    data = (subprocess.run(["git", "cat-file", "blob", revision], check=True, capture_output=True).stdout
            if staged else path.read_bytes())
    if GENERATED_MARKER.encode() in data:
        found.append("generated from game code")
    if size > MAX_BYTES:
        return found
    if KEY_LINE.search(data.decode("utf-8", errors="ignore")):
        found.append("contains a key in prod.keys format")
    if has_invitation(data):
        found.append("contains an invitation to a direct connection")
    if path.suffix.lower() not in SOURCE_SUFFIXES and EOS_SECRET_ANYWHERE.search(data.decode("utf-8", errors="ignore")):
        found.append("contains the credentials of an Epic product")
    if path.name.lower() == "eos_config.example.ini" and EOS_SECRET_LINE.search(data.decode("utf-8", errors="ignore")):
        found.append("eos_config.example.ini must not contain populated credentials")
    return found


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--staged", action="store_true", help="check staged files only")
    args = parser.parse_args()

    failed = False
    for path in list_files(args.staged):
        for problem in problems_for(path, staged=args.staged):
            print(f"{path}: {problem}")
            failed = True
    if failed:
        print("\nGame content, keys and generated game code never go into the repository.")
        print("See CONTRIBUTING.md.")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
