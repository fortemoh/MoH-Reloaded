// Use the client's actual aggregators with controlled handler, pump and renderer times.
#include "../../code/client/cl_latency.cpp"
#include <cassert>
#include <cstdio>
#include <string>

refexport_t re;
clientActive_t cl;
static cvar_t level, interval;
cvar_t *cl_movefps = &interval, *m_filter = &interval;
static long long event, drain;
static refLatency_t report;
static std::string output;

void Sys_MouseEventMonitor(qboolean) {}
qboolean Sys_TakeMouseEventTimes(long long *oldest, long long *newest, long long *rawDrain)
{
    if (oldest) *oldest = event;
    if (newest) *newest = event;
    if (rawDrain) *rawDrain = drain;
    return event != 0;
}

const char *va(const char *format, ...) { return format; }
void Com_Printf(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    char line[512];
    vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    output += line;
}
int Cvar_VariableIntegerValue(const char *) { return 0; }
cvar_t *Cvar_Get(const char *, const char *, int) { return &level; }

int main()
{
    cl_latencyStats = &level;
    cl_latencyStatsFrames = &interval;
    level.integer = 2;
    re.LatencyTag = [](int tag) { report.tag = tag; };
    re.LatencyPoll = [](refLatency_t *times) -> qboolean {
        if (!report.commitUsec) return qfalse;
        *times = report;
        report = {};
        return qtrue;
    };
    CL_LatencyBeforeEndFrame();
    report.commitUsec = lat_started - 1; // leftover report after a stats toggle
    report.presentUsec = -1;
    CL_LatencyAfterEndFrame();
    assert(!lat_total.presented);
    lat_started = 1; // controlled clock
    lat_pump = 1000;
    event = 900;
    CL_LatencyMouseEvent();
    CL_LatencyMouseEvent(); // duplicate pump
    CL_LatencyMouseMove();
    lat_pump = 1800;
    event = 1700;
    CL_LatencyMouseEvent();
    lat_pump = 2000;
    event = 2010; // handler ran after the pump began, before the drain
    drain = 2040;
    CL_LatencyMouseEvent();
    CL_LatencyMouseMove();
    CL_LatencyBeforeEndFrame();
    assert(report.tag && lat_tagged[report.tag].firstPump == 1000 && lat_tagged[report.tag].pump == 2000);
    report.commitUsec = 2200;
    report.gpuDoneUsec = 2300;
    report.lateCommitUsec = 2500;
    report.lateGpuDoneUsec = 2600;
    report.presentUsec = 3000;
    CL_LatencyAfterEndFrame();
    assert(lat_total.pumps == 3 && lat_total.merged == 1 && lat_total.rawPumps == 1 && lat_total.appKitPumps == 2);
    assert(lat_total.afterPump == 1 && !lat_total.hist[LAT_EVENT_PUMP].count);
    assert(lat_total.hist[LAT_RAW_DRAIN].bins[3] && lat_total.hist[LAT_OLDEST_PUMP].bins[10]);
    assert(lat_total.hist[LAT_PUMP_GPU].bins[30] && lat_total.hist[LAT_PUMP_LATE_GPU].bins[60]);
    assert(lat_total.hist[LAT_FIRST_PRESENT].bins[200] && lat_total.hist[LAT_PUMP_PRESENT].bins[100]);
    assert(lat_total.shownOwn == 1 && !lat_total.invalidPresent);
    // An omitted final pass and a submitted drawable without a timestamp
    // both wait for a later frame. A frame without input can show both.
    for (int present : {0, -1}) {
        lat_pump += 1000;
        event = lat_pump - 100;
        drain = 0;
        CL_LatencyMouseEvent();
        CL_LatencyMouseMove();
        CL_LatencyBeforeEndFrame();
        report.commitUsec = lat_pump + 100;
        report.presentUsec = present;
        CL_LatencyAfterEndFrame();
    }
    assert(lat_numWaiting == 2 && lat_total.skipped == 1 && lat_total.noTimestamp == 1);
    report.commitUsec = 5000;
    report.presentUsec = 5500;
    CL_LatencyAfterEndFrame();
    assert(lat_total.shownLater == 2 && !lat_numWaiting);
    assert(lat_total.skipped == 1 && lat_total.noTimestamp == 1);
    // This and the previous positive report share one presentation timestamp.
    report.commitUsec = 5200;
    report.presentUsec = 5500;
    CL_LatencyAfterEndFrame();
    assert(lat_total.reports == 5 && lat_total.presented == 4 && lat_total.late == 1);
    assert(lat_total.neverShown == 1 && lat_total.distinct == 2);
    assert(lat_total.hist[LAT_PRESENT_GAP].count == 1 && lat_total.hist[LAT_PRESENT_GAP].bins[250]);
    output.clear();
    CL_LatencyPrint(&lat_total, "test");
    assert(output.find("2 distinct times (400.0/s)") != std::string::npos);
    report.commitUsec = 6000;
    report.presentUsec = 5900;
    CL_LatencyAfterEndFrame();
    assert(lat_total.invalidPresent && lat_screenSince == 5500);
    lat_tagged[0].tag = LAT_RING;
    lat_numWaiting = 1;
    output.clear();
    CL_LatencyShutdown();
    assert(output.find("pending input frames: 1 awaiting a renderer report, 1 awaiting presentation") != std::string::npos);
    assert(output.find("presentation gap") == std::string::npos);
    assert(output.find("present metrics suppressed") != std::string::npos);
    assert(output.find("-> present") == std::string::npos);
    assert(!lat_frame.pumps && !lat_pending.pumps && !lat_total.frames);
    // Opposite motions can cancel before sampling. A nonempty sample
    // can still be used on a later command or by the two-sample filter.
    CL_LatencyBeforeEndFrame();
    lat_started = 1;
    lat_pump = event = 500;
    drain = 0;
    cl.mouseDx[1] = 1;
    CL_LatencyMouseEvent();
    CL_LatencyBeforeEndFrame();
    assert(lat_pending.firstPump == 500);
    cl.mouseDx[1] = 0;
    CL_LatencyBeforeEndFrame();
    assert(!lat_pending.pumps);
    lat_pump = event = 500 + LAT_STALE_USEC + 1;
    CL_LatencyMouseEvent();
    CL_LatencyMouseMove();
    lat_pump = event = lat_pump + 5;
    CL_LatencyMouseEvent(); // cancels, keep the earlier command's contribution
    CL_LatencyBeforeEndFrame();
    assert(!lat_pending.pumps && lat_tagged[report.tag & (LAT_RING - 1)].pumps == 1);
    report.commitUsec = lat_pump + 100;
    report.presentUsec = lat_pump + 500;
    CL_LatencyAfterEndFrame();
    assert(lat_total.shownOwn == 1 && !lat_total.stale);
    report.commitUsec = lat_pump + 1000;
    report.presentUsec = lat_pump + 1500;
    CL_LatencyAfterEndFrame();
    assert(!lat_total.hist[LAT_EVENT_SCREEN].count); // idle after cancellation
    lat_pump = event = lat_pump + 2000;
    cl.mouseDy[0] = 1;
    CL_LatencyMouseEvent();
    CL_LatencyBeforeEndFrame();
    report.commitUsec = lat_pump + 100;
    report.presentUsec = lat_pump + 500;
    CL_LatencyAfterEndFrame();
    // Only the last 500 us had newer movement waiting, not the whole millisecond.
    assert(lat_total.hist[LAT_EVENT_SCREEN].count == 50);
    assert(!lat_total.hist[LAT_EVENT_SCREEN].bins[150] && lat_total.hist[LAT_EVENT_SCREEN].bins[200]);
    CL_LatencyShutdown();

    // A late poll must not charge a past display interval for future motion.
    CL_LatencyBeforeEndFrame();
    lat_started = 1;
    lat_pump = event = 199000;
    cl.mouseDy[0] = 0;
    CL_LatencyMouseEvent();
    CL_LatencyMouseMove();
    CL_LatencyBeforeEndFrame();
    report.commitUsec = 199500;
    report.presentUsec = 200000;
    CL_LatencyAfterEndFrame();
    lat_pump = event = 210003;
    CL_LatencyMouseEvent();
    CL_LatencyMouseMove();
    CL_LatencyBeforeEndFrame();
    int firstTag = report.tag;
    lat_pump = event = 210400;
    CL_LatencyMouseEvent();
    CL_LatencyMouseMove();
    CL_LatencyBeforeEndFrame();
    int secondTag = report.tag;
    report.tag = 0;
    report.commitUsec = 207000;
    report.presentUsec = 208000;
    CL_LatencyAfterEndFrame();
    assert(!lat_total.hist[LAT_EVENT_SCREEN].count);
    report.commitUsec = 209000;
    report.presentUsec = 210500;
    CL_LatencyAfterEndFrame();
    // Keep the 10 us grid, starting at 210010, even with a second tag queued.
    assert(lat_total.hist[LAT_EVENT_SCREEN].count == 49);
    assert(!lat_total.hist[LAT_EVENT_SCREEN].bins[1100] && lat_total.hist[LAT_EVENT_SCREEN].bins[1101]);
    report.tag = firstTag;
    report.commitUsec = 210300;
    report.presentUsec = 0; // the skipped submission is still waiting
    CL_LatencyAfterEndFrame();
    report.tag = secondTag;
    report.commitUsec = 210550;
    report.presentUsec = 211000;
    CL_LatencyAfterEndFrame();
    assert(lat_total.hist[LAT_EVENT_SCREEN].count == 99);
    assert(lat_total.hist[LAT_EVENT_PRESENT].count == 3 && lat_total.shownLater == 1);

    // Several events merged into one frame. The oldest starts the wait.
    lat_pump = event = 211500;
    CL_LatencyMouseEvent();
    lat_pump = event = 211900;
    CL_LatencyMouseEvent();
    CL_LatencyMouseMove();
    CL_LatencyBeforeEndFrame();
    report.commitUsec = 211950;
    report.presentUsec = 212000;
    CL_LatencyAfterEndFrame();
    assert(lat_total.hist[LAT_EVENT_SCREEN].count == 149);
    assert(lat_screenEvent == 211900);
    report.commitUsec = 212100;
    report.presentUsec = 213000;
    CL_LatencyAfterEndFrame();
    assert(lat_total.hist[LAT_EVENT_SCREEN].count == 149);
    CL_LatencyShutdown();
    puts("latency: first/last pumps, raw drain, separate GPU ends, deferred frames and invalid present suppression passed");
}
