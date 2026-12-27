// SPDX-License-Identifier: GPL-2.0-or-later
#undef NDEBUG
#include <cassert>
#include <initializer_list>
#include "../client.h"
#include "../cl_ui.h"

extern "C" void testCapture(void);
clientActive_t cl;
clientStatic_t cls;
clientConnection_t clc;
static cvar_t zero;
cvar_t *cl_activeAction = &zero, *paused = &zero;
static qboolean menu, scoreboard, console, binding;
int Key_GetCatcher() { return cls.keyCatchers; }
qboolean UI_MenuActive() { return menu; }
qboolean UI_ScoreboardCursor() { return scoreboard; }
qboolean UI_ConsoleIsVisible() { return console; }
qboolean UI_BindActive() { return binding; }
void UI_ServerLoaded() {}
void Cbuf_AddText(const char *) { assert(false); }
void Cvar_Set(const char *, const char *) { assert(false); }
UColor::UColor(float, float, float, float) {}

int main()
{
    char empty[] = "";
    zero.string = empty;
    cls.glconfig.vidWidth = 1024;
    clc.state = CA_PRIMED;
    in_guimouse = qtrue;
    CL_RestoreGameMouse();
    assert(in_guimouse);
    CL_FirstSnapshot();
    CL_MouseEvent(7, 0, 0);
    assert(!in_guimouse && cl.mouseDx == 7 && !cl.mousex);

    in_guimouse = qtrue;
    cls.keyCatchers = KEYCATCH_UI;
    CL_RestoreGameMouse();
    assert(in_guimouse);
    cls.keyCatchers = 0;
    for (auto owner : {&menu, &scoreboard, &console, &binding}) {
        *owner = qtrue;
        CL_RestoreGameMouse();
        assert(in_guimouse);
        *owner = qfalse;
    }

    testCapture();
    assert(!in_guimouse);
}
