"""Fetch the Splatoon Raiders update 65536 dump into loose ExeFS and RomFS folders.

The dump is the archive.org item sr-ns-2 ("SR ns2.zip", 27 GB): the base game and update 65536
laid out as "SR ROM/base/{exefs,romfs}" and "SR ROM/updates/<version>/{exefs,romfs}". The update's
RomFS is the complete merged tree (base laid over with the update, ~46,350 files), so only the
update's folders are extracted. The zip is read over HTTP range requests and never stored whole,
which is what makes a 27 GB dump fit a CI runner.

archive.org's servers are unreliable: the same file has come down at 2 MB/s and at 0.5 MB/s on
different runs (and timed out past 3 hours once). This reader therefore probes every workable
archive.org server at start, reads blocks ahead on worker threads and, when the best server is
slow to answer a block, asks the others in parallel and keeps the first complete reply.

The extracted ExeFS is checked against tools/data/expected-raiders.json (the tested update 65536):
a dump of another version fails closed instead of building something that boots to the wrong hooks.

Standard library only. Run from the repository root:

    python scripts/ci/fetch_dump.py --out C:\\dump
    python scripts/ci/fetch_dump.py --zip local-ns2.zip --out C:\\dump
    python scripts/ci/fetch_dump.py --list          # show what the zip holds, extract nothing
"""
import argparse
import collections
import concurrent.futures
import hashlib
import io
import json
import os
import queue
import re
import sys
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
import zipfile
from pathlib import Path

DEFAULT_URL = 'https://archive.org/download/sr-ns-2/SR%20ns2.zip'
EXPECTED = Path(__file__).resolve().parents[2] / 'tools' / 'data' / 'expected-raiders.json'
EXEFS_FILES = ('main', 'main.npdm', 'rtld', 'sdk', 'subsdk0')
BLOCK = 16 << 20            # HTTP range read size: 13 GB is about 840 requests
BLOCKS_KEPT = 24            # 384 MiB of zip data in memory at most
WORKERS = 12                # concurrent block reads: archive.org gives each connection well under 1 MB/s
HEDGE_S = 10.0              # ask the next server when a block has not come back after this
RETRIES = 5
CHUNK = 2 << 20
MIN_ROMFS_FILES = 1000      # a RomFS with fewer entries than this is not the game tree: fail closed
MAX_NAME = 400              # longest relative path accepted from the zip
USER_AGENT = 'spr-dump-fetch/1.1 (github.com/Coolsbiii/splatoon-raiders-pc)'
# Other archive.org storage nodes that hold the same item (item metadata: workable_servers).
OTHER_HOSTS = ('ia800702.us.archive.org', 'ia600702.us.archive.org')

UPDATE_RE = re.compile(r'^(?P<prefix>.*?)updates/(?P<ver>\d+)/exefs/main\.npdm$', re.IGNORECASE)
BASE_RE = re.compile(r'^(?P<prefix>.*?)base/exefs/main\.npdm$', re.IGNORECASE)


class HttpRangeFile(io.RawIOBase):
    """Seekable read-only remote file over HTTP Range requests, through the fastest of the
    archive.org storage nodes, in fixed-size cached blocks read ahead on worker threads."""

    def __init__(self, url, block=BLOCK, keep=BLOCKS_KEPT, probe=True):
        super().__init__()
        self.block, self.keep = block, keep
        self._pos = 0
        self._cache = collections.OrderedDict()
        self._inflight = {}
        self._lock = threading.Lock()
        self._stats = {}
        self._pool = concurrent.futures.ThreadPoolExecutor(max_workers=WORKERS, thread_name_prefix='range')
        self.requests = 0
        self.bytes_fetched = 0
        self.size = self._probe(url)
        if probe:
            self._sample()

    def close(self):
        self._pool.shutdown(wait=False, cancel_futures=True)
        super().close()

    def _probe(self, url):
        req = urllib.request.Request(url, headers={'Range': 'bytes=0-0', 'User-Agent': USER_AGENT})
        with urllib.request.urlopen(req, timeout=60) as r:
            resolved = r.geturl()
            cr = r.headers.get('Content-Range', '')
            r.read(1)
        m = re.match(r'bytes \d+-\d+/(\d+)', cr)
        if not m:
            raise IOError(f'server gave no Content-Range (got {cr!r}); it may not serve ranges')
        path = urllib.parse.urlsplit(resolved).path
        cands = [resolved]
        for host in OTHER_HOSTS:
            u = f'https://{host}{path}'
            if u not in cands:
                cands.append(u)
        self._stats = {u: {'speed': 0.0, 'inflight': 0, 'ok': 0, 'bytes': 0} for u in cands}
        return int(m.group(1))

    def _sample(self):
        """One timed 8 MiB read per server: the fastest is used first and every server is
        known to answer before the 13 GB run relies on it."""
        n = min(self.size, 8 << 20)
        for u in list(self._stats):
            t0 = time.monotonic()
            try:
                self._fetch_one(u, 0, n - 1)
                dt = max(0.05, time.monotonic() - t0)
                sp = (n / 1e6) / dt
                self._stats[u]['speed'] = sp
                self._stats[u]['ok'] = 1
                self._stats[u]['bytes'] = n
                print(f'  node {urllib.parse.urlsplit(u).hostname}: {sp:.1f} MB/s', flush=True)
            except Exception as e:  # noqa: BLE001
                print(f'  node {urllib.parse.urlsplit(u).hostname}: failed ({e})', flush=True)
        if not any(s['ok'] for s in self._stats.values()):
            raise IOError('no archive.org node answered the range probe')
        self.requests += len([s for s in self._stats.values() if s['ok']])
        self.bytes_fetched += sum(s['bytes'] for s in self._stats.values())

    def _fetch_one(self, url, start, end):
        req = urllib.request.Request(url, headers={
            'Range': f'bytes={start}-{end}', 'User-Agent': USER_AGENT})
        with urllib.request.urlopen(req, timeout=90) as r:
            data = r.read()
        if len(data) != end - start + 1:
            raise IOError(f'short read: {len(data)} of {end - start + 1} bytes')
        return data

    def _get(self, start, end):
        """bytes start..end inclusive. The best server is asked first; if it has not answered
        within HEDGE_S the others are asked too and the first complete reply wins, so one slow
        server cannot stall the forward-only extraction behind it."""
        last = None
        for attempt in range(RETRIES):
            with self._lock:
                live = [u for u, s in self._stats.items() if s['ok']]
                if not live:
                    live = list(self._stats)
                live.sort(key=lambda u: (self._stats[u]['inflight'], -self._stats[u]['speed']))
                for u in live:
                    self._stats[u]['inflight'] += 1
            results = queue.Queue()

            def worker(url):
                t0 = time.monotonic()
                data = err = None
                try:
                    data = self._fetch_one(url, start, end)
                except Exception as e:  # noqa: BLE001 - the racing loop handles failures
                    err = e
                dt = max(0.05, time.monotonic() - t0)
                with self._lock:
                    s = self._stats[url]
                    s['inflight'] -= 1
                    if err is None:
                        s['speed'] = 0.6 * s['speed'] + 0.4 * (len(data) / 1e6) / dt
                        s['ok'] += 1
                        s['bytes'] += len(data)
                        self.requests += 1
                        self.bytes_fetched += len(data)
                    else:
                        s['ok'] = max(0, s['ok'] - 1)
                results.put((url, data, err))

            def launch(url):
                threading.Thread(target=worker, args=(url,), daemon=True, name='range-req').start()

            launch(live[0])
            back = 1
            next_hedge = time.monotonic() + HEDGE_S
            pending = 1
            errors = []
            while True:
                now = time.monotonic()
                if back < len(live) and (now >= next_hedge or pending == 0):
                    launch(live[back])
                    back += 1
                    pending += 1
                    next_hedge = now + HEDGE_S
                try:
                    url, data, err = results.get(timeout=0.25)
                except queue.Empty:
                    continue
                pending -= 1
                if err is None:
                    return data
                errors.append(f'{urllib.parse.urlsplit(url).hostname}: {err}')
                if pending == 0 and back >= len(live):
                    break
            last = '; '.join(errors) if errors else 'no server answered'
            time.sleep(min(20, 2 ** attempt))
        raise IOError(f'range {start}-{end} failed after {RETRIES} rounds: {last}')

    def _future(self, index):
        fut = self._inflight.get(index)
        if fut is None:
            start = index * self.block
            end = min(self.size, start + self.block) - 1
            fut = self._pool.submit(self._get, start, end)
            self._inflight[index] = fut
        return fut

    def _block(self, index):
        data = self._cache.get(index)
        if data is not None:
            self._cache.move_to_end(index)
            return data
        fut = self._future(index)
        data = fut.result()
        self._inflight.pop(index, None)
        self._cache[index] = data
        if len(self._cache) > self.keep:
            self._cache.popitem(last=False)
        for ahead in range(index + 1, index + 1 + WORKERS):
            if ahead * self.block < self.size and ahead not in self._cache and ahead not in self._inflight:
                self._future(ahead)
        for old in [k for k in self._inflight if k < index - 1]:
            self._inflight.pop(old, None)
        return data

    def readable(self):
        return True

    def seekable(self):
        return True

    def tell(self):
        return self._pos

    def seek(self, offset, whence=io.SEEK_SET):
        if whence == io.SEEK_SET:
            pos = offset
        elif whence == io.SEEK_CUR:
            pos = self._pos + offset
        elif whence == io.SEEK_END:
            pos = self.size + offset
        else:
            raise ValueError(f'bad whence {whence}')
        if pos < 0:
            raise ValueError('negative seek')
        self._pos = pos
        return pos

    def read(self, n=-1):
        if n is None or n < 0:
            n = self.size - self._pos
        n = max(0, min(n, self.size - self._pos))
        out = bytearray()
        while n > 0:
            index, off = divmod(self._pos, self.block)
            blk = self._block(index)
            take = min(n, len(blk) - off)
            if take <= 0:
                break
            out += blk[off:off + take]
            self._pos += take
            n -= take
        return bytes(out)


def norm(name):
    return name.replace('\\', '/')


def safe_rel(rest):
    """Relative path under the extraction root, or None when it could escape it."""
    parts = [p for p in rest.split('/') if p not in ('', '.')]
    if not parts or any(p == '..' for p in parts) or len(rest) > MAX_NAME:
        return None
    return Path(*parts)


def find_sources(names):
    """(base_prefix, [(prefix, version), ...]) from the zip's entry names."""
    base_prefix, updates = None, []
    for name in names:
        n = norm(name)
        m = UPDATE_RE.match(n)
        if m:
            updates.append((m.group('prefix'), int(m.group('ver'))))
            continue
        m = BASE_RE.match(n)
        if m and base_prefix is None:
            base_prefix = m.group('prefix')
    updates.sort(key=lambda t: t[1], reverse=True)
    return base_prefix, updates


def exefs_hashes(folder):
    out = {}
    for name in EXEFS_FILES:
        h = hashlib.sha256()
        with open(Path(folder) / name, 'rb') as f:
            for chunk in iter(lambda: f.read(CHUNK), b''):
                h.update(chunk)
        out[name] = h.hexdigest()
    return out


def extract_tree(zf, prefix, out_dir, progress):
    """Every file under prefix into out_dir; a file already there at its size is kept.

    Entries are extracted in local-header order (header_offset), which is how they sit in the
    archive, so the range reader reads the zip forward and each block is fetched once.
    """
    target = Path(out_dir)
    files = 0
    bytes_out = 0
    skipped = 0
    todo = []
    for info in zf.infolist():
        name = norm(info.filename)
        if info.is_dir() or not name.startswith(prefix):
            continue
        rel = safe_rel(name[len(prefix):])
        if rel is None:
            continue
        todo.append((info.header_offset, info, rel))
    todo.sort(key=lambda t: t[0])
    for _, info, rel in todo:
        dest = target / rel
        if dest.is_file() and dest.stat().st_size == info.file_size:
            skipped += 1
            files += 1
            continue
        dest.parent.mkdir(parents=True, exist_ok=True)
        part = dest.with_name(dest.name + '.part')
        with zf.open(info) as src, open(part, 'wb') as dst:
            while True:
                buf = src.read(CHUNK)
                if not buf:
                    break
                dst.write(buf)
        if part.stat().st_size != info.file_size:
            got = part.stat().st_size
            part.unlink(missing_ok=True)
            raise IOError(f'{norm(info.filename)}: wrote {got} of {info.file_size} bytes')
        os.replace(part, dest)
        files += 1
        bytes_out += info.file_size
        progress(files, info.file_size)
    return files, bytes_out, skipped


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--url', default=DEFAULT_URL, help='the zip over https (archive.org default)')
    ap.add_argument('--zip', type=Path, help='a local copy of SR ns2.zip instead of the URL')
    ap.add_argument('--out', type=Path, help='output folder: <out>/exefs and <out>/romfs')
    ap.add_argument('--expected', type=Path, default=EXPECTED, help='expected-raiders.json (default: tools/data)')
    ap.add_argument('--allow-unverified', action='store_true', help='accept an ExeFS that matches no known version')
    ap.add_argument('--block-mb', type=int, default=BLOCK >> 20, help='HTTP range read size in MiB (default 32)')
    ap.add_argument('--list', action='store_true', help='print the update and base tree found and exit')
    args = ap.parse_args()
    if not args.list and not args.out:
        ap.error('--out is needed unless --list is given')

    expected = json.loads(args.expected.read_text(encoding='utf-8')) if args.expected.is_file() else None
    remote = None if args.zip else HttpRangeFile(args.url, block=max(1, args.block_mb) << 20)
    source = zipfile.ZipFile(args.zip if args.zip else remote)
    with source as zf:
        names = [i.filename for i in zf.infolist()]
        base_prefix, updates = find_sources(names)
        print(f'zip: {len(names)} entries; base prefix: {base_prefix!r}; updates: '
              f'{[v for _, v in updates]}', flush=True)
        if not updates and not base_prefix:
            sys.exit('no base/exefs or updates/<ver>/exefs tree in the zip; it is not the Raiders dump')
        want = int(expected['title_version']) if expected else None
        chosen = next(((p, v) for p, v in updates if v == want), updates[0] if updates else None)
        if args.list:
            for prefix, ver in updates[:5]:
                n = sum(1 for i in zf.infolist()
                        if norm(i.filename).startswith(f'{prefix}updates/{ver}/romfs/') and not i.is_dir())
                print(f'  update {ver}: {prefix}updates/{ver}/romfs -> {n} files')
            if base_prefix:
                n = sum(1 for i in zf.infolist()
                        if norm(i.filename).startswith(f'{base_prefix}base/romfs/') and not i.is_dir())
                print(f'  base: {base_prefix}base/romfs -> {n} files')
            return

        out = args.out
        out.mkdir(parents=True, exist_ok=True)
        t0 = time.monotonic()
        counted = {'files': 0, 'bytes': 0, 'since': t0, 'shown': 0}

        def progress(files, size):
            counted['files'] += 1
            counted['bytes'] += size
            if counted['files'] - counted['shown'] >= 1000:
                dt = time.monotonic() - counted['since']
                print(f'  {counted["files"]} files, {counted["bytes"] / 2**20:.0f} MiB, '
                      f'{time.monotonic() - t0:.0f} s elapsed ({dt:.0f} s since last)', flush=True)
                counted['since'] = time.monotonic()
                counted['shown'] = counted['files']

        results = []
        tried = []
        verified = False
        if chosen:
            prefix, ver = chosen
            exefs_prefix = f'{prefix}updates/{ver}/exefs/'
            romfs_prefix = f'{prefix}updates/{ver}/romfs/'
            n = sum(1 for i in zf.infolist() if norm(i.filename).startswith(romfs_prefix) and not i.is_dir())
            print(f'update {ver}: exefs {exefs_prefix!r}, romfs {romfs_prefix!r} ({n} files)', flush=True)
            if n >= MIN_ROMFS_FILES:
                print('extracting ExeFS...', flush=True)
                files, _, _ = extract_tree(zf, exefs_prefix, out / 'exefs', progress)
                if files != len(EXEFS_FILES):
                    sys.exit(f'ExeFS has {files} files, expected {len(EXEFS_FILES)}')
                hashes = exefs_hashes(out / 'exefs')
                if expected and not args.allow_unverified:
                    want_h = expected['exefs_sha256']
                    if hashes != {k: want_h.get(k) for k in want_h}:
                        print(f'ExeFS of update {ver} does not match {args.expected}', file=sys.stderr)
                        for k in EXEFS_FILES:
                            print(f'  {k}: {hashes.get(k)} (want {want_h.get(k)})', file=sys.stderr)
                        if tried:
                            print('earlier candidates: ' + '; '.join(tried), file=sys.stderr)
                        sys.exit('exe hash mismatch: this is not update 65536; pass --allow-unverified to build it anyway')
                    verified = True
                print('extracting RomFS (resumable; already-extracted files are kept)...', flush=True)
                rfiles, rbytes, skipped = extract_tree(zf, romfs_prefix, out / 'romfs', progress)
                if rfiles < MIN_ROMFS_FILES:
                    sys.exit(f'RomFS has only {rfiles} files: the zip does not hold the update tree')
                manifest = {
                    'source': str(args.zip) if args.zip else args.url,
                    'base_prefix': base_prefix,
                    'update_version': ver,
                    'exefs_prefix': exefs_prefix, 'romfs_prefix': romfs_prefix,
                    'exefs_sha256': hashes, 'romfs_files': rfiles,
                    'romfs_bytes_written': rbytes, 'resumed_files': skipped,
                    'seconds': round(time.monotonic() - t0, 1),
                }
                results.append(manifest)
            else:
                tried.append(f'{prefix}updates/{ver}/romfs: {n} files')
        if not results and base_prefix:
            print('no complete update RomFS: extracting the base tree, then layering updates over it', flush=True)
            extract_tree(zf, f'{base_prefix}base/exefs/', out / 'exefs', progress)
            extract_tree(zf, f'{base_prefix}base/romfs/', out / 'romfs', progress)
            for prefix, ver in reversed(updates):
                extract_tree(zf, f'{prefix}updates/{ver}/romfs/', out / 'romfs', progress)
            hashes = exefs_hashes(out / 'exefs')
            results.append({'source': str(args.zip) if args.zip else args.url, 'base_prefix': base_prefix,
                            'update_version': None, 'exefs_sha256': hashes,
                            'romfs_files': sum(1 for _ in (out / 'romfs').rglob('*') if _.is_file())})
        if not results:
            sys.exit('nothing extracted; tried: ' + '; '.join(tried))

        manifest = results[0]
        (out / 'dump.json').write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8')
        shader = (out / 'romfs' / 'Shader').is_dir()
        if remote is not None:
            print(f'http range: {remote.requests} requests, {remote.bytes_fetched / 2**30:.2f} GiB fetched, '
                  f'block {remote.block >> 20} MiB', flush=True)
            for u, s in remote._stats.items():
                print(f'  node {urllib.parse.urlsplit(u).hostname}: {s["ok"]} blocks, last speed {s["speed"]:.1f} MB/s', flush=True)
        print(f'extracted: exefs={manifest["exefs_sha256"]}')
        print(f'romfs: {manifest["romfs_files"]} files, Shader dir present={shader}, '
              f'{time.monotonic() - t0:.0f} s total', flush=True)
        if not shader:
            sys.exit('extracted RomFS has no Shader directory: not the game tree')

        if expected and not verified:
            want_hashes = expected['exefs_sha256']
            got = manifest['exefs_sha256']
            if got != {k: want_hashes.get(k) for k in want_hashes}:
                print('ExeFS SHA-256 does not match ' + str(args.expected), file=sys.stderr)
                for k in EXEFS_FILES:
                    print(f'  {k}: {got.get(k)} (want {want_hashes.get(k)})', file=sys.stderr)
                if not args.allow_unverified:
                    sys.exit('exe hash mismatch: this is not update 65536; pass --allow-unverified to build it anyway')
                print('warning: continuing with an unverified ExeFS (experimental version)', file=sys.stderr)
            else:
                print(f'ExeFS verified against {expected.get("display_version", "expected")}', flush=True)
    if remote is not None:
        remote.close()


if __name__ == '__main__':
    main()
