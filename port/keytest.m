// Local NSEvents and an in-memory keymap. No event posting, keyboard or focus changes.
// Simulate a second device callback immediately after the detach unlock.
#include <os/lock.h>
#include <assert.h>
static void (^afterUnlock)(void);
static void unlockAndRun(os_unfair_lock *lock)
{
    os_unfair_lock_unlock(lock);
    if (afterUnlock) {
        void (^run)(void) = afterUnlock;
        afterUnlock = 0;
        run();
    }
}
// Keep the capture tests entirely local, including the cursor and the app's activation.
#import <AppKit/AppKit.h>
#import <Carbon/Carbon.h>
#import <GameController/GameController.h>
static id testApp;
static int grabs, hides, shows, restores, focusReads;
static dispatch_block_t pendingRetry;
static void deferRetry(dispatch_time_t when, dispatch_queue_t queue, dispatch_block_t retry) {
    assert(queue == dispatch_get_main_queue() && !pendingRetry);
    pendingRetry = retry;
}
static BOOL failGrab, failHide;
static CGError associate(BOOL connected) {
    if (connected) return kCGErrorSuccess;
    ++grabs;
    return failGrab ? kCGErrorFailure : kCGErrorSuccess;
}
static CGError hideCursor(void) {
    if (failHide) return kCGErrorFailure;
    ++hides;
    return kCGErrorSuccess;
}
#define dispatch_after deferRetry
#define NSApp ((NSApplication *)testApp)
#define CGAssociateMouseAndMouseCursorPosition associate
#define CGDisplayHideCursor(display) hideCursor()
#define CGDisplayShowCursor(display) (++shows)
#define CGEventCreate(source) NULL
#define CGWarpMouseCursorPosition(point) ((void)0)
#define os_unfair_lock_unlock unlockAndRun
#import "../code/macos/macos_input.m"
#undef os_unfair_lock_unlock
#undef dispatch_after

qkey_t keys[MAX_KEYS];
clientStatic_t cls;
qboolean in_guimouse;
static int motionX;
static cvar_t off;
static int catcher, presses[MAX_KEYS], releases[MAX_KEYS];
int Key_GetCatcher(void) { return catcher; }
int Key_RightModifier(int key, int left) { return left; } // no right-hand bindings in this fixture
const char *Key_KeynumToString(int key) { return ""; }
void Com_Printf(const char *fmt, ...) {}
void Cvar_SetValue(const char *name, float value) {}
@interface WheelMock : NSObject
@property CGFloat deltaY;
@property BOOL hasPreciseScrollingDeltas;
@end
@implementation WheelMock
@end

static int wakes, wakePending;
NSRect MacOS_GameRect(void) { return NSZeroRect; }
CGFloat MacOS_EffectiveScale(void) { return 1.0; }
qboolean MacOS_IsExclusiveFixedPixels(void) { return qfalse; }
qboolean MacOS_IsFullScreenSpace(void) { return qfalse; }
void MacOS_SetLatencyCritical(qboolean active) { (void)active; }
void MacSnd_NotifyFocus(void) {}
void NET_WakeSleep(void) { wakes++; wakePending = 1; }
qboolean NET_TakeWake(void) { qboolean was = wakePending ? qtrue : qfalse; wakePending = 0; return was; }

void Com_QueueEvent(int time, sysEventType_t type, int key, int down, size_t length, void *ptr)
{
    if (type == SE_MOUSE) motionX += key;
    if (type != SE_KEY) return;
    assert(key > 0 && key < MAX_KEYS);
    if (down) presses[key]++;
    else releases[key]++;
    keys[key].down = down;
}

clientConnection_t clc;
static cvar_t fullscreen = { .integer = 1 };
cvar_t *cl_r_fullscreen = &fullscreen;
void CL_RestoreGameMouse(void) { ++restores; }
void MacOS_PumpEvents(void) {}
qboolean MacOS_AppStarted(void) { return qfalse; }
qboolean MacOS_TakeQuitRequest(void) { return qfalse; }
qboolean UI_TakesText(void) { return qfalse; }
void CL_LatencyPump(void) {}
void Cbuf_ExecuteText(int when, const char *text) { assert(0); }
void Cbuf_AddText(const char *text) { assert(0); }
int Sys_Milliseconds(void) { return in_eventTime; }
void Cvar_Set(const char *name, const char *value) {}

@interface KeyWindow : NSObject
@property(nonatomic, getter=isKeyWindow) BOOL keyWindow;
@property(nonatomic, getter=isMiniaturized) BOOL miniaturized;
@property(nonatomic, getter=isActive) BOOL active;
@end
@implementation KeyWindow
- (BOOL)isKeyWindow { ++focusReads; return _keyWindow; }
- (BOOL)isMiniaturized { ++focusReads; return _miniaturized; }
- (BOOL)isActive { ++focusReads; return _active; }
- (id)contentView { return nil; }
- (NSPoint)mouseLocationOutsideOfEventStream { return NSZeroPoint; }
- (NSRect)convertRectToScreen:(NSRect)rect { return rect; }
- (void)invalidateCursorRectsForView:(id)view {}
- (void)set {}
@end

static void flags(unsigned bits)
{
    MacOS_KeyEvent([NSEvent keyEventWithType:NSEventTypeFlagsChanged location:NSZeroPoint
        modifierFlags:bits timestamp:0 windowNumber:0 context:nil characters:@""
        charactersIgnoringModifiers:@"" isARepeat:NO keyCode:kVK_Shift]);
}


// Local GameController stand-ins keep the real installed blocks alive across
// detachment, so an already queued callback can run after a new capture.
@interface TestButton : NSObject
@property(copy) GCControllerButtonValueChangedHandler pressedChangedHandler;
@end
@implementation TestButton
@end
@interface TestMouse : NSObject
@property(strong) TestButton *leftButton;
@property(copy) GCMouseMoved mouseMovedHandler;
@property(strong) dispatch_queue_t handlerQueue;
@end
@implementation TestMouse
- (instancetype)init {
    if ((self = [super init])) _leftButton = [TestButton new];
    return self;
}
- (id)mouseInput { return self; }
- (id)rightButton { return nil; }
- (id)middleButton { return nil; }
- (id)auxiliaryButtons { return nil; }
@end

@interface TestMotion : NSObject
@property int windowReads;
@property int timestampReads;
@property NSPoint locationInWindow;
@end
@implementation TestMotion
- (NSWindow *)window { _windowReads++; return nil; }
- (CGFloat)deltaX { return 2; }
- (CGFloat)deltaY { return 0; }
- (NSTimeInterval)timestamp { _timestampReads++; return 1; }
@end

static void rawMotion(void)
{
    TestMotion *event = [TestMotion new];
    TestMouse *mouse = [TestMouse new];
    in_captured = mouseActive = in_rawOn = in_skipMotion = qtrue;
    in_rawMice = [NSMapTable strongToStrongObjectsMapTable];
    IN_WatchRawMouse((id)mouse, qtrue);

    MacOS_MouseMotion((id)event);
    assert(!in_skipMotion);
    MacOS_MouseMotion((id)event);
    assert(!event.windowReads && !motionX);

    in_guimouse = qtrue;
    MacOS_MouseMotion((id)event);
    assert(motionX == 2);
    in_guimouse = qfalse;
    IN_WatchRawMouse((id)mouse, qfalse);
    MacOS_MouseMotion((id)event);
    assert(motionX == 4 && !event.timestampReads);
    long long first, last, drain;
    Sys_MouseEventMonitor(qtrue);
    MacOS_MouseMotion((id)event);
    assert(motionX == 6 && event.timestampReads == 1);
    assert(Sys_TakeMouseEventTimes(&first, &last, &drain));
    assert(first == 1000000 && last == first && !drain);

    // Simulate dragging over the edge of a window without capture.
    in_captured = in_rawOn = qfalse;
    in_focused = qtrue;
    in_mouseButtons = 1;
    event.locationInWindow = NSMakePoint(3, 0);
    MacOS_MouseMoved((id)event);
    MacOS_MouseMoved((id)event); // no delta
    assert(motionX == 9 && event.timestampReads == 2);
    assert(Sys_TakeMouseEventTimes(&first, &last, &drain));
    assert(first == 1000000 && last == first && !drain);
    Sys_MouseEventMonitor(qfalse);
    event.locationInWindow = NSMakePoint(4, 0);
    MacOS_MouseMoved((id)event);
    assert(motionX == 10 && event.timestampReads == 2);
    assert(!Sys_TakeMouseEventTimes(NULL, NULL, NULL));
    in_mouseButtons = 0;
    in_focused = mouseActive = qfalse;
    puts("Raw motion bypass, capture skip, UI and disconnected mouse fallback passed");
}

static void rawButtons(void)
{
    TestMouse *a = [TestMouse new], *b = [TestMouse new];
    in_rawMice = [NSMapTable strongToStrongObjectsMapTable];
    in_rawOn = qtrue;
    IN_WatchRawMouse((id)a, qtrue);
    IN_WatchRawMouse((id)b, qtrue);
    // Monitoring records handler times only while enabled. Toggling it
    // between a callback and a drain must not throw away movement.
    const int origin = motionX;
    a.mouseMovedHandler((id)a, 1.5f, 0);
    assert(!in_rawOldest && !in_rawNewest);
    Sys_MouseEventMonitor(qtrue);
    a.mouseMovedHandler((id)a, 1.5f, 0);
    IN_DrainRawMouse(nil);
    long long oldest, newest, drain;
    assert(Sys_TakeMouseEventTimes(&oldest, &newest, &drain));
    assert(oldest > 0 && newest >= oldest && drain >= newest && motionX == origin + 3);
    a.mouseMovedHandler((id)a, 2, 0);
    Sys_MouseEventMonitor(qfalse);
    IN_DrainRawMouse(nil);
    assert(!Sys_TakeMouseEventTimes(NULL, NULL, NULL) && motionX == origin + 5);
    assert(!in_rawNewest && !in_rawOldest);
    a.mouseMovedHandler((id)a, 1, 0);
    Sys_MouseEventMonitor(qtrue);
    IN_DrainRawMouse(nil);
    assert(!Sys_TakeMouseEventTimes(&oldest, &newest, &drain));
    assert(!drain && motionX == origin + 6);
    Sys_MouseEventMonitor(qfalse);

    GCControllerButtonValueChangedHandler old = a.leftButton.pressedChangedHandler;
    GCMouseMoved move = a.mouseMovedHandler;
    old((id)a.leftButton, 1, YES);
    b.leftButton.pressedChangedHandler((id)b.leftButton, 1, YES);
    IN_WatchRawMouse((id)a, qfalse);
    assert(presses[K_MOUSE1] == 1 && !releases[K_MOUSE1]);
    IN_WatchRawMouse((id)b, qfalse);
    assert(releases[K_MOUSE1] == 1 && !in_mouseButtons);
    IN_WatchRawMouse((id)a, qtrue);
    const int beforeStale = motionX;
    old((id)a.leftButton, 1, YES);
    move((id)a, 4, 5);
    IN_DrainRawMouse(nil);
    assert(!in_mouseButtons && !in_rawX && !in_rawY && motionX == beforeStale);
    a.leftButton.pressedChangedHandler((id)a.leftButton, 1, YES);
    IN_WatchRawMouse((id)a, qfalse);
    assert(presses[K_MOUSE1] == 2 && releases[K_MOUSE1] == 2);
    IN_WatchRawMouse((id)a, qtrue);
    IN_WatchRawMouse((id)b, qtrue);
    a.leftButton.pressedChangedHandler((id)a.leftButton, 1, YES);
    afterUnlock = ^{ b.leftButton.pressedChangedHandler((id)b.leftButton, 1, YES); };
    IN_WatchRawMouse((id)a, qfalse);
    IN_DrainRawMouse(nil);
    assert(in_mouseButtons && presses[K_MOUSE1] == 4 && releases[K_MOUSE1] == 3);
    IN_WatchRawMouse((id)b, qfalse);
    assert(!in_mouseButtons && releases[K_MOUSE1] == 4);

    // Normal releases, delayed AppKit copies and a second mouse sharing a button.
    IN_WatchRawMouse((id)a, qtrue);
    IN_WatchRawMouse((id)b, qtrue);
    GCControllerButtonValueChangedHandler left = a.leftButton.pressedChangedHandler;
    GCControllerButtonValueChangedHandler other = b.leftButton.pressedChangedHandler;
    left((id)a.leftButton, 1, YES);
    left((id)a.leftButton, 1, YES);
    other((id)b.leftButton, 1, YES);
    IN_DrainRawMouse(nil);
    left((id)a.leftButton, 0, NO);
    IN_DrainRawMouse(nil);
    assert(in_mouseButtons && presses[K_MOUSE1] == 5 && releases[K_MOUSE1] == 4);
    NSEvent *up = [NSEvent mouseEventWithType:NSEventTypeLeftMouseUp location:NSZeroPoint modifierFlags:0
        timestamp:0 windowNumber:0 context:nil eventNumber:1 clickCount:1 pressure:0];
    MacOS_MouseButton(up, qfalse);
    assert(in_mouseButtons && releases[K_MOUSE1] == 4);
    other((id)b.leftButton, 0, NO);
    IN_DrainRawMouse(nil);
    assert(!in_mouseButtons && releases[K_MOUSE1] == 5);

    // A press from before capture can still end through AppKit.
    IN_SendMouseButton(SDL_BUTTON_LEFT, qtrue);
    MacOS_MouseButton(up, qfalse);
    assert(!in_mouseButtons && releases[K_MOUSE1] == 6);

    // The edge list can fill during a stall. Both final states must survive.
    for (int i = 0; i <= MAX_RAW_BUTTONS; ++i)
        left((id)a.leftButton, !(i & 1), !(i & 1));
    IN_DrainRawMouse(nil);
    assert(in_mouseButtons && keys[K_MOUSE1].down);
    for (int i = 0; i <= MAX_RAW_BUTTONS; ++i)
        left((id)a.leftButton, i & 1, i & 1);
    IN_DrainRawMouse(nil);
    assert(!in_mouseButtons && presses[K_MOUSE1] == releases[K_MOUSE1]);

    // The first release can reach AppKit after the same mouse pressed again.
    left((id)a.leftButton, 1, YES);
    IN_DrainRawMouse(nil);
    int upCount = releases[K_MOUSE1];
    left((id)a.leftButton, 0, NO);
    left((id)a.leftButton, 1, YES);
    MacOS_MouseButton(up, qfalse);
    assert(in_mouseButtons && releases[K_MOUSE1] == upCount);
    IN_DrainRawMouse(nil);
    assert(releases[K_MOUSE1] == upCount + 1 && presses[K_MOUSE1] == upCount + 2);
    IN_WatchRawMouse((id)a, qfalse);
    assert(!in_rawHolders[0] && !in_mouseButtons && releases[K_MOUSE1] == upCount + 2);
    IN_WatchRawMouse((id)b, qfalse);
    puts("Shared raw releases, AppKit fallback and button queue overflow passed");

    in_rawOn = qfalse;
    IN_SendMouseButton(SDL_BUTTON_X2, qtrue);
    IN_WindowFocused(qfalse);
    assert(!in_mouseButtons && releases[K_MOUSE5] == 1);
    puts("Raw mouse disconnect, shared press, stale handlers and AppKit focus loss passed");
}


static void captureFrame(void)
{
    IN_Frame();
    assert(!in_captured || mouseActive);
    dispatch_sync(in_cursorQueue, ^{});
}

// Drain a failure delivered to the main queue without waiting for another input event.
static void pumpGrab(void)
{
    // An unrelated event can arrive first. Stop the loop after the queued retry.
    dispatch_async(dispatch_get_main_queue(), ^{ CFRunLoopStop(CFRunLoopGetMain()); });
    CFRunLoopRun();
    dispatch_sync(in_cursorQueue, ^{});
}

// Fire the delayed block without advancing the game or waiting on wall time.
static void retryGrab(void)
{
    dispatch_block_t retry = pendingRetry;
    assert(retry);
    pendingRetry = nil;
    retry();
    dispatch_sync(in_cursorQueue, ^{});
}

static void recapture(void)
{
    KeyWindow *window = (id)in_window;
    testApp = window;
    in_cursor = (id)window;
    clc.state = CA_ACTIVE;
    catcher = 0;
    mouseAvailable = qtrue;
    in_mouseRaw = in_nograb = &off;
    in_cursorQueue = dispatch_queue_create("test.cursor", DISPATCH_QUEUE_SERIAL);
    NSNotificationCenter *center = NSNotificationCenter.defaultCenter;
    IN_ObserveWindow();

    // The new fullscreen window can become key before the app is active.
    window.keyWindow = YES;
    [center postNotificationName:NSWindowDidBecomeKeyNotification object:window];
    captureFrame();
    assert(!in_captured && !grabs && !restores);
    window.active = YES;
    [center postNotificationName:NSApplicationDidBecomeActiveNotification object:window];
    captureFrame();
    assert(in_captured && hides == 1 && grabs == 1 && restores == 1);

    // The Space finishes entering while the window stays key.
    [center postNotificationName:NSWindowDidEnterFullScreenNotification object:window];
    captureFrame();
    assert(focusReads > 0);
    focusReads = 0;
    for (int i = 0; i < 10000; ++i) IN_Frame();
    assert(!focusReads && !pendingRetry);
    assert(in_captured && grabs == 2 && hides == 2 && shows == 1 && restores == 2);

    window.active = NO;
    [center postNotificationName:NSApplicationDidResignActiveNotification object:window];
    assert(!in_captured && hides == shows);
    window.miniaturized = YES;
    [center postNotificationName:NSWindowDidMiniaturizeNotification object:window];
    window.active = YES;
    [center postNotificationName:NSApplicationDidBecomeActiveNotification object:window];
    captureFrame();
    assert(!in_captured && grabs == 2);

    // Failed connection and hide attempts must not unbalance the system cursor.
    window.miniaturized = NO;
    [center postNotificationName:NSWindowDidDeminiaturizeNotification object:window];
    failGrab = YES;
    captureFrame();
    assert(grabs == 3 && hides == shows && !pendingRetry);
    TestMotion *motion = [TestMotion new];
    MacOS_MouseMotion((id)motion); // the initial warp
    const int x = motionX;
    pumpGrab();
    assert(grabs == 4 && pendingRetry);

    // Further refusals must not spin, restart input or lose motion.
    for (int i = 0; i < 240; ++i) {
        pumpGrab();
        MacOS_MouseMotion((id)motion);
    }
    assert(grabs == 4 && restores == 3 && motionX == x + 480);

    failGrab = NO;
    failHide = YES;
    retryGrab();
    assert(grabs == 5 && hides == shows && pendingRetry);
    failHide = NO;
    retryGrab();
    assert(grabs == 5 && hides == shows + 1 && restores == 3 && !pendingRetry && !in_skipMotion);
    [center postNotificationName:NSWindowDidExitFullScreenNotification object:window];
    captureFrame();
    assert(grabs == 6 && hides == shows + 1);
    // Restoring fullscreen must also grab an already active, ungrabbed mouse.
    MacOS_ReleaseMouse();
    fullscreen.integer = 0;
    cvar_t freeMouse = { .integer = 1 };
    in_nograb = &freeMouse;
    captureFrame();
    assert(mouseActive && !in_captured);
    fullscreen.integer = 1;
    captureFrame();
    assert(mouseActive && in_captured && grabs == 7);

    // Fullscreen defers changes to in_nograb until the mouse is windowed.
    freeMouse.modified = qtrue;
    captureFrame();
    assert(in_captured && freeMouse.modified && grabs == 7);
    fullscreen.integer = 0;
    captureFrame();
    assert(mouseActive && !in_captured && !freeMouse.modified && hides == shows);
    fullscreen.integer = 1;
    in_nograb = &off;
    window.keyWindow = NO;
    [center postNotificationName:NSWindowDidResignKeyNotification object:window];
    assert(!mouseActive && !in_captured && hides == shows);

    // A retry from a previous capture must not grab or hide the cursor twice.
    window.keyWindow = YES;
    [center postNotificationName:NSWindowDidBecomeKeyNotification object:window];
    failGrab = YES;
    captureFrame();
    window.miniaturized = YES;
    [center postNotificationName:NSWindowDidMiniaturizeNotification object:window];
    assert(!in_captured && !pendingRetry);
    window.miniaturized = NO;
    [center postNotificationName:NSWindowDidDeminiaturizeNotification object:window];
    failGrab = NO;
    captureFrame();
    pumpGrab();
    assert(in_captured && grabs == 9 && hides == shows + 1 && !pendingRetry);

    // A retry can run before the app's loss of focus has been delivered.
    [center postNotificationName:NSWindowDidEnterFullScreenNotification object:window];
    failGrab = YES;
    captureFrame();
    window.active = NO;
    pumpGrab();
    assert(!in_focused && !in_captured && grabs == 10 && !pendingRetry);

    // A single refusal clears on the main queue, even with no input.
    window.active = YES;
    [center postNotificationName:NSApplicationDidBecomeActiveNotification object:window];
    captureFrame();
    failGrab = NO;
    pumpGrab();
    assert(in_captured && grabs == 12 && hides == shows + 1 && !pendingRetry);

    // Losing and regaining the key window between frames must start a fresh grab.
    const int oldGrabs = grabs, oldRestores = restores;
    window.keyWindow = NO;
    [center postNotificationName:NSWindowDidResignKeyNotification object:window];
    assert(!mouseActive && !in_captured && hides == shows);
    window.keyWindow = YES;
    [center postNotificationName:NSWindowDidBecomeKeyNotification object:window];
    failGrab = YES;
    captureFrame();
    assert(in_captured && grabs == oldGrabs + 1 && restores == oldRestores + 1);
    pumpGrab();
    assert(grabs == oldGrabs + 2 && pendingRetry);

    // A second rapid switch must invalidate the delayed retry from the first.
    window.active = NO;
    [center postNotificationName:NSApplicationDidResignActiveNotification object:window];
    window.active = YES;
    [center postNotificationName:NSApplicationDidBecomeActiveNotification object:window];
    failGrab = NO;
    captureFrame();
    assert(in_captured && grabs == oldGrabs + 3 && hides == shows + 1);
    const int beforeMotion = motionX;
    MacOS_MouseMotion((id)motion); // the new warp
    assert(motionX == beforeMotion);
    retryGrab();
    MacOS_MouseMotion((id)motion);
    assert(in_captured && grabs == oldGrabs + 3 && hides == shows + 1 && !pendingRetry);
    assert(restores == oldRestores + 2 && motionX == beforeMotion + 2);

    // A retry queued just before shutdown must leave the desktop alone.
    const int lastGrab = grabs + 1;
    MacOS_ReleaseMouse();
    failHide = YES;
    captureFrame();
    pumpGrab();
    assert(pendingRetry && grabs == lastGrab);
    IN_Shutdown();
    failHide = NO;
    retryGrab();
    assert(!in_captured && grabs == lastGrab && hides == shows && !pendingRetry);
    in_cursor = testApp = nil;
    puts("Fullscreen, focus events, 10000 frames without polling, retries and cancellation passed");
}

int main(void)
{
    @autoreleasepool {
        in_window = (id)[KeyWindow new];
        in_keyboardDebug = &off;
        rawMotion();
        rawButtons();
        for (int i = 0; i < SC_NUM; ++i) in_keymap[i] = IN_DefaultSym(i);
        IN_SendKey(kVK_ANSI_A, SC_A, qtrue);
        in_keymap[SC_A] = 'q'; // another key refreshed the layout
        IN_SendKey(kVK_ANSI_A, SC_A, qtrue);
        assert(presses['a'] == 1);
        catcher = KEYCATCH_UI;
        IN_SendKey(kVK_ANSI_A, SC_A, qtrue);
        IN_SendKey(kVK_ANSI_A, SC_A, qfalse);
        IN_ResetKeyboard();
        assert(presses['a'] == 2 && releases['a'] == 1 && !keys['a'].down);
        assert(!presses['q'] && !releases['q']);
        IN_SendKey(kVK_ANSI_A, SC_A, qtrue);
        assert(keys['q'].down);

        const unsigned mods[][4] = {
            {NSEventModifierFlagShift, NX_DEVICELSHIFTKEYMASK, NX_DEVICERSHIFTKEYMASK, K_SHIFT},
            {NSEventModifierFlagControl, NX_DEVICELCTLKEYMASK, NX_DEVICERCTLKEYMASK, K_CTRL},
            {NSEventModifierFlagOption, NX_DEVICELALTKEYMASK, NX_DEVICERALTKEYMASK, K_ALT},
            {NSEventModifierFlagCommand, NX_DEVICELCMDKEYMASK, NX_DEVICERCMDKEYMASK, K_COMMAND}
        };
        for (int i = 0; i < 4; ++i) {
            const unsigned *m = mods[i];
            for (int side = 1; side <= 2; ++side) {
                flags(m[0] | m[side]);
                flags(m[0] | m[1] | m[2]);
                flags(m[0] | m[3 - side]);
                assert(keys[m[3]].down);
                flags(0);
                assert(!keys[m[3]].down && presses[m[3]] == side && releases[m[3]] == side);
            }
        }
        // Two physical keys can share a binding after a layout change.
        in_keymap[SC_A + 1] = 'q';
        IN_SendKey(kVK_ANSI_B, SC_A + 1, qtrue);
        IN_SendKey(kVK_ANSI_A, SC_A, qfalse);
        assert(keys['q'].down && presses['q'] == 1 && !releases['q']);

        flags(NSEventModifierFlagShift); // no device bits
        IN_WindowFocused(qfalse);
        flags(0);
        IN_ResetKeyboard();
        assert(!keys['q'].down && releases['q'] == 1);
        assert(presses[K_SHIFT] == 3 && releases[K_SHIFT] == 3);
        puts("Layout switch, repeats, shared modifiers, focus loss and reset passed");

        // The key left of 1 is the console key whatever the layout prints on it (a Hungarian 0 here).
        in_keymap[SC_GRAVE] = '0';
        IN_SendKey(kVK_ANSI_Grave, SC_GRAVE, qtrue);
        IN_SendKey(kVK_ANSI_Grave, SC_GRAVE, qfalse);
        assert(presses[K_CONSOLE] == 1 && releases[K_CONSOLE] == 1 && !presses['0']);
        puts("Console key by position passed");
        recapture();

        // Verify raw wake handshake, detach draining click sequence, and 1-pair wheel semantics.
        {
            RawMouseState *st = [RawMouseState new];
            TestButton *btn = [TestButton new];
            wakes = wakePending = 0;
            in_rawOn = qtrue;
            in_guimouse = qfalse;
            atomic_store_explicit(&in_rawGuiMouse, qfalse, memory_order_relaxed);
            IN_WatchRawButton((id)btn, SDL_BUTTON_LEFT, st);
            assert(!IN_ArmRawWake(qtrue));
            btn.pressedChangedHandler((id)btn, 1.0f, YES);
            assert(wakes == 1 && NET_TakeWake());
            // Detaching drains the queued button AND advances in_drainedClickSeq so no phantom click remains.
            IN_DrainRawMouse(st);
            assert(!IN_ArmRawWake(qtrue));
            IN_ArmRawWake(qfalse);
            in_rawOn = qfalse;

            // Mouse wheel: single press/release pair per qualifying event, even for large deltas; NaN/Inf ignored.
            int prevUp = presses[K_MWHEELUP], prevUpRel = releases[K_MWHEELUP];
            int prevDn = presses[K_MWHEELDOWN], prevDnRel = releases[K_MWHEELDOWN];
            WheelMock *wheel = [WheelMock new];
            in_window = (id)[NSObject new];
            in_wheelY = 0;
            wheel.hasPreciseScrollingDeltas = NO;
            wheel.deltaY = 25.0;
            MacOS_MouseWheel((NSEvent *)wheel);
            assert(presses[K_MWHEELUP] == prevUp + 1 && releases[K_MWHEELUP] == prevUpRel + 1);
            wheel.deltaY = -25.0;
            MacOS_MouseWheel((NSEvent *)wheel);
            assert(presses[K_MWHEELDOWN] == prevDn + 1 && releases[K_MWHEELDOWN] == prevDnRel + 1);
            wheel.deltaY = NAN;
            MacOS_MouseWheel((NSEvent *)wheel);
            wheel.deltaY = INFINITY;
            MacOS_MouseWheel((NSEvent *)wheel);
            assert(presses[K_MWHEELUP] == prevUp + 1 && presses[K_MWHEELDOWN] == prevDn + 1);
            in_window = nil;
            puts("Raw wake handshake, detach click-sequence drain and 1-step wheel passed");
        }
    }
}
