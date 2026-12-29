"""Resolve the Raiders multiplayer button hooks in the ExeFS selected for recompilation.

The radio in the camp opens a page with Online Play and Local Play. Its scene reads the chosen button once
(0x2c027ac: 1 Online, 2 Local, 3 LAN Play, 4 back) and starts the connection for it. LAN Play stays hidden until L + R +
the left stick were held for three seconds; the game then also turns the word at +0x5a70 of its shared state from 1
(Local Play) to 2 (LAN Play). The set `raidersnet` sends two reads to runtime/raiders_net.c:
  - 0x2c027ac, the chosen button: Online and Local both become LAN Play, each over its own transport.
  - 0x30c449c, the word as the page opens: back to 1, so that the page always offers Online Play and Local Play.

The set `raidersnetwait` is about a session that runs. Its functions are checked for themselves, so the buttons stay when
only this part is unknown:
  - 0x27b5fc4, in the step that waits for everybody at the start of a raid: the count of game steps waited (+0x80), beside
    the most it may be in w8. The game gives up after 1200 steps (20 s) while the players load (+0x64 is 1) and after 600
    in the two states that follow. Loading for the first time on a PC can take longer than on the console.
  - 0x141a2d4, where the game ends a session: x1 points at the reason, which the player never gets to see.
"""

import hashlib

from module import Module
from patches import PatchError, Table, bl_word, patch_page
from raiders_mouse import routine_bounds, routine_words


SLOT = 0x410   # patch page +0x410..+0x44f (runtime/raiders_net.c)
SET = ('raidersnet', 'DKB_RAIDERS_NET_HOOK', 1)
FUNCTIONS = (
    (0x2C02660, 0x2A0, '60791d946f6ee955b998388065c77e0fe30c5f3779269f1294aea5f637109823'),
    (0x30C43A0, 0x140, 'f92617309ff7b693c7a6b3a03a62eb2f5904cc07da1eb070289ca9e957e943c4'),
)
HOOKS = (
    (0x2C027AC, 0xB9422008, SLOT + 0x00),  # ldr w8, [x0, #0x220]
    (0x30C449C, 0xB8696908, SLOT + 0x10),  # ldr w8, [x8, x9]
)

WAIT_SET = ('raidersnetwait', 'DKB_RAIDERS_NET_WAIT_HOOK', 1)
WAIT_FUNCTIONS = (
    (0x27B5EE0, 0x14A0, 'b039e052b06853467b4457438eee8c2e4e56e096b29610d60771238ae2206a63'),
    (0x141A240, 0x120, 'f4f1b0f70a357e84b7092428393fb7906b40f9989b304fc4146065d9de0f929d'),
)
WAIT_HOOKS = (
    (0x27B5FC4, 0xB9408269, SLOT + 0x20),  # ldr w9, [x19, #0x80]
    (0x141A2D4, 0xB940002A, SLOT + 0x30),  # ldr w10, [x1]
)


def resolve(target_main, mods):
    return table(target_main, mods, SET, FUNCTIONS, HOOKS, 'multiplayer page')


def resolve_wait(target_main, mods):
    return table(target_main, mods, WAIT_SET, WAIT_FUNCTIONS, WAIT_HOOKS, 'multiplayer session')


def table(target_main, mods, patch_set, functions, hooks, what):
    target = Module('main', target_main, 0)
    bounds = routine_bounds(target)
    for addr, size, digest in functions:
        if (bounds.get(addr) != addr + size
                or hashlib.sha256(routine_words(target, addr, addr + size)).hexdigest() != digest):
            raise PatchError(f'{addr:#x}: unexpected Raiders {what} routine')
    page = patch_page(mods)
    base = next(b for name, b, _ in mods if name == 'main')
    sites = {}
    for addr, original, slot in hooks:
        if target.word(addr) != original:
            raise PatchError(f'{addr:#x}: unexpected Raiders {what} instruction {target.word(addr):#010x}')
        sites[addr] = (0, [bl_word(base + addr, page + slot)], original)
    return Table([patch_set], {'main': sites}, page)
