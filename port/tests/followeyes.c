// Test the spectator's actual per-snapshot timing, with no rendering or live server.
#include "../../code/cgame/cg_followeyes.c"
#include <assert.h>

cgs_t cgs;
clientGameImport_t cgi;
static snapshot_t snap;

static void check(const char *fps, int msec)
{
    cgs.serverFrameMsec = CG_ServerFrameMsec(fps);
    assert(cgs.serverFrameMsec == msec);
    assert(FE_VMAnimStart(msec / 1000.0f) == 0);
    assert(fabsf(FE_VMAnimStart(0.1f) - (0.1f - msec / 1000.0f)) < 1e-6f);
    for (int gap = 1; gap <= 6; ++gap) {
        memset(&fe, 0, sizeof(fe));
        fe.flash = 0.6f;
        fe.kickCount = 10;
        snap.serverTime = 1000 + gap * msec;
        FE_HitFeedback(&snap.ps, &snap, &snap.entities[0], 1000);
        assert(fabsf(fe.flash - (0.6f - gap * 0.06f)) < 1e-6f);
        assert(fabsf(fe.kickCount - 10 * powf(0.8f, gap)) < 1e-5f);
    }
    fe.flash = 0.6f;
    FE_HitFeedback(&snap.ps, &snap, &snap.entities[0], 0);
    assert(fabsf(fe.flash - 0.54f) < 1e-6f);
}

int main(void)
{
    check("", 50);
    check("invalid", 50);
    check("0", 50);
    check("-1", 50);
    check("1001", 50);
    check("20", 50);
    check("25", 40);
    check("40", 25);
    puts("Spectator timing: server rates, fallback, missing snapshots and new view passed");
}
