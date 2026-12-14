// A reset frame fence is no proof of submission. No driver is loaded.
#include <setjmp.h>
#include "vk_instance.c"
#include "vk_submit.c"
#include "vk.c"

refimport_t ri;
qboolean vk_frameLog;
vkTemporal_t vkt;
qboolean R_OnRenderThread(void) { return qfalse; }
void R_AbortRenderThread(int result, const char *operation) { abort(); }
const char *va(const char *fmt, ...) { return "?"; }
void VK_FrameLogThread(uint64_t a,uint64_t b,uint64_t c,uint64_t d,uint64_t e,uint64_t f) {}

static jmp_buf caught;
static VkResult resetResult, submitResult;
static int calls;
static _Noreturn void error(int level, const char *fmt, ...) {
    if (level != ERR_FATAL) abort();
    longjmp(caught, 1);
}
static VkResult reset(VkDevice d, uint32_t n, const VkFence *f) {
    return resetResult;
}
static VkResult queue(VkQueue q, uint32_t count, const VkSubmitInfo *batches, VkFence f) {
    ++calls;
    return submitResult;
}

static void direct(int rejectReset) {
    VkSubmitInfo batch = {.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO};
    VkPipelineStageFlags stage;
    memset(&vk, 0, sizeof(vk));
    vkt.aoGfxSignalPending = 0;
    vk.heldImage = vk.acquireWaitPending = qtrue;
    vk.heldSemaphore = 2;
    vk.frame = &vk.frames[0];
    vk.frame->serial = 37;
    calls = 0;
    resetResult = rejectReset ? VK_ERROR_OUT_OF_HOST_MEMORY : VK_SUCCESS;
    submitResult = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    VK_WaitForHeldImage(&batch, &stage, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    if (!setjmp(caught)) {
        VK_QueueSubmit(1, &batch, (VkFence)(uintptr_t)6, 37);
        abort();
    }
    if (calls != !rejectReset || vk.lastSubmitFence || !vk.acquireWaitPending ||
        vk.acquireWaitSerial[2] || vkt.aoGfxSignalPending != 37) abort();
}

static void worker(int submitted) {
    VkSubmitInfo batch = {.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO};
    vkSubmitJob_t *job = vk_submit.jobs;
    memset(&vk, 0, sizeof(vk));
    memset(&vk_submit, 0, sizeof(vk_submit));
    vkt.aoGfxSignalPending = 0;
    vk_submit.stopping = qtrue;
    vk_submit.pending[0] = qtrue;
    vk_submit.queueLock = SDL_CreateMutex();
    vk.acquireSemaphores[2] = (VkSemaphore)(uintptr_t)42;
    job->image = 3;
    job->acquired = vk.acquireSemaphores[2];
    job->aoSignalValue = 37;
    submitResult = submitted ? VK_SUCCESS : VK_ERROR_OUT_OF_DEVICE_MEMORY;
    job->result = VK_ThreadSubmit(job, 1, &batch, VK_NULL_HANDLE);
    if (submitted) job->result = VK_ERROR_SURFACE_LOST_KHR;
    VK_TakeSubmitJob(0);
    SDL_DestroyMutex(vk_submit.queueLock);
    if (vk_submit.pending[0] || vk.failure != job->result) abort();
    if (submitted) {
        if (vk.heldImage || vk.acquireWaitPending || vkt.aoGfxSignalPending) abort();
    } else if (!vk.heldImage || !vk.acquireWaitPending || vk.heldSemaphore != 2 ||
               vk.heldIndex != 3 || vkt.aoGfxSignalPending != 37) abort();
}
int main(void) {
    ri.Error = error;
    qvkResetFences = reset;
    qvkQueueSubmit = queue;
    direct(0);
    direct(1);
    worker(0);
    worker(1);
    puts("PASS direct reset and submit rejection, rejected final job, accepted job with presentation failure");
}
