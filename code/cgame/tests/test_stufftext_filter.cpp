/*
===========================================================================
Copyright (C) 2026 the OpenMoHAA team

This file is part of OpenMoHAA source code.

OpenMoHAA source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

OpenMoHAA source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with OpenMoHAA source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/

// The stufftext filter (cg_servercmds_filter.cpp: CG_IsStatementAllowed) against the engine's own command buffer
// (qcommon/cmd.c, built beside this file by port/sftest.sh). The filter splits a server's text into statements as
// Cbuf_Execute will and reads each as Cmd_TokenizeString will; here the engine itself runs every text, followed by
// the next command queued, and the filter must allow a text exactly when everything the engine ran from it is
// allowed and that next command still ran as it was. Fixed texts first (ordinary servers' and the hidden-command
// tricks), then a million random ones made of the pieces that end, hide or quote a statement.

#include "../cg_servercmds_filter.cpp" // its statics: CG_IsCommandAllowed, CG_IsSetVariableAllowed

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

extern "C" {
// the engine's command buffer (qcommon/cmd.c)
void  Cbuf_Init(void);
void  Cbuf_AddText(const char *text);
void  Cbuf_Execute(int msec);
int   Cmd_Argc(void);
char *Cmd_Argv(int arg);

// the filter's
cgs_t              cgs;
clientGameImport_t cgi;
}

//
// what cmd.c and q_shared.c need from the rest of the engine: no command, alias or cvar is registered, so every
// statement the buffer runs ends in CL_ForwardCommandToServer, which records it
//
struct ranStatement {
    std::string              line; // as Cbuf_Execute cut it
    std::vector<std::string> argv;
};

static std::vector<ranStatement> ran;

extern "C" {
cvar_t *com_cl_running, *com_sv_running;
int     cvar_modifiedFlags;

void CL_ForwardCommandToServer(const char *string)
{
    ranStatement st;
    int          i, n = Cmd_Argc();

    st.line = string;
    st.argv.reserve(n);
    for (i = 0; i < n; i++) {
        st.argv.push_back(Cmd_Argv(i));
    }
    ran.push_back(std::move(st));
}

qboolean CL_GameCommand(void)
{
    return qfalse;
}

qboolean SV_GameCommand(void)
{
    return qfalse;
}

qboolean Cvar_Command(void)
{
    return qfalse;
}

void Cvar_CompleteCvarName(const char *args, int argNum) {}

char *Cvar_VariableString(const char *var_name)
{
    return (char *)"";
}

int Com_Filter(const char *filter, const char *name, int casesensitive)
{
    return 0;
}

char *CopyString(const char *in)
{
    return strdup(in);
}

void *Z_TagMalloc(int size, int tag)
{
    return malloc(size);
}

void Z_Free(void *ptr)
{
    free(ptr);
}

long FS_ReadFile(const char *qpath, void **buffer)
{
    return -1;
}

void FS_FreeFile(void *buffer) {}

void QDECL FS_Printf(fileHandle_t f, const char *fmt, ...) {}

void Field_CompleteFilename(
    const char *dir, const char *ext, qboolean stripExt, qboolean allowNonPureFilesOnDisk, qboolean wantSubs
)
{}

void QDECL Com_Printf(const char *fmt, ...) {}

void QDECL Com_Error(int level, const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    abort();
}
}

static cvar_t archived, created;

static cvar_t *FindCvar(const char *name)
{
    if (!Q_stricmp(name, "r_fullscreen") || !Q_stricmp(name, "sensitivity")) {
        return &archived;
    }
    if (!Q_stricmp(name, "mymodvar")) {
        return &created;
    }
    return NULL;
}

// whether the engine, running the text as the cgame stuffs it, runs only allowed statements and leaves the next
// command queued as it was: its own line, untouched (a block comment the text leaves open, or one whose "*/" an odd
// quote hides from Cbuf_Execute, runs on into it)
static bool EngineAllows(const char *text)
{
    size_t i;

    ran.clear();
    Cbuf_AddText(text);
    Cbuf_AddText("\n");
    Cbuf_AddText("nextqueued\n");
    Cbuf_Execute(0);

    if (ran.empty() || ran.back().line != "nextqueued") {
        return false;
    }
    ran.pop_back();

    for (i = 0; i < ran.size(); i++) {
        const char *name = ran[i].argv.empty() ? "" : ran[i].argv[0].c_str();
        const int   argc = (int)ran[i].argv.size();

        if (!Q_stricmp(name, "set") || !Q_stricmp(name, "setu") || !Q_stricmp(name, "seta") || !Q_stricmp(name, "sets")
            || !Q_stricmp(name, "append")) {
            if (!CG_IsSetVariableAllowed(argc > 1 ? ran[i].argv[1].c_str() : "", Q_stricmp(name, "append") ? name[3] : 0)) {
                return false;
            }
        } else if (!CG_IsCommandAllowed(name)) {
            return false;
        } else if (!Q_stricmp(name, "globalwidgetcommand") && argc >= 3) {
            const char *ev = ran[i].argv[2].c_str();

            if (!Q_stricmp(ev, "stuffcommand") || !Q_stricmp(ev, "hovercommand")
                || !Q_stricmp(ev, "mouseawaycommand") || !Q_stricmp(ev, "checked_command")
                || !Q_stricmp(ev, "unchecked_command") || !Q_stricmp(ev, "hidecommand")
                || !Q_stricmp(ev, "showcommand") || !Q_stricmp(ev, "addpopup")) {
                return false;
            }
            if (!Q_stricmp(ev, "additem") || !Q_stricmp(ev, "addconfigstringitem")) {
                if (argc >= 5 && !ran[i].argv[4].empty()) {
                    return false;
                }
            } else if (!Q_stricmp(ev, "linkcvar")) {
                if (argc < 4 || !CG_IsSetVariableAllowed(ran[i].argv[3].c_str(), 0)) {
                    return false;
                }
            }
        }
    }
    return true;
}

static bool FilterAllows(const char *text)
{
    char copy[MAX_STRING_CHARS];

    Q_strncpyz(copy, text, sizeof(copy));
    return CG_IsStatementAllowed(copy) != qfalse;
}

static void Printable(const char *text)
{
    for (; *text; text++) {
        if (*text == '\n') {
            printf("\\n");
        } else if (*text == '\r') {
            printf("\\r");
        } else if (*text == '\t') {
            printf("\\t");
        } else {
            putchar(*text);
        }
    }
}

static const struct {
    const char *text;
    bool        allowed;
} fixedTexts[] = {
    // ordinary servers' texts
    {"pushmenu_teamselect",                               true },
    {"popmenu 0; pushmenu dm_primaryselect",              true },
    {"wait 100; echo hello",                              true },
    {"set ui_hud 1",                                      true },
    {"set r_fastsky 1;set ui_hud 0",                      true },
    {"set mymodvar 5",                                    true },
    {"set brandnewvar 5",                                 true },
    {"mymodvar 7",                                        true },
    {"tmstart sound/music/mus_04a_suspense.mp3",          true },
    {"globalwidgetcommand dday1 shader townhallwindow",   true },
    {"echo \"hello; world\"",                             true },
    {"echo hello // a note; still the note",              true },
    {"`stufftext",                                        true },
    {"+moveup; wait 10; -moveup",                         true },
    {"",                                                  true },
    // refused
    {"seta mymodvar 1",                                   false},
    {"seta r_fullscreen 0",                               false},
    {"sensitivity 100",                                   false},
    {"bind w quit",                                       false},
    {"set ui_hud 1;quit",                                 false},
    // another command hidden behind a split the filter once missed
    {"echo /**/quit",                                     false},
    {"echo hi\rquit",                                     false},
    {"echo hi /* x */ unbindall",                         false},
    {"echo \"a\nquit\"",                                  false},
    {"echo /* left open",                                 false},
    // globalwidgetcommand events that execute commands or bind protected cvars
    {"globalwidgetcommand btn stuffcommand quit",         false},
    {"globalwidgetcommand btn hovercommand quit",         false},
    {"globalwidgetcommand btn mouseawaycommand quit",     false},
    {"globalwidgetcommand cb checked_command quit",       false},
    {"globalwidgetcommand cb unchecked_command quit",     false},
    {"globalwidgetcommand w hidecommand quit",            false},
    {"globalwidgetcommand w showcommand quit",            false},
    {"globalwidgetcommand p addpopup m t command quit",   false},
    {"globalwidgetcommand lb additem foo quit",           false},
    {"globalwidgetcommand lb addconfigstringitem 1 quit", false},
    {"globalwidgetcommand lb additem \"foo\"",            true },
    {"globalwidgetcommand lb additem \"a\nquit\"",        false},
    {"globalwidgetcommand w linkcvar sensitivity",        false},
    {"globalwidgetcommand w linkcvar ui_hud",             true },
};

static const char *pieces[] = {"echo", "quit", "set", "seta", "SETA", "ui_hud", "r_fullscreen", "brandnew", "mymodvar",
                               "globalwidgetcommand", "stuffcommand", "hovercommand", "additem", "linkcvar",
                               "wait", " ",    " ",   "\t",   ";",    "\n",     "\r",           "\"",       "/*",
                               "*/",   "//",   "/",   "*",    "x",    "{",      "}"};

static unsigned long long rng = 0x9E3779B97F4A7C15ull;

static unsigned Random(unsigned n)
{
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return (unsigned)(rng % n);
}

int main(void)
{
    const int numPieces = sizeof(pieces) / sizeof(pieces[0]);
    const int numRandom = 1000000;
    int       i, failed = 0, allowed = 0;
    char      text[MAX_STRING_CHARS];

    Cbuf_Init();
    archived.flags = CVAR_ARCHIVE;
    created.flags  = CVAR_USER_CREATED;
    cgi.Cvar_Find  = FindCvar;

    for (i = 0; i < (int)(sizeof(fixedTexts) / sizeof(fixedTexts[0])); i++) {
        const bool filter = FilterAllows(fixedTexts[i].text);
        const bool engine = EngineAllows(fixedTexts[i].text);

        if (filter != fixedTexts[i].allowed || engine != fixedTexts[i].allowed) {
            printf("FAIL fixed [");
            Printable(fixedTexts[i].text);
            printf("]: expected %s, the filter %s, the engine's run %s\n", fixedTexts[i].allowed ? "allowed" : "refused",
                   filter ? "allows" : "refuses", engine ? "allows" : "refuses");
            failed++;
        }
    }
    printf("%d fixed texts: %d failed\n", i, failed);

    for (i = 0; i < numRandom; i++) {
        const int n = 1 + Random(24);
        size_t    len = 0;
        int       k;

        for (k = 0; k < n; k++) {
            const char *p = pieces[Random(numPieces)];

            memcpy(text + len, p, strlen(p));
            len += strlen(p);
        }
        text[len] = 0;

        const bool filter = FilterAllows(text);
        const bool engine = EngineAllows(text);

        allowed += filter;
        if (filter != engine) {
            if (failed < 20) {
                printf("FAIL random [");
                Printable(text);
                printf("]: the filter %s, the engine's run %s\n", filter ? "allows" : "refuses",
                       engine ? "allows" : "refuses");
            }
            failed++;
        }
    }
    printf("%d random texts (%d allowed, %d refused): %d where the filter and the engine disagree\n", numRandom, allowed,
           numRandom - allowed, failed);
    return failed ? 1 : 0;
}
