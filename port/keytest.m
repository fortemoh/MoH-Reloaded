// Local NSEvents and an in-memory keymap. No event posting, keyboard or focus changes.
// Simulate a second device callback immediately after the detach unlock.
#include <os/lock.h>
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
#define os_unfair_lock_unlock unlockAndRun
#import "../code/macos/macos_input.m"
#undef os_unfair_lock_unlock
#include <assert.h>

qkey_t keys[MAX_KEYS];
clientStatic_t cls;
qboolean in_guimouse;
static int motionX;
static cvar_t off;
static int catcher, presses[MAX_KEYS], releases[MAX_KEYS];
int Key_GetCatcher(void) { return catcher; }
const char *Key_KeynumToString(int key) { return ""; }
void Com_Printf(const char *fmt, ...) {}
void Cvar_SetValue(const char *name, float value) {}
NSRect MacOS_GameRect(void) { return NSZeroRect; }

void Com_QueueEvent(int time, sysEventType_t type, int key, int down, size_t length, void *ptr)
{
    if (type == SE_MOUSE) motionX += key;
    if (type != SE_KEY) return;
    assert(key > 0 && key < MAX_KEYS);
    if (down) presses[key]++;
    else releases[key]++;
    keys[key].down = down;
}

@interface KeyWindow : NSObject
@end
@implementation KeyWindow
- (id)contentView { return nil; }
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
    }
}
