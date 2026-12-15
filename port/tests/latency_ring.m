// Exercise the real locked ring, including a synchronous late handoff. No GPU or window.
#import "../../code/renderer_metal/tr_mtl.m"
#include <assert.h>

int main(void)
{
    refLatency_t t;
    uint64_t seq = MB_LatencyBegin(1);
    long long scene = MB_LatencyUsec();
    MB_LatencyTime(seq, MB_LAT_GPU, (scene + 40) / 1e6, 0);
    MB_LatencyTime(seq, MB_LAT_PRESENT, (scene + 100) / 1e6, 981);
    assert(!mbLatencyPoll(&t));
    MB_LatencyCommitted(seq, scene, qtrue);
    assert(mbLatencyPoll(&t) && t.tag == 1 && t.drawableID == 981 && !t.lateCommitUsec && t.commitUsec == scene);

    for (int immediate = 0; immediate < 2; ++immediate) {
        seq = MB_LatencyBegin(2);
        scene = MB_LatencyUsec();
        if (!immediate) MB_LatencyCommitted(seq, scene, qtrue);
        MB_LatencyLateCommit(seq);
        MB_LatencyTime(seq, MB_LAT_PRESENT, (scene + 100) / 1e6, 981);
        MB_LatencyTime(seq, MB_LAT_GPU, (scene + 20) / 1e6, 0);
        if (immediate) MB_LatencyCommitted(seq, scene, qtrue);
        assert(!mbLatencyPoll(&t));
        MB_LatencyTime(seq, MB_LAT_LATE_GPU, (scene + 50) / 1e6, 0);
        assert(mbLatencyPoll(&t) && t.tag == 2 && t.commitUsec == scene && t.lateCommitUsec >= scene);
        assert(t.gpuDoneUsec < t.lateGpuDoneUsec && t.lateGpuDoneUsec < t.presentUsec);
    }

    seq = MB_LatencyBegin(3);
    MB_LatencyCommitted(seq, MB_LatencyUsec(), qtrue);
    MB_LatencyNotPresented(seq);
    MB_LatencyTime(seq, MB_LAT_GPU, 1, 0);
    assert(mbLatencyPoll(&t) && !t.presentUsec && !t.drawableID && !t.lateGpuDoneUsec);

    seq = MB_LatencyBegin(4);
    MB_LatencyCommitted(seq, MB_LatencyUsec() - MB_LATENCY_GIVEUP - 1, qtrue);
    assert(mbLatencyPoll(&t) && t.presentUsec == -2);
    for (int i = 0; i < MB_LATENCY_FRAMES; ++i) {
        uint64_t next = MB_LatencyBegin(5);
        MB_LatencyCommitted(next, MB_LatencyUsec(), qtrue);
        MB_LatencyTime(seq, MB_LAT_PRESENT, 1, 981); // callback from the timed out generation
        MB_LatencyTime(next, MB_LAT_PRESENT, 0, 981);
        MB_LatencyTime(next, MB_LAT_GPU, 1, 0);
        assert(mbLatencyPoll(&t) && t.presentUsec == -1);
    }
    puts("ring: immediate, late (both orderings), cancel, timeout, generation reuse passed");
}
