// SPDX-License-Identifier: GPL-2.0-or-later
// The real stream producer with a counted PCM source and a wrapping mixer ring.
#include "../snd_native_new.cpp"
#include <cassert>

static snd_stream_t file;
static int opens, channels, capacity;
static uint64_t played, written;
static short pcm[48000 * 2];

void S_CodecCloseStream(snd_stream_t *) {}
snd_stream_t *S_CodecOpenStream(const char *) {
    ++opens;
    file.pos = 0;
    return &file;
}
int S_CodecReadStream(snd_stream_t *s, int bytes, void *out) {
    const int n = Q_min(s->length - s->pos, bytes / (2 * channels));
    for (int i = 0; i < n * channels; ++i) ((short *)out)[i] = (short)(s->pos * channels + i);
    s->pos += n;
    return n * channels * 2;
}
short *MacSnd_SoundData(int) { return pcm; }
short *MacSnd_StreamBuffer(int, int *space) {
    const int at = written % capacity;
    *space = Q_min(capacity - 48 - (int)(written - played), capacity - at);
    return *space ? pcm + at * channels : nullptr;
}
void MacSnd_StreamCommit(int, int frames) { written += frames; }
void MacSnd_StreamEnd(int) {}
int MacSnd_Position(int) { abort(); }
unsigned long long MacSnd_StreamPlayed(int) { return played; }

// A full command ring rejects voice 0. Other starts have yet to reach the mixer.
static unsigned long long startTimes[4];
static int probeReads;
unsigned long long MacSnd_StartTime(int voice) { ++probeReads; return startTimes[voice]; }
int MacSnd_Status(int voice) {
    const int states[] = {MACSND_STOPPED, MACSND_PLAYING, MACSND_PAUSED, MACSND_STOPPED};
    if (voice == 3) startTimes[3] = 150; // the mixer just published a short sound
    return states[voice];
}
void MacSnd_GetStats(macSndStats_t *stats) { stats->latency = 0; }

static void probe() {
    for (int i = 0; i < NATIVE_CHANNELS; ++i) S_NATIVE_InitChannel(i, NATIVE_KIND_2D);
    s_timebase.numer = s_timebase.denom = 1;
    for (int i = 0; i < 4; ++i) native.chan[i].iRequestTime = 100;
    native.probePending = true;
    S_NATIVE_Probe();
    assert(!native.chan[0].iRequestTime && native.probePending && native.numProbes == 1);
    startTimes[1] = startTimes[2] = 200;
    S_NATIVE_Probe();
    assert(!native.probePending && native.numProbes == 3);
    S_NATIVE_Probe();
    assert(probeReads == 8);
}

static void check(int rate, int chans, int offset, int loop, int count, int frames = 4097) {
    native_channel c = {};
    auto& s = c.stream;
    opens = played = written = 0;
    file.length = frames;
    s.pCodec = S_CodecOpenStream("");
    s.iRate = rate;
    s.iChannels = channels = chans;
    s.iWidth = 2;
    s.iFrames = frames;
    s.iSound = s.iPass = 1;
    s.iRingFrames = capacity = (int)(rate * NATIVE_STREAM_SECONDS);
    c.iLoopStart = loop;
    c.iLoopCount = count;
    S_NATIVE_SkipStream(&s, offset);
    s.segments[s.iNumSeg++] = {0, s.iFilePos, 0};
    const int end = count ? frames - offset + (count - 1) * (frames - loop) : capacity * 3;
    for (int i = 0; i < end; ++i) {
        if (i % 128 == 0) S_NATIVE_FillStream(&c, NATIVE_STREAM_STEP);
        const int pos = offset + i < frames ? offset + i : loop + (offset + i - frames) % (frames - loop);
        assert(written > played && S_NATIVE_StreamPosition(&c) == (unsigned)pos);
        for (int j = 0; j < channels; ++j)
            assert(pcm[played % capacity * channels + j] == (short)(pos * channels + j));
        ++played;
    }
    if (count) {
        S_NATIVE_FillStream(&c, NATIVE_STREAM_STEP);
        assert(s.bEnded && written == played && S_NATIVE_StreamPosition(&c) == (unsigned)frames);
    }
    if (frames - loop <= capacity / 2) assert(opens == (offset > loop && count != 1 ? 2 : 1));
}

// A changed loop point starts at the producer's next pass. Many tiny, different runs
// ahead of a stationary listener must pause the producer instead of evicting live data.
static void changeLoop() {
    native_channel c = {};
    auto& s = c.stream;
    opens = played = written = 0;
    file.length = s.iFrames = 4097;
    s.pCodec = S_CodecOpenStream("");
    s.iChannels = channels = 1;
    s.iWidth = 2;
    s.iSound = s.iPass = 1;
    s.iRingFrames = capacity = 24000;
    S_NATIVE_SkipStream(&s, 4077);
    s.segments[s.iNumSeg++] = {0, s.iFilePos, 0};
    for (int i = 0; i < NATIVE_STREAM_SEGMENTS; ++i) {
        c.iLoopStart = 4077 + i;
        S_NATIVE_FillStream(&c, 20 - i);
    }
    const auto before = written;
    ++c.iLoopStart;
    S_NATIVE_FillStream(&c, 256);
    assert(before == written && !s.bEnded && S_NATIVE_StreamPosition(&c) == 4077);
    for (; played < before; ++played) {
        assert(S_NATIVE_StreamPosition(&c) == (unsigned)pcm[played]);
        S_NATIVE_FillStream(&c, 256);
    }
    assert(written > before && S_NATIVE_StreamPosition(&c) == (unsigned)c.iLoopStart);
}

int main() {
    probe();
    changeLoop();
    check(48000, 1, 3024, 3024, 0);
    check(44100, 2, 0, 2778, 0);
    check(22050, 2, 4096, 4096, 0);
    check(48000, 1, 4094, 3024, 25);
    check(44100, 1, 4060, 3024, 1);
    check(44100, 2, 0, 0, 12, 18001);
    puts("Native stream positions, samples, wraps, offsets, loop counts and codec opens passed");
}
