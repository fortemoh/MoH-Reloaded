// A real render thread reaches a failing Vulkan check in a list. No Vulkan library.
#include <setjmp.h>
#include "vk_instance.c"
#include "tr_smp.c"
glconfig_t glConfig;
refimport_t ri;
vkInstance_t vk;
static int errorCount;
static jmp_buf handled;
static cvar_t enabled;
const char *va(const char *f, ...) {return "?";}
uint64_t vk_back_end_wait_us(void) { return 0; }
static void message(int level,const char *f,...) {}
static _Noreturn void error(int level,const char *f,...) {
    if (R_OnRenderThread()) {
        puts("FAIL engine fatal on render thread would join itself");
        fflush(stdout);
        _Exit(1);
    }
    ++errorCount;
    longjmp(handled,1);
}
void RB_ExecuteRenderCommands(const void *cmd) {
    VK_Check(VK_ERROR_DEVICE_LOST,"held-image queue drain");
    abort();
}
int main(void) {
    enabled.integer=1;
    r_smp=&enabled;
    ri.Error=error;
    ri.Printf=message;
    R_StartRenderThread();
    if (!glConfig.smpActive) abort();
    if (!setjmp(handled)) {
        R_IssueRenderCommandsThreaded(&enabled);
        R_SyncRenderThread();
        abort();
    }
    R_SyncRenderThread();
    R_StopRenderThread();
    if(errorCount!=1 || smp.thread || vk.failure!=VK_ERROR_DEVICE_LOST) abort();
    puts("PASS one main-thread error, second sync and join return");
}
