// Local NSEvents and an in-memory keymap. No event posting, keyboard or focus changes.
#import "../code/macos/macos_input.m"
#include <assert.h>

qkey_t keys[MAX_KEYS];
clientStatic_t cls;
static cvar_t off;
cvar_t *cl_consoleKeys = &off;
static int catcher, presses[MAX_KEYS], releases[MAX_KEYS];
int Key_GetCatcher(void) { return catcher; }
const char *Key_KeynumToString(int key) { return ""; }
int Key_StringToKeynum(const char *name) { return 0; }
const char *COM_Parse(char **p) { return ""; }
int Com_HexStrToInt(const char *s) { return 0; }
void Com_Printf(const char *fmt, ...) {}
void Cvar_SetValue(const char *name, float value) {}
NSRect MacOS_GameRect(void) { return NSZeroRect; }

void Com_QueueEvent(int time, sysEventType_t type, int key, int down, size_t length, void *ptr)
{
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

int main(void)
{
    @autoreleasepool {
        in_window = (id)[KeyWindow new];
        in_keyboardDebug = &off;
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
    }
}
