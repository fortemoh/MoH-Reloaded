// Fake handles, real renderer functions. No device or loader.

#include "vk_instance.c"
#include "vk_submit.c"
#include "vk.c"
#include "vk_temporal.c"
refimport_t ri;
qboolean vk_frameLog;
void VK_FrameLogThread(uint64_t a,uint64_t b,uint64_t c,uint64_t d,uint64_t e,uint64_t f) {}
qboolean R_OnRenderThread(void) { return qfalse; }
void R_AbortRenderThread(int error, const char *operation) { abort(); }
#define REQUIRE(e) do { if (!(e)) { fprintf(stderr,"lifetime:%d: %s\n",__LINE__, #e); abort(); } } while (0)
#define H(type,n) ((type)(uintptr_t)(n))
static int destroyed, freed, waits, submits, idles, releases, fatals;
static int done[32], seen[32], semSeen[64];
static VkResult waitResult, submitResult, idleResult, releaseResult;
static int fenceFrees, targets, devices, signals, firstOnly;
static VkResult deviceResult, signalResult;
void VK_OutputDestroyTargets(void) { ++targets; }
static void freeFence(VkDevice d,VkFence h,const VkAllocationCallbacks *a) { ++fenceFrees; }
static VkResult deviceIdle(VkDevice d) { ++devices; return deviceResult; }
static VkResult signalAo(VkDevice d, const VkSemaphoreSignalInfoKHR *info) {
    REQUIRE(info->value == 37 && info->semaphore == vkt.gfxTimeline);
    ++signals;
    return signalResult;
}
const char *va(const char *fmt, ...) { return "?"; }
static _Noreturn void error(int level, const char *fmt, ...) { ++fatals; abort(); }
static void message(int level, const char *fmt, ...) {}
static VkResult status(VkDevice d,VkFence f) { return done[(uintptr_t)f] ? VK_SUCCESS : VK_NOT_READY; }
static VkResult waitFor(VkDevice d,uint32_t count,const VkFence *f,VkBool32 all,uint64_t ns) {
    REQUIRE(count>0 && count<=VK_PRESENT_FENCES && all && ns==1000000000ull);
    for(int i=0;i<count;i++) REQUIRE(f[i] && vk.presentFenceSlots[(uintptr_t)f[i]-1].pending);
    ++waits;
    if(firstOnly && waits>1) return VK_SUCCESS;
    return waitResult;
}
static void destroy(VkDevice d,VkSwapchainKHR h,const VkAllocationCallbacks *a) {
    REQUIRE(!seen[(uintptr_t)h]++);
    ++destroyed;
}
static void freeSem(VkDevice d,VkSemaphore h,const VkAllocationCallbacks *a) {
    REQUIRE(!semSeen[(uintptr_t)h]++);
    ++freed;
}
static VkResult submit(VkQueue q,uint32_t n,const VkSubmitInfo *s,VkFence f) {
    REQUIRE(n==1 && !s->commandBufferCount && s->waitSemaphoreCount==1 && *s->pWaitSemaphores==vk.acquireSemaphores[2]);
    ++submits;
    return firstOnly && submits>1 ? VK_SUCCESS : submitResult;
}
static VkResult idle(VkQueue q) { ++idles; return firstOnly && idles>1 ? VK_SUCCESS : idleResult; }
static VkResult release(VkDevice d,const VkReleaseSwapchainImagesInfoEXT *info) {
    REQUIRE(info->imageIndexCount==1 && *info->pImageIndices==3);
    ++releases;
    return releaseResult;
}
static void init(void) {
    memset(&vk,0,sizeof(vk)); memset(&vk_submit,0,sizeof(vk_submit));
    memset(&vkt,0,sizeof(vkt));
    vk.device=H(VkDevice,1);
    vkt.gfxTimeline=H(VkSemaphore,40);
    vkt.aoGfxSignalPending=37;
    qvkSignalSemaphoreKHR=signalAo;
    destroyed=freed=waits=submits=idles=releases=fatals=0;
    memset(done,0,sizeof(done)); memset(seen,0,sizeof(seen)); memset(semSeen,0,sizeof(semSeen));
    qvkDestroyFence=freeFence; qvkDeviceWaitIdle=deviceIdle;
    firstOnly=targets=fenceFrees=devices=signals=0;
    deviceResult=signalResult=VK_SUCCESS;
    waitResult=VK_TIMEOUT; submitResult=idleResult=releaseResult=VK_SUCCESS;
    ri.Printf=message; ri.Error=error;
    qvkGetFenceStatus=status; qvkWaitForFences=waitFor; qvkDestroySwapchainKHR=destroy; qvkDestroySemaphore=freeSem;
    qvkQueueSubmit=submit; qvkQueueWaitIdle=idle; qvkReleaseSwapchainImagesEXT=release;
    vk.presentFences=qtrue; vk.nextPresentFence=-1; vk.lastPresentFence=-1;
    vk.acquireSemaphores[2]=H(VkSemaphore,31);
}
static void current(int n) {
    vk.presentFenceSlots[n-1].fence=H(VkFence,n);
    vk.numPresentFences=n;
    vk.nextPresentFence=n-1;
    VK_PresentFenceUsed();
    vk.numPresentSemaphores=2;
    vk.presentSemaphores[0]=H(VkSemaphore,2*n);
    vk.presentSemaphores[1]=H(VkSemaphore,2*n+1);
    vk.swapchain=H(VkSwapchainKHR,n);
}

static void held(int ahead, int flushed) {
    if(ahead) {
        vk_submit.ahead=qtrue;
        vk_submit.aheadIndex=3;
        vk_submit.aheadSemaphore=2;
    } else {
        vk.heldImage=qtrue;
        vk.heldSemaphore=2;
        vk.heldIndex=3;
        vk.acquireWaitPending=!flushed;
    }
}
static void retire(void) {
    REQUIRE(VK_CanRetireSwapchain());
    VK_RetireSwapchain(vk.swapchain);
    vk.swapchain=VK_NULL_HANDLE;
}
static void pressure(void) {
    init();
    for(int i=1;i<=8;i++) { current(i); retire(); }
    current(9);
    for(int i=0;i<4096;i++) REQUIRE(!VK_CanRetireSwapchain());
    REQUIRE(!waits && !destroyed && !freed && vk.numRetiredSwapchains==8);
    REQUIRE(vk.swapchain==H(VkSwapchainKHR,9) && vk.numPresentSemaphores==2);
    // One signaled, one reused for a later present, the rest still live.
    done[3]=1; vk.presentFenceSlots[4].uses++;
    REQUIRE(VK_CanRetireSwapchain() && seen[3] && seen[5] && freed==4 && destroyed==2);
    retire();
    REQUIRE(vk.numRetiredSwapchains==7);
    current(10);
    vk.numPresentFences=11;
    vk.presentFenceSlots[10].fence=H(VkFence,11); // reset, not pending
    REQUIRE(VK_ShutdownSwapchains(VK_SUCCESS)==VK_TIMEOUT);
    REQUIRE(!targets && !fenceFrees && destroyed==2 && freed==4 && vk.numRetiredSwapchains==7 && vk.swapchain);
    waitResult=VK_SUCCESS;
    REQUIRE(VK_ShutdownSwapchains(VK_SUCCESS)==VK_SUCCESS);
    REQUIRE(waits==2 && !vk.swapchain && !vk.numRetiredSwapchains && destroyed==10 && freed==20 && fenceFrees==11);
    REQUIRE(VK_ShutdownSwapchains(VK_SUCCESS)==VK_SUCCESS && destroyed==10 && targets==1);
    puts("PASS full list 4096 deferrals, partial compaction, reuse, timeout then success, repeat shutdown");
}
static void failures(void) {
    VkResult oom=VK_ERROR_OUT_OF_HOST_MEMORY;
    for(int j=0;j<7;++j) {
        init(); current(1); retire(); current(2); held(1,0);
        waitResult=VK_SUCCESS;
        if(j==0) signalResult=VK_ERROR_DEVICE_LOST;
        if(j==1) deviceResult=VK_ERROR_DEVICE_LOST;
        if(j==2) submitResult=VK_ERROR_DEVICE_LOST;
        if(j==3) idleResult=VK_ERROR_DEVICE_LOST;
        if(j==4) releaseResult=VK_ERROR_DEVICE_LOST;
        if(j==5) waitResult=VK_ERROR_DEVICE_LOST;
        if(j==6) { vk_submit.ahead=qfalse; idleResult=VK_ERROR_DEVICE_LOST; }
        REQUIRE(VK_DrainForShutdown()==VK_ERROR_DEVICE_LOST);
        REQUIRE(signals==1 && devices==(j>0) && submits==(j>=2 && j<6) && idles==(j>=3));
        REQUIRE(releases==(j>=4 && j<6) && waits==(j==5));
        REQUIRE(!fatals && destroyed==2 && freed==4 && fenceFrees==2 && targets==1);
    }
    puts("PASS terminal loss at 7 sites, no second drain, fatal or double destruction");
    for(int j=0;j<6;j++) {
        init(); current(1); held(0,0);
        if(j==0) signalResult=oom;
        if(j==1) deviceResult=oom;
        if(j==2) submitResult=oom;
        if(j==3) idleResult=oom;
        if(j==4) waitResult=oom;
        REQUIRE(VK_DrainForShutdown()==(j==5?VK_TIMEOUT:oom));
        REQUIRE(signals==1+(j==0) && !fatals && !destroyed && !freed && !targets && !fenceFrees);
        REQUIRE(vk.swapchain && vk.numPresentSemaphores==2 && vk.presentFenceSlots[0].pending);
        REQUIRE(vk.heldImage==(j<4) && vk.acquireWaitPending==(j<3));
        REQUIRE(submits==(j<2?0:j==2?2:1) && releases==(j>=4));
        signalResult=deviceResult=submitResult=idleResult=waitResult=VK_SUCCESS;
        REQUIRE(VK_DrainForShutdown()==VK_SUCCESS && destroyed==1 && freed==2 && fenceFrees==1);
        REQUIRE(releases==1 && submits==(j==2?3:1));
    }
    puts("PASS 6 persistent errors retain graph then complete on proof; no duplicate accepted wait");
    for(int j=0;j<4;j++) {
        init(); current(1); held(0,0); firstOnly=1; waitResult=VK_SUCCESS;
        if(j==0) submitResult=oom;
        if(j==1) idleResult=oom;
        if(j==2) waitResult=VK_TIMEOUT;
        if(j==3) releaseResult=VK_ERROR_SURFACE_LOST_KHR;
        REQUIRE(VK_DrainForShutdown()==VK_SUCCESS && destroyed==1 && freed==2 && !fatals);
        REQUIRE(submits==1+(j==0) && releases==1);
    }
    puts("PASS transient submit/idle/timeout and optional release failure");
}
static void prepare(void) {
    // Shutdown entered from another failure, before an abandoned frame
    // can signal its reset fence. The next call must be a no-op.
    for (int lost=0; lost<2; ++lost) {
        init(); current(1); held(0,0);
        vk.failure=lost ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
        vk.lastSubmitFence=H(VkFence,31);
        waitResult=VK_SUCCESS;
        vk_prepare_shutdown();
        vk_prepare_shutdown();
        REQUIRE(vk.shuttingDown && vk.shutdownResult==vk.failure);
        REQUIRE(devices==!lost && idles==!lost && submits==!lost && signals==!lost);
        REQUIRE(waits==!lost && destroyed==1 && freed==2 && targets==1 && fenceFrees==1);
    }
    puts("PASS prepare twice, including previously reported loss and unsubmitted last fence");
}
int main(void) {
    prepare();
    pressure();
    failures();
    for(int ext=0;ext<2;ext++) for(int j=0;j<4;j++) {
        init(); current(1);
        if(!ext) {
            qvkReleaseSwapchainImagesEXT=NULL;
            vk.presentFences=qfalse; vk.numPresentFences=0; vk.lastPresentFence=-1;
        }
        if(j) held(j==2,j==3);
        waitResult=VK_SUCCESS;
        REQUIRE(VK_WaitForSwapchainUse()==VK_SUCCESS);
        REQUIRE(idles==1 && submits==(j==1||j==2) && releases==(j && ext));
        REQUIRE(!vk.heldImage && !vk_submit.ahead && !vk.acquireWaitPending);
        retire();
        REQUIRE(destroyed==!ext && freed==2*!ext);
        REQUIRE(VK_DrainForShutdown()==VK_SUCCESS && destroyed==1 && freed==2);
    }
    puts("PASS 8 extension/fallback cases with no image, local, ahead and flushed");
}
