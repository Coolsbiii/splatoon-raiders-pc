"""An endless wave buffer without samples starves its voice and nothing else (runtime/audren.c, runtime/audio_mixer.c).

advance_voice is run on such buffers, and sample_at on one without memory, as extracted from the sources. advance_voice
used to go round the buffer for ever with the renderer's lock held, which stops the sound and then the game. No game files.
"""
import argparse
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def function(source, declaration):
    start = source.index(declaration)
    end = position = source.index('{', start) + 1
    depth = 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end] + '\n'


MAIN = r'''
static AudrenWaveBuffer buffer(const void *data, uint64_t size, int end, int loop) {
    AudrenWaveBuffer b = {0};
    b.address = (uintptr_t)data, b.size = size, b.end = end, b.loop = (uint8_t)loop, b.loop_count = loop ? -1 : 0;
    return b;
}
int main(void) {
    int bad = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); bad = 1; } } while (0)
    static int16_t pcm[480];
    for (int i = 0; i < 480; i++) pcm[i] = 16384;
    static AudioRenderer r;
    static ServerVoice v;
    v.in.in_use = 1, v.in.sample_rate = 48000, v.in.pitch = 1, v.in.channel_count = 1, v.in.sample_format = FMT_PCM16;
    v.state = SV_STARTED;
    // 120 samples, then an endless buffer with an empty range: the first plays, the voice waits in the second
    v.buffers[0] = buffer(pcm, sizeof pcm, 120, 0), v.buffers[1] = buffer(pcm, sizeof pcm, 0, 1);
    v.valid[0] = v.valid[1] = 1;
    advance_voice(&r, &v, 0.005);
    CHECK(v.index == 1 && v.valid[1] && v.consumed == 1 && v.played == 120);
    // an endless buffer without memory: the same, and it reads as silence
    v.buffers[1] = buffer(NULL, sizeof pcm, 480, 1);
    advance_voice(&r, &v, 0.005);
    CHECK(v.index == 1 && v.valid[1] && v.offset == 0 && v.played == 120);
    Walk w = {.v = &v, .index = 1};
    memcpy(w.valid, v.valid, sizeof w.valid);
    CHECK(sample_at(&w, 0) == 0);
    // an endless buffer with samples still loops
    v.buffers[1] = buffer(pcm, sizeof pcm, 100, 1);
    advance_voice(&r, &v, 0.005);
    CHECK(v.index == 1 && v.offset == 40 && v.loops_done == 2 && v.played == 360);
    CHECK(sample_at(&w, 0) == 0.5f);
    printf("%s\n", bad ? "FAIL" : "PASS");
    return bad;
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cc', required=True)
    args = parser.parse_args()
    audren = (ROOT / 'runtime/audren.c').read_text(encoding='utf-8')
    mixer = (ROOT / 'runtime/audio_mixer.c').read_text(encoding='utf-8')
    source = '\n'.join([
        '#include <stdint.h>\n#include <stdio.h>\n#include <string.h>\n#include "audren.h"\n',
        function(audren, 'int audio_buffer_empty('), function(audren, 'static void skip_empty('),
        function(audren, 'static void advance_voice('),
        mixer[mixer.index('typedef struct { ServerVoice *v;'):mixer.index('static void walk_skip_empty(')], MAIN])
    with tempfile.TemporaryDirectory() as tmp:
        path, exe = Path(tmp) / 'test.c', Path(tmp) / 'test.exe'
        path.write_text(source, encoding='utf-8')
        subprocess.run([args.cc, '-std=gnu11', '-O1', '-I', str(ROOT / 'runtime'), str(path), '-o', str(exe)],
                       check=True, timeout=60)
        try:
            return subprocess.run([str(exe)], timeout=10).returncode
        except subprocess.TimeoutExpired:
            print('FAIL: advance_voice does not return')
            return 1


if __name__ == '__main__':
    raise SystemExit(main())
