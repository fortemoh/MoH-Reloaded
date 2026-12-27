// SPDX-License-Identifier: GPL-2.0-or-later
// Exercise the SDL input code without opening a window or moving the cursor.
#undef NDEBUG
#include <assert.h>
#include "../../sdl/sdl_input.c"

static bool relative, grabbed, denyRelative, denyGrab;
static int requests, flushes, focusReads;
static bool focused = true, denyTimer;
static SDL_TimerID timer;
static SDL_TimerCallback tick;
static SDL_MainThreadCallback queued;
static void *argument;

void Com_DPrintf(const char *fmt, ...) { assert(denyTimer); }
const char *SDLCALL SDL_GetError(void) { return "test"; }
SDL_InitFlags SDLCALL SDL_WasInit(SDL_InitFlags flags) { return flags; }
void SDLCALL SDL_PumpEvents(void) {}
void SDLCALL SDL_FlushEvent(Uint32 type) { assert(type == SDL_EVENT_MOUSE_MOTION); ++flushes; }
bool SDLCALL SDL_ShowCursor(void) { return true; }
SDL_WindowFlags SDLCALL SDL_GetWindowFlags(SDL_Window *window)
{
    ++focusReads;
    return focused ? SDL_WINDOW_INPUT_FOCUS : 0;
}
void SDLCALL SDL_WarpMouseInWindow(SDL_Window *window, float x, float y) { assert(0); }

bool SDLCALL SDL_SetWindowRelativeMouseMode(SDL_Window *window, bool on)
{
    ++requests;
    if (on == relative) return true; // SDL caches the requested window mode.
    if (on && denyRelative) return false;
    relative = on;
    return true;
}

bool SDLCALL SDL_SetWindowMouseGrab(SDL_Window *window, bool on)
{
    ++requests;
    if (on && denyGrab) return false;
    grabbed = on;
    return true;
}

SDL_TimerID SDLCALL SDL_AddTimer(Uint32 ms, SDL_TimerCallback callback, void *data)
{
    assert(ms && !tick);
    if (denyTimer) return 0;
    tick = callback;
    return ++timer;
}

bool SDLCALL SDL_RemoveTimer(SDL_TimerID id)
{
    assert(id == timer);
    tick = NULL;
    return true;
}

bool SDLCALL SDL_RunOnMainThread(SDL_MainThreadCallback callback, void *data, bool wait)
{
    assert(!wait && !queued);
    queued = callback;
    argument = data;
    return true;
}

static void fire(void)
{
    assert(tick);
    Uint32 repeat = tick(NULL, timer, 100);
    assert(!repeat);
    tick = NULL;
    assert(queued);
}

static void deliver(void)
{
    queued(argument);
    queued = NULL;
}

// Leave relative mode on with the failed window grab's retry on the main queue.
static void queueGrabRetry(void)
{
    denyGrab = true;
    IN_UpdateMouse(qtrue);
    denyGrab = false;
    assert(relative && !grabbed && tick);
    fire();
}

void testCapture(void)
{
    static cvar_t freeMouse;
    in_nograb = &freeMouse;
    mouseAvailable = qtrue;
    SDL_window = (SDL_Window *)&freeMouse;

    // A denied grab must recover while idle, without flushing another movement.
    denyRelative = true;
    IN_UpdateMouse(qtrue);
    assert(!relative && !grabbed && tick);
    int before = requests;
    for (int i = 0; i < 10000; ++i) IN_UpdateMouse(qtrue);
    assert(requests == before && flushes == 1);
    fire();
    deliver();
    denyRelative = false;
    queueGrabRetry();
    deliver();
    IN_UpdateMouse(qtrue);
    assert(relative && grabbed && !tick && flushes == 1 && !in_guimouse);
    before = requests;
    focusReads = 0;
    for (int i = 0; i < 10000; ++i) IN_UpdateMouse(qtrue);
    assert(requests == before && flushes == 1 && !tick && !focusReads);

    // The first motion after a fast switch belongs to gameplay.
    in_guimouse = qtrue;
    before = requests;
    IN_MouseFocus(qfalse);
    denyRelative = true;
    IN_MouseFocus(qtrue);
    assert(!in_guimouse && requests == before);
    IN_UpdateMouse(qtrue);
    assert(!relative && !grabbed && tick);
    denyRelative = false;
    fire();
    deliver();
    IN_UpdateMouse(qtrue);
    assert(relative && grabbed && flushes == 1);

    // A retry between loss and regain must not skip the fresh relative-mode request.
    IN_MouseFocus(qfalse);
    IN_MouseFocus(qtrue);
    queueGrabRetry();
    IN_MouseFocus(qfalse);
    deliver();
    IN_MouseFocus(qtrue);
    denyRelative = true;
    IN_UpdateMouse(qtrue);
    assert(!relative && !grabbed && tick);

    // A retry from the previous switch must leave the new grab and first motion alone.
    fire();
    denyRelative = false;
    in_guimouse = qtrue;
    IN_MouseFocus(qfalse);
    IN_MouseFocus(qtrue);
    IN_UpdateMouse(qtrue);
    assert(relative && grabbed && !tick && !mouseRetry);
    before = requests;
    deliver();
    IN_UpdateMouse(qtrue);
    assert(requests == before && flushes == 1);
    const int dx = cl.mouseDx;
    CL_MouseEvent(2, 0, 0);
    assert(cl.mouseDx == dx + 2 && !cl.mousex);

    focused = false;
    IN_MouseFocus(qfalse);
    IN_UpdateMouse(qtrue);
    assert(!relative && !grabbed && !tick);
    focused = true;
    IN_MouseFocus(qtrue);

    // SDL may already report lost focus before the notification arrives.
    queueGrabRetry();
    focused = false;
    deliver();
    IN_UpdateMouse(qtrue);
    assert(!relative && !grabbed && !tick);
    focused = true;

    // A queued retry from an old capture cannot take over the next one.
    denyRelative = true;
    IN_UpdateMouse(qtrue);
    fire();
    IN_DeactivateMouse(qtrue);
    IN_UpdateMouse(qtrue);
    before = requests;
    deliver();
    IN_UpdateMouse(qtrue);
    assert(requests == before && tick);

    // A windowed free mouse cancels recovery. Re-enabling capture must work.
    freeMouse.modified = freeMouse.integer = 1;
    IN_UpdateMouse(qfalse);
    assert(!relative && !grabbed && !tick && !freeMouse.modified);
    denyRelative = false;
    freeMouse.integer = 0;
    freeMouse.modified = qtrue;
    IN_UpdateMouse(qfalse);
    assert(relative && grabbed && !tick);
    cls.keyCatchers = KEYCATCH_UI;
    IN_UpdateMouse(qfalse);
    assert(!relative && !grabbed && !tick);
    cls.keyCatchers = 0;

    // Timer allocation failure must not turn into a per-frame retry loop.
    denyTimer = denyRelative = true;
    IN_UpdateMouse(qtrue);
    before = requests;
    for (int i = 0; i < 10000; ++i) IN_UpdateMouse(qtrue);
    assert(requests == before && !tick);
    denyTimer = denyRelative = false;
    IN_MouseFocus(qfalse);
    IN_MouseFocus(qtrue);
    IN_UpdateMouse(qtrue);
    assert(relative && grabbed);
    IN_DeactivateMouse(qtrue);

    // A callback that outlives the window must do nothing.
    denyRelative = true;
    IN_UpdateMouse(qtrue);
    fire();
    IN_DeactivateMouse(qtrue);
    SDL_window = NULL;
    mouseAvailable = qfalse;
    deliver();
    assert(mouseState == MOUSE_OFF && !mouseRetry);
}
