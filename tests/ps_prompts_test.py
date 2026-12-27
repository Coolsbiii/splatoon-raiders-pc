"""tools/raiders_pc_prompts.py ps_binds: which controller button the PlayStation prompts show for each Switch button, as
runtime/input_map.c input_map_bind reads the bind_ lines. No game files. Run with .venv-py314 (compression.zstd,
fontTools)."""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
import raiders_pc_prompts as prompts


def face(ini):
    binds = prompts.ps_binds(ini)
    return [binds[b] for b in 'ABXY']


assert prompts.ps_binds(None) == prompts.PS_BINDS
assert face('') == ['south', 'east', 'west', 'north']
# The lines the Controls tab writes for cross and circle swapped (runtime/cfg_probe.c checks that it writes these).
assert face('bind_A = key:default, pad:east\nbind_B = key:default, pad:south\n') == ['east', 'south', 'west', 'north']
assert face('[input]\nTOTK_BIND_X="pad:R , key:q"\n') == ['south', 'east', 'r', 'north']
assert face('bind_A = pad:l\nbind_A = pad:r\n')[0] == 'r'               # the last line wins
assert face('bind_A = pad:l, pad:default')[0] == 'south'                # the defaults come first
assert face('bind_A = key:e')[0] is None and face('bind_A = none')[0] is None   # no controller button left
assert face('bind_A = pad:bogus, key:nokey')[0] == 'south'              # no valid entry: the defaults
assert face('bind_A = pad:bogus, pad:zl')[0] == 'zl'
assert face('bind_LSTICK_UP = key:w') == face('')

# The names and the defaults are those of runtime/input_map.c.
source = (ROOT / 'runtime/input_map.c').read_text(encoding='utf-8')
tables = {name: set(re.findall(r'"(\w+)"', re.sub(r'//.*', '', source.split(f'{name}[')[1].split('};')[0])))
          for name in ('pad_names', 'key_names')}
assert prompts.PS_PADS == tables['pad_names'], prompts.PS_PADS ^ tables['pad_names']
assert prompts.KEYS == tables['key_names'], prompts.KEYS ^ tables['key_names']
layout = re.search(r'XBOX_PADS DEFAULT_PADS\(B_(\w), B_(\w), B_(\w), B_(\w)\)', source).groups()
assert dict(zip(('south', 'east', 'west', 'north'), layout)) == {prompts.PS_BINDS[b]: b for b in 'ABXY'}

# Every controller button has a drawing (a letter needs the game's font, so a stand-in counts the labels).
class Labels:
    used = []

    def hole(self, pen, text, *_):
        self.used.append(text)


for pad in prompts.PS_PADS:
    pen = prompts.icons.RecordingPen()
    prompts.ps_icon(Labels(), pad, prompts.ROUND)(pen)
    assert pen.value, pad
assert sorted(Labels.used) == sorted(prompts.PS_LABELS.values())
print('ps_prompts_test: ok')
