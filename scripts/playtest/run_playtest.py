"""Run the Splatoon Raiders port unattended and write playtest/report.txt.

Three modes, all on a fresh profile folder (TOTK_PROFILE_DIR empty) and a deterministic clock
(TOTK_FIXED_STEP=1 + TOTK_REALTIME=1: game time is frames/60 in every run):

  route   runs scripts/playtest/raiders-route.txt from boot to the first mission with
          `--seconds S --shot final.png`, takes a series of small pictures along the way
          (TOTK_SHOTS) and writes report.txt: one row per route step with its game frame, world
          time, average fps and 95th-percentile frame time from the perf log. Exit 0 only when
          every event landed, no wait timed out and the final shot exists.
  probe   a short fs-traced run with no input, to list the files the game opens on each screen:
          `wait file <name>` lines are written against those names.
  pad     attaches a virtual gamepad (TOTK_TEST_PAD), records the input the game receives
          (TOTK_INPUT_RECORD) and checks the pad route lands.

Standard library only.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
ROUTE = HERE / 'raiders-route.txt'

# Wall-clock ceiling for one run; the route's --seconds is game time and lavapipe runs in slow motion.
RUN_TIMEOUT_S = 5400
# A wait line with no timeout falls back to the runtime's 60 s; the route names its own per line.

RE_FRAME = re.compile(r'^input: script frame (\d+)(?: at ([\d.]+) ms \(asked ([\d.]+)\))?'
                      r'(?: tick \d+ \(asked \d+\))?: (.*)$')
RE_WAIT = re.compile(r'^input: script frame (\d+): (wait .+?) (held|timed out)')
RE_DONE = re.compile(r'^input: script done at frame (\d+): (\d+) of (\d+) events landed')
RE_ENDED = re.compile(r'^input: script ended at frame (\d+): (\d+) of (\d+) events landed, (\d+) pending')
RE_WAITS = re.compile(r'^input: script waits: (\d+), (\d+) of them timed out')
RE_PERF = re.compile(r'^perf: frame (\d+): interval avg ([\d.]+) ms max ([\d.]+) ms \(([\d.]+) fps\)')
RE_FPS = re.compile(r'^fps: (\d+) frames in ([\d.]+) s \(([\d.]+) fps\)')
RE_BOOT = re.compile(r'^boot: frames (\d+) presented')
RE_WORLD = re.compile(r'^frame step: world clock starts at present (\d+), ([\d.]+) s after the guest started')
RE_SHOT = re.compile(r'^boot: shot (.+) \((\d+)x(\d+)\)')
# Scene packs the game opens (Pack/Scene/<name>): the proving trail of the route across screens.
RE_SCENE = re.compile(r'^fs\s+\S+\s+@\S+\s+rom content:/Pack/Scene/(\S+)')


def fresh_profile(path):
    if path.exists():
        shutil.rmtree(path)
    path.mkdir(parents=True)
    return path


def base_env(profile, extra=None):
    env = dict(os.environ)
    env.update({
        'TOTK_PROFILE_DIR': str(profile),
        'TOTK_FIXED_STEP': '1',
        'TOTK_REALTIME': '1',
        'TOTK_AUDIO': 'none',
        'TOTK_UPDATE_CHECK': '0',
        'TOTK_FPS_LIMIT': '60',
        'SPR_NO_UPDATE_CHECK': '1',
        'PYTHONIOENCODING': 'utf-8',
    })
    if extra:
        env.update({k: str(v) for k, v in extra.items()})
    return env


def run_game(install, name, out, args, env, timeout=RUN_TIMEOUT_S, input_script=None):
    """Start spr-recomp.exe in its install folder, capture stdio, copy the runtime's own log."""
    exe = install / ('spr-recomp.exe' if os.name == 'nt' else 'spr-recomp')
    if not exe.is_file():
        sys.exit(f'no executable at {exe}')
    stdio = out / f'{name}-stdio.log'
    if input_script is not None:
        env = dict(env, TOTK_INPUT_SCRIPT=str(input_script))
    cmd = [str(exe)] + [str(a) for a in args]
    print(f'[{name}] {" ".join(cmd)}', flush=True)
    t0 = time.monotonic()
    with open(stdio, 'wb') as f:
        try:
            proc = subprocess.run(cmd, cwd=str(install), env=env, stdout=f, stderr=subprocess.STDOUT,
                                  timeout=timeout)
            code = proc.returncode
        except subprocess.TimeoutExpired:
            code = 'timeout'
    wall = time.monotonic() - t0
    # The runtime keeps its own log next to the exe (logs/spr.log); take that copy for parsing.
    log_file = out / f'{name}-spr.log'
    src = install / 'logs' / 'spr.log'
    if src.is_file():
        shutil.copyfile(src, log_file)
    text = log_file.read_text(encoding='utf-8', errors='replace') if log_file.is_file() else \
        stdio.read_text(encoding='utf-8', errors='replace')
    print(f'[{name}] exit {code} after {wall:.0f} s, {len(text.splitlines())} log lines', flush=True)
    return code, text, wall


def frame_text(text):
    """Split a log into its interesting lines once; rt_log lines carry a '[host] ' prefix."""
    return [line[7:] if line.startswith('[host] ') else line for line in text.splitlines()]


def parse_perf(lines):
    """Perf windows from the log: [{frame, avg_ms, max_ms, fps}] plus the fps: summary lines."""
    windows = []
    for line in lines:
        m = RE_PERF.match(line)
        if m:
            windows.append({'frame': int(m.group(1)), 'avg_ms': float(m.group(2)),
                            'max_ms': float(m.group(3)), 'fps': float(m.group(4))})
    fps_lines = [m for m in (RE_FPS.match(l) for l in lines) if m]
    return windows, fps_lines


def p95_of(values):
    if not values:
        return None
    times = sorted(values)
    k = max(0, min(len(times) - 1, int(round(0.95 * (len(times) - 1)))))
    return round(times[k], 2)


def perf_for(windows, frame):
    """(fps of the latest window at or before frame, p95 of those windows' frame times) from the log."""
    upto = [w for w in windows if frame is None or w['frame'] <= frame]
    if not upto:
        return None, None
    return round(upto[-1]['fps'], 1), p95_of([w['avg_ms'] for w in upto])


def perf_overall(windows, fps_lines):
    if windows:
        avg = sum(w['fps'] for w in windows) / len(windows)
        p95 = p95_of([w['avg_ms'] for w in windows])
        worst = round(max(w['max_ms'] for w in windows), 2)
        return round(avg, 1), p95, worst, len(windows)
    if fps_lines:
        frames = sum(int(m.group(1)) for m in fps_lines)
        secs = sum(float(m.group(2)) for m in fps_lines)
        return round(frames / secs if secs else 0.0, 1), None, None, len(fps_lines)
    return None, None, None, 0


def parse_script(lines):
    """Landed events, waits and the summary lines the input script wrote."""
    landed = []
    waits = []
    done = ended = waits_summary = None
    for line in lines:
        m = RE_FRAME.match(line)
        if m:
            landed.append({'frame': int(m.group(1)), 'ms': float(m.group(2)) if m.group(2) else None,
                           'asked': float(m.group(3)) if m.group(3) else None, 'text': m.group(4)})
            continue
        m = RE_WAIT.match(line)
        if m:
            waits.append({'frame': int(m.group(1)), 'text': m.group(2), 'held': m.group(3) == 'held'})
            landed.append({'frame': int(m.group(1)), 'ms': None, 'asked': None,
                           'text': m.group(2), 'wait': m.group(3)})
            continue
        m = RE_DONE.match(line)
        if m:
            done = (int(m.group(1)), int(m.group(2)), int(m.group(3)))
            continue
        m = RE_ENDED.match(line)
        if m:
            ended = (int(m.group(1)), int(m.group(2)), int(m.group(3)), int(m.group(4)))
            continue
        m = RE_WAITS.match(line)
        if m:
            waits_summary = (int(m.group(1)), int(m.group(2)))
    return {'landed': landed, 'waits': waits, 'done': done, 'ended': ended, 'waits_summary': waits_summary}


def route_blocks(path):
    """[(step_name, [non-comment lines])] from the route file; a '# step' comment opens a block."""
    blocks, current, lines = [], None, []
    for raw in path.read_text(encoding='utf-8').splitlines():
        line = raw.strip()
        if line.startswith('#'):
            m = re.match(r'#\s*step\s*:?\s*(.+)', line)
            if m:
                if current is not None:
                    blocks.append((current, lines))
                current, lines = m.group(1).strip(), []
            continue
        if not line:
            continue
        lines.append(line)
    if current is not None:
        blocks.append((current, lines))
    return blocks


def report_row(step, frame, world_ms, fps_avg, p95, note):
    def fmt(v, spec=''):
        return '-' if v is None else format(v, spec)
    return '\t'.join([step, fmt(frame, 'd'), fmt(world_ms, '.1f'), fmt(fps_avg, '.1f'), fmt(p95, '.2f'), note])


def mode_route(install, out, args):
    route = Path(args.route).resolve()
    blocks = route_blocks(route)
    if not blocks:
        sys.exit(f'no "# step" blocks in {route}')
    seconds = args.seconds or default_seconds(route)
    profile = fresh_profile(out / 'profile')
    series_dir = out / 'series'
    shots_dir = out / 'shots'
    shots_dir.mkdir(parents=True, exist_ok=True)
    series_dir.mkdir(parents=True, exist_ok=True)
    # A frame every 10 s of world clock, 480x270: the pictures along the route without a rerun.
    env = base_env(profile, {
        'TOTK_INPUT': 'none',
        'TOTK_TRACE': 'fs,perf',
        'TOTK_SHOTS': f'w0-{seconds}:10',
        'TOTK_SHOTS_DIR': str(series_dir),
    })
    final = shots_dir / (args.name + '-final.png')
    code, text, wall = run_game(install, args.name, out, ['--seconds', seconds, '--shot', final,
                                                         '--profile', profile,
                                                         '--exefs', install / 'exefs',
                                                         '--romfs', install / 'romfs'], env,
                                timeout=args.timeout, input_script=route)
    lines = frame_text(text)
    script = parse_script(lines)
    perf_windows, fps_lines = parse_perf(lines)
    scenes = []
    for l in lines:
        m = RE_SCENE.match(l)
        if m and m.group(1) not in scenes:
            scenes.append(m.group(1))
    fps_avg, p95, worst, windows = perf_overall(perf_windows, fps_lines)
    boot = next((RE_BOOT.match(l) for l in lines if RE_BOOT.match(l)), None)
    world = next((RE_WORLD.match(l) for l in lines if RE_WORLD.match(l)), None)
    shot = next((RE_SHOT.match(l) for l in lines if RE_SHOT.match(l)), None)

    # One row per route block: match each expected event to its landing line in log order by kind.
    def route_key(line):
        t = line.split()
        return 'wait' if t[0] == 'wait' else (t[1] if len(t) > 1 else t[0])

    expected = [(name, line) for name, block_lines in blocks for line in block_lines]
    matched = {}
    pos = 0
    for name, line in expected:
        want = route_key(line)
        for j in range(pos, len(script['landed'])):
            ev = script['landed'][j]
            if ev['text'].split()[0] == want:
                matched.setdefault(name, []).append(ev)
                pos = j + 1
                break
    rows = []
    boot_frame = int(boot.group(1)) if boot else None
    rows.append(report_row('boot', 0, 0.0, fps_avg, p95,
                           f'frames presented {boot_frame}; world clock '
                           f'{"starts at present " + world.group(1) + " after " + world.group(2) + " s" if world else "not logged"}'))
    for name in dict.fromkeys(name for name, _ in blocks):
        evs = matched.get(name, [])
        if not evs:
            rows.append(report_row(name, None, None, None, None, 'no event landed'))
            continue
        first, last = evs[0], evs[-1]
        kinds = []
        for ev in evs:
            k = ev['text'].split()[0]
            if k not in kinds:
                kinds.append(k)
        wait_note = ''
        if 'wait' in first:
            wait_note = f'; wait {first.get("wait", "?")}: {first["text"]}'
        step_fps, step_p95 = perf_for(perf_windows, first['frame'])
        rows.append(report_row(name, first['frame'],
                               last['ms'] if last['ms'] is not None else last.get('asked'),
                               step_fps, step_p95,
                               f'{len(evs)} landed: {",".join(kinds)}{wait_note}'))
    # Copy the series picture at or before each step to shots/ under the step's name: named evidence
    # for every row without another run (a fixed-step present is one 60 Hz tick, like the script frame).
    series = sorted(int(p.stem[1:]) for p in series_dir.glob('f*.png') if p.stem[1:].isdigit())
    step_names = list(dict.fromkeys(name for name, _ in blocks))
    for i, name in enumerate(step_names, 1):
        evs = matched.get(name, [])
        if not evs or not series:
            continue
        before = [s for s in series if s <= evs[0]['frame']] or series[:1]
        src = series_dir / f'f{max(before):05d}.png'
        if src.is_file():
            shutil.copyfile(src, shots_dir / f'r{i:02d}-{name}.png')

    # Summary checks.
    problems = []
    if code != 0:
        problems.append(f'exit {code}')
    if script['ended'] is not None:
        _, landed_n, total_n, pending = script['ended']
        problems.append(f'script ended with {pending} pending ({landed_n}/{total_n} landed)')
    if script['done'] is None:
        problems.append('no script-done line')
    if script['waits_summary'] and script['waits_summary'][1]:
        problems.append(f'{script["waits_summary"][1]} waits timed out')
    if any(not w['held'] for w in script['waits']):
        problems.append('a wait timed out: ' + ', '.join(w['text'] for w in script['waits'] if not w['held']))
    if not shot:
        problems.append('no shot saved')
    elif not final.is_file() or final.stat().st_size == 0:
        problems.append(f'shot file missing or empty: {final}')
    if not any('Opening.pack' in s for s in scenes):
        problems.append('no Opening.pack scene in the fs trace: the route never left the boot menus')

    header = ('step\tgame_frame\tworld_ms\tfps_avg\tframetime_p95_ms\tnote\n'
              f'# run {args.name}: exit={code} wall={wall:.0f}s; perf windows={windows}; '
              f'worst window frame={worst if worst is not None else "-"} ms; '
              f'fps avg={fps_avg if fps_avg is not None else "-"}; '
              f'p95 of 60-frame window frame times={p95 if p95 is not None else "-"} ms\n'
              f'# scenes: {" > ".join(scenes) if scenes else "none"}\n'
              f'# script: {script["done"] or script["ended"] or "no summary"}; '
              f'waits: {script["waits_summary"] or "none"}\n')
    report = out / 'report.txt'
    with open(report, 'a', encoding='utf-8') as f:
        f.write(header + '\n'.join(rows) + '\n')
    print(header + '\n'.join(rows), flush=True)
    if problems:
        print('PLAYTEST FAILED: ' + '; '.join(problems), flush=True)
        return 1
    print(f'PLAYTEST PASSED: {len(blocks)} steps, {len(script["landed"])} events landed', flush=True)
    return 0


def default_seconds(route):
    """Rough end of the route in world seconds: the last @ms time plus a minute of margin."""
    top = 0.0
    for raw in route.read_text(encoding='utf-8').splitlines():
        m = re.match(r'\s*@([\d.]+)', raw)
        if m:
            top = max(top, float(m.group(1)) / 1000.0)
    return int(top + 60) if top else 120


def mode_probe(install, out, args):
    profile = fresh_profile(out / 'profile-probe')
    env = base_env(profile, {'TOTK_INPUT': 'none', 'TOTK_TRACE': 'fs,perf'})
    shot = out / 'shots' / '01-title.png'
    shot.parent.mkdir(parents=True, exist_ok=True)
    code, text, wall = run_game(install, 'probe', out, ['--seconds', args.seconds or 40, '--shot', shot,
                                                        '--profile', profile, '--exefs', install / 'exefs',
                                                        '--romfs', install / 'romfs'], env,
                                timeout=args.timeout)
    lines = frame_text(text)
    fs = [l for l in lines if l.startswith('fs ')]
    (out / 'fs-trace.txt').write_text('\n'.join(fs) + '\n', encoding='utf-8')
    print(f'PROBE: exit {code}, {len(lines)} log lines, {len(fs)} fs opens, shot={shot.is_file()}', flush=True)
    print('--- fs opens (first 300) ---')
    for l in fs[:300]:
        print(l)
    print('--- log tail (last 120 lines) ---')
    for l in lines[-120:]:
        print(l)
    return 0 if code == 0 and shot.is_file() else 1


def mode_pad(install, out, args):
    profile = fresh_profile(out / 'profile-pad')
    pad = args.pad or '0,0,12000,6000'   # right stick pushed: a pad that is not resting
    record = out / 'pad-record.txt'
    small = out / 'pad-script.txt'
    small.write_text('@2000 A 150\n@4000 LSTICK 0 30000 500\n@6000 B 120\n', encoding='utf-8')
    env = base_env(profile, {'TOTK_TEST_PAD': pad, 'TOTK_INPUT_RECORD': record, 'TOTK_TRACE': 'perf',
                             'TOTK_INPUT': 'none'})
    shot = out / 'shots' / 'pad.png'
    shot.parent.mkdir(parents=True, exist_ok=True)
    code, text, wall = run_game(install, 'pad', out, ['--seconds', args.seconds or 20, '--shot', shot,
                                                      '--profile', profile, '--exefs', install / 'exefs',
                                                      '--romfs', install / 'romfs'], env,
                                timeout=args.timeout, input_script=small)
    lines = frame_text(text)
    script = parse_script(lines)
    rec = record.read_text(encoding='utf-8', errors='replace') if record.is_file() else ''
    rec_lines = [l for l in rec.splitlines() if l.strip() and not l.startswith('#')]
    pad_log = [l for l in lines if 'gamepad' in l.lower() or 'input:' in l.lower()][:30]
    print(f'PAD: exit {code}, record lines={len(rec_lines)}, script={script["done"] or script["ended"]}', flush=True)
    for l in pad_log:
        print(l)
    for l in rec_lines[:40]:
        print('record:', l)
    ok = code == 0 and bool(rec_lines) and script['done'] is not None and script['done'][1] == script['done'][2]
    with open(out / 'report.txt', 'a', encoding='utf-8') as f:
        f.write(f'\n# pad run (TOTK_TEST_PAD={pad}, TOTK_INPUT_RECORD): exit={code}; '
                f'script={script["done"] or script["ended"]}; record lines={len(rec_lines)}\n')
        for l in rec_lines[:12]:
            f.write(f'# record: {l}\n')
    print('PAD PASSED' if ok else 'PAD FAILED', flush=True)
    return 0 if ok else 1


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--install', type=Path, required=True, help='the install folder (spr-recomp.exe)')
    ap.add_argument('--out', type=Path, required=True, help='folder for report.txt, shots and logs')
    ap.add_argument('--mode', choices=('route', 'probe', 'pad'), default='route')
    ap.add_argument('--route', type=Path, default=ROUTE)
    ap.add_argument('--name', default=None, help='name prefix for this run\'s logs and final shot')
    ap.add_argument('--seconds', type=float, help='game seconds for the run (default: the route\'s end + 60)')
    ap.add_argument('--timeout', type=float, default=RUN_TIMEOUT_S, help='wall-clock seconds the run may take')
    ap.add_argument('--pad', help='TOTK_TEST_PAD axes lx,ly,rx,ry (default 0,0,12000,6000)')
    args = ap.parse_args()
    args.install = args.install.resolve()
    args.out = args.out.resolve()
    args.out.mkdir(parents=True, exist_ok=True)
    args.name = args.name or args.mode
    if args.mode == 'probe':
        return mode_probe(args.install, args.out, args)
    if args.mode == 'pad':
        return mode_pad(args.install, args.out, args)
    return mode_route(args.install, args.out, args)


if __name__ == '__main__':
    sys.exit(main())
