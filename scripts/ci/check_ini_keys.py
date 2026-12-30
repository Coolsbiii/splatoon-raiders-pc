"""Check that every key in an spr.ini snippet is a key runtime/cfg.c knows, and in range.

Guards the shipped PC defaults (scripts/setup/spr-pc.ini): an unknown key only logs a line in the
game, and a bad value silently falls back to the default. Reads runtime/cfg.c as text: the keys
of known[] (diagnostics and optimisations) and of the metas[] table (menu settings, with their
default, value list or range). Standard library only.

    python scripts/ci/check_ini_keys.py scripts/setup/spr-pc.ini
"""
import re
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
CFG = REPO / 'runtime' / 'cfg.c'


def block(text, start):
    i = text.index(start)
    j = text.index('\n};', i)
    return text[i:j]


def meta_constraints(text):
    """{key: (default, constraint)} from metas[]."""
    out = {}
    body = block(text, 'static const CfgMeta metas[] = {')
    for m in re.finditer(r'\{\s*"([A-Z0-9_]+)"\s*,\s*"([^"]*)"\s*,\s*(NULL|"[^"]*")\s*,\s*(LIVE|RESTART)\s*\}', body):
        cons = None if m.group(3) == 'NULL' else m.group(3)[1:-1]
        out[m.group(1)] = (m.group(2), cons)
    return out


def known_keys(text):
    body = block(text, 'static const char *const known[] = {')
    return set(re.findall(r'"([A-Z0-9_]+)"', body))


def check_value(key, value, cons):
    if cons is None:
        return None
    if '|' in cons:
        allowed = cons.split('|')
        if value not in allowed:
            return f'{key} = {value}: not one of {", ".join(allowed)}'
        return None
    r = re.fullmatch(r'(-?\d+(?:\.\d+)?)\.\.(-?\d+(?:\.\d+)?)', cons)
    if r:
        try:
            v = float(value)
        except ValueError:
            return f'{key} = {value}: not a number'
        lo, hi = float(r.group(1)), float(r.group(2))
        if not (lo <= v <= hi):
            return f'{key} = {value}: outside {cons}'
    return None


def main():
    paths = [Path(a) for a in sys.argv[1:]] or [REPO / 'scripts' / 'setup' / 'spr-pc.ini']
    text = CFG.read_text(encoding='utf-8')
    metas = meta_constraints(text)
    known = known_keys(text) | set(metas)
    failed = 0
    checked = 0
    for path in paths:
        for n, raw in enumerate(path.read_text(encoding='utf-8').splitlines(), 1):
            line = raw.strip()
            if not line or line[0] in '#;[':
                continue
            if '=' not in line:
                print(f'{path}:{n}: no "=": {raw}')
                failed += 1
                continue
            key, value = [p.strip() for p in line.split('=', 1)]
            name = key.upper()
            if name.startswith('TOTK_'):
                name = name[5:]
            checked += 1
            if name not in known:
                print(f'{path}:{n}: unknown cfg key {key}')
                failed += 1
                continue
            if name in metas:
                problem = check_value(name, value, metas[name][1])
                if problem:
                    print(f'{path}:{n}: {problem}')
                    failed += 1
    print(f'checked {checked} keys in {len(paths)} ini file(s): ' + ('OK' if not failed else f'{failed} problem(s)'))
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
