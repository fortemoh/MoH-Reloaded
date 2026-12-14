// Real frame-log wrappers and SDL render thread. Fake swaps and GPU returns.
// Force frame 0 to complete only after the caller has started frame 1.
#include "vk_framelog.c"
#include "tr_smp.c"
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "framelog:%d: %s\n", __LINE__, #x); abort(); } } while (0)
refimport_t ri;
glconfig_t glConfig;
trGlobals_t tr;
vkInstance_t vk;
static flBeginCommand_t cmds[2];
static SDL_Semaphore *gate;
static cvar_t enabled;
static const uint64_t base = 0xfffffffdull;
static unsigned step;
static int raw;
static void message(int level, const char *fmt, ...) {}
uint64_t vk_back_end_wait_us(void) { return 0; }
uint64_t VK_Microseconds(void) { static uint64_t t; return ++t; }
void vk_fatal_error(int error, const char *operation) { abort(); }
qboolean vk_failed(void) { return qfalse; }
void *R_GetCommandBuffer(int bytes) {
    CHECK(bytes == sizeof(cmds[0]));
    return &cmds[step%2];
}
static void begin(stereoFrame_t stereo) {}
static void finish(unsigned i) {
    uint64_t serial = ++vk.frameSerial;
    if (i > 1) {
        uint64_t t = 1000ull*i;
        VK_FrameLogGpu(serial-2, t, t+40+i, t+80+i, UINT64_MAX, 1);
    }
    if (i && i%2==0) VK_FrameLogThread(serial-1, 0, i+8, 0, 0, 0);
    if (i%2==0) VK_FrameLogThread(serial, 0, i+9, 0, 0, 0);
    vk.stats.draws += 10+i;
    vk.stats.submits += 1+i%2;
    vk.stats.waitUs += i+10;
    vk.stats.flushUs += 7;
    vk.stats.pipelineUs += i+14;
    vk.stats.frames++;
    vk.lastPresentUs = 1000ull*(i+1);
}
void RB_ExecuteRenderCommands(const void *data) {
    const flBeginCommand_t *cmd=data;
    unsigned i=cmd->index;
    CHECK(cmd->commandId==RC_FRAMELOG_BEGIN && R_OnRenderThread());
    if (!i) SDL_WaitSemaphore(gate);
    vk.stats.draws+=777; // between frames, never in the record
    RB_FrameLogBegin(cmd);
    finish(i);
    RB_FrameLogEnd();
}
void R_EndFrameLogged(int *a,int *b) {
    R_IssueRenderCommandsThreaded(&cmds[step%2]);
}
static void end(int *a,int *b) { ++raw; finish(step); }
static void run(int smpOn) {
    const int n=3123;
    memset(&fl,0,sizeof(fl));
    memset(&vk,0,sizeof(vk));
    fl.real.BeginFrame=begin;
    fl.real.EndFrame=end;
    fl.size=VK_FRAMELOG_MIN;
    fl.records=calloc(fl.size+1,sizeof(*fl.records));
    CHECK(fl.records);
    fl.cur=fl.records;
    tr.registered=qtrue;
    vk.frameSerial=base;
    raw=0;
    if (smpOn) {
        R_StartRenderThread();
        CHECK(glConfig.smpActive);
    }
    for (step=0;step<n;step++) {
        FL_BeginFrame(STEREO_CENTER);
        if (smpOn && step==1) SDL_SignalSemaphore(gate);
        FL_EndFrame(NULL,NULL);
        vk.stats.inputWaits++;
        vk.stats.inputWaitUs+=10;
    }
    R_SyncRenderThread();
    CHECK(raw==(smpOn?0:n));
    CHECK(fl.count==n-1 && fl.lost==n-1-fl.size);
    for (unsigned i=fl.count-fl.size;i<n;i++) {
        vkFrameRecord_t *r=FL_Record(i);
        CHECK(r->serial==base+i+1 && r->draws==10+i && r->submits==1+i%2);
        CHECK(r->threadStart==i+9 && r->fenceWait==i+3 && r->pipelineUs==i+14);
        CHECK(r->presentAt==1000*(i+1));
        CHECK(r->gpuMain==(i+2<n ? 42+i : 0));
        CHECK((i==n-1)==(r->interval==0));
    }
    R_StopRenderThread();
    free(fl.records);
    fl.records=NULL;
}
int main(void) {
    enabled.integer=1;
    r_smp=&enabled;
    ri.Printf=message;
    gate=SDL_CreateSemaphore(0);
    CHECK(gate);
    run(1); run(0); run(1);
    SDL_DestroySemaphore(gate);
    puts("PASS delayed swap, serial wrap, ring wrap, timestamps, submit jobs, SMP and synchronous resets");
}
