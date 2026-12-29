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
// (qcommon/cmd.c, built beside this file: cmake/tests/stufftext_filter.cmake). The filter splits a server's text into
// statements as Cbuf_Execute will and reads each as Cmd_TokenizeString will; here the engine itself runs every text,
// followed by the next command queued, and the filter must allow a text exactly when everything the engine ran from
// it is allowed and that next command still ran as it was. Fixed texts first (ordinary servers' and the
// hidden-command tricks), then a million random ones made of the pieces that end, hide or quote a statement.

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
void     Cmd_AddCommand(const char *cmd_name, void (*function)(void));
void     Cmd_RemoveCommand(const char *cmd_name);
qboolean Cmd_Exists(const char *cmd_name);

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
    std::vector<std::string> argv; // as Cmd_TokenizeString read it
};

static std::vector<ranStatement> ran;

extern "C" {
cvar_t *com_cl_running, *com_sv_running;
int     cvar_modifiedFlags;

void CL_ForwardCommandToServer(const char *string)
{
    ranStatement statement = {string, {}};
    int          i;

    for (i = 0; i < Cmd_Argc(); i++) {
        statement.argv.push_back(Cmd_Argv(i));
    }
    ran.push_back(statement);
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
        const std::vector<std::string>& argv = ran[i].argv;
        const char                     *name = argv[0].c_str();

        if (!Q_stricmp(name, "set") || !Q_stricmp(name, "setu") || !Q_stricmp(name, "seta") || !Q_stricmp(name, "sets")
            || !Q_stricmp(name, "append")) {
            const char *var  = argv.size() > 1 ? argv[1].c_str() : "";
            char        type = Q_stricmp(name, "append") ? (char)tolower((unsigned char)name[3]) : 0;

            if (!CG_IsSetVariableAllowed(var, type)) {
                return false;
            }
        } else if (!CG_IsCommandAllowed(name)) {
            return false;
        } else if (!Q_stricmp(name, "globalwidgetcommand") && argv.size() > 2) {
            size_t      evIdx = 2;
            const char *ev    = argv[evIdx].c_str();
            if (!Q_stricmp(ev, "commanddelay")) {
                if (argv.size() <= 4) {
                    return false;
                }
                evIdx = 4;
                ev    = argv[evIdx].c_str();
                if (!Q_stricmp(ev, "commanddelay")) {
                    return false;
                }
            }
            if (!Q_stricmp(ev, "linkcvar")) {
                if (argv.size() <= evIdx + 1 || !CG_IsSetVariableAllowed(argv[evIdx + 1].c_str(), 0)) {
                    return false;
                }
            } else if (!CG_IsAllowedWidgetEventName(ev)) {
                return false;
            }
        } else if ((!Q_stricmp(name, "screenshot") || !Q_stricmp(name, "screenshotJPEG")) && argv.size() > 1) {
            if (argv.size() > 2 || strpbrk(argv[1].c_str(), "/\\:\";\n\r") || strstr(argv[1].c_str(), "..")) {
                return false;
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
    {"pushmenu_teamselect",                                true },
    {"popmenu 0; pushmenu dm_primaryselect",               true },
    {"wait 100; echo hello",                               true },
    {"set ui_hud 1",                                       true },
    {"set r_fastsky 1;set ui_hud 0",                       true },
    {"set mymodvar 5",                                     true },
    {"set brandnewvar 5",                                  true },
    {"mymodvar 7",                                         true },
    {"tmstart sound/music/mus_04a_suspense.mp3",           true },
    {"globalwidgetcommand dday1 shader townhallwindow",    true },
    {"globalwidgetcommand dday1 linkcvar ui_hud",          true },
    {"echo \"hello; world\"",                              true },
    {"echo hello // a note; still the note",               true },
    {"`stufftext",                                         true },
    {"+moveup; wait 10; -moveup",                          true },
    {"",                                                   true },
    // refused
    {"seta mymodvar 1",                                    false},
    {"seta r_fullscreen 0",                                false},
    {"sensitivity 100",                                    false},
    {"bind w quit",                                        false},
    {"set ui_hud 1;quit",                                  false},
    // a widget given a command, or linked to a cvar a set could not change
    {"globalwidgetcommand dday1 stuffcommand quit",        false},
    {"GlobalWidgetCommand dday1 \"StuffCommand\" quit",    false},
    {"globalwidgetcommand dday1 LinkCvar\"r_fullscreen\"", false},
    {"globalwidgetcommand dday1 linkcvar",                 false},
    // another command hidden behind a split the filter once missed
    {"echo /**/quit",                                      false},
    {"echo hi\rquit",                                      false},
    {"echo hi /* x */ unbindall",                          false},
    {"echo \"a\nquit\"",                                   false},
    {"echo /* left open",                                  false},
};

static const char *pieces[] = {"echo", "quit", "set",  "seta", "SETA", "ui_hud", "r_fullscreen", "brandnew", "mymodvar",
                               "wait", " ",    " ",    "\t",   ";",    "\n",     "\r",           "\"",       "/*",
                               "*/",   "//",   "/",    "*",    "x",    "{",      "}",            "\xa0",     "linkcvar",
                               "stuffcommand", "hovercommand", "mouse_entered", "commanddelay", "shader",
                               "globalwidgetcommand"};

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
    int       i, failed = 0, disagree = 0, allowed = 0;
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
            printf(
                "]: expected %s, the filter %s, the engine's run %s\n",
                fixedTexts[i].allowed ? "allowed" : "refused",
                filter ? "allows" : "refuses",
                engine ? "allows" : "refuses"
            );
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
            if (disagree < 20) {
                printf("FAIL random [");
                Printable(text);
                printf(
                    "]: the filter %s, the engine's run %s\n",
                    filter ? "allows" : "refuses",
                    engine ? "allows" : "refuses"
                );
            }
            disagree++;
        }
    }
    printf(
        "%d random texts (%d allowed, %d refused): %d where the filter and the engine disagree\n",
        numRandom,
        allowed,
        numRandom - allowed,
        disagree
    );

    // C1: any bare variable (user-created OR whitelisted) whose name shadows a command/alias must be refused,
    // while intentional whitelisted commands such as ui_hud and local ui_hidemouse/ui_showmouse remain allowed.
    {
        cgi.Cmd_Exists = Cmd_Exists;
        Cmd_AddCommand("mymodvar", NULL);
        Cmd_AddCommand("r_fastsky", NULL);
        Cmd_AddCommand("ui_hud", NULL);
        Cmd_AddCommand("ui_hidemouse", NULL);
        Cmd_AddCommand("ui_showmouse", NULL);

        if (FilterAllows("mymodvar run anything")) {
            printf("FAIL C1: the filter allowed a user-created cvar that shadows a command\n");
            failed++;
        } else if (FilterAllows("r_fastsky 1")) {
            printf("FAIL C1: the filter allowed a whitelisted bare variable that shadows a command\n");
            failed++;
        } else if (!FilterAllows("set r_fastsky 1")) {
            printf("FAIL C1: explicit set of whitelisted variable should remain allowed\n");
            failed++;
        } else if (!FilterAllows("ui_hud 1")) {
            printf("FAIL C1: whitelisted ui_hud command should remain allowed\n");
            failed++;
        } else {
            cgs.localServer = qtrue;
            if (!FilterAllows("ui_hidemouse") || !FilterAllows("ui_showmouse")) {
                printf("FAIL C1: local ui_hidemouse/ui_showmouse commands should be allowed\n");
                failed++;
            } else {
                printf("C1: command-shadowing and explicit command allowlist checks: OK\n");
            }
            cgs.localServer = qfalse;
        }
        Cmd_RemoveCommand("mymodvar");
        Cmd_RemoveCommand("r_fastsky");
        Cmd_RemoveCommand("ui_hud");
        Cmd_RemoveCommand("ui_hidemouse");
        Cmd_RemoveCommand("ui_showmouse");
    }

    // Widget removal, commanddelay bypasses, and screenshot path/dimension restrictions
    {
        static const struct {
            const char *text;
            bool        allowed;
        } extraCases[] = {
            {"globalwidgetcommand view3d immediateremove",                              false},
            {"globalwidgetcommand view3d remove",                                       false},
            {"globalwidgetcommand view3d delete",                                       false},
            {"globalwidgetcommand hud_compass ImmediateRemove",                         false},
            {"globalwidgetcommand dm_console floatingwindow_close_pressed",             false},
            {"globalwidgetcommand view3d commanddelay 0 immediateremove",               false},
            {"globalwidgetcommand view3d commanddelay 0 stuffcommand \"quit\"",         false},
            {"globalwidgetcommand view3d commanddelay 0 hovercommand \"quit\"",         false},
            {"globalwidgetcommand view3d commanddelay 0 linkcvar sensitivity",          false},
            {"globalwidgetcommand view3d commanddelay 0 commanddelay 0 hide",           false},
            {"globalwidgetcommand view3d commanddelay 0",                               false},
            {"globalwidgetcommand btn hovercommand quit",                               false},
            {"globalwidgetcommand btn mouseawaycommand quit",                           false},
            {"globalwidgetcommand btn mouse_entered",                                   false},
            {"globalwidgetcommand btn mouse_exited",                                    false},
            {"globalwidgetcommand btn left_mouse_down",                                 false},
            {"globalwidgetcommand btn left_mouse_up",                                   false},
            {"globalwidgetcommand btn button_pressed",                                  false},
            {"globalwidgetcommand chk checked_command quit",                            false},
            {"globalwidgetcommand chk unchecked_command quit",                          false},
            {"globalwidgetcommand lst additem x quit",                                  false},
            {"globalwidgetcommand lst addconfigstringitem x quit",                      false},
            {"globalwidgetcommand mnu addpopup a b c quit",                             false},
            {"globalwidgetcommand w showcommand immediateremove",                       false},
            {"globalwidgetcommand w hidecommand immediateremove",                       false},
            {"globalwidgetcommand w widget_destroyed",                                  false},
            {"globalwidgetcommand dm_console deactivated",                              false},
            {"globalwidgetcommand sld autoinc",                                         false},
            {"globalwidgetcommand myhud commanddelay 1 hide",                           true },
            {"globalwidgetcommand myhud title \"hi\"",                                  true },
            {"globalwidgetcommand myhud enable",                                        true },
            {"globalwidgetcommand myhud fgcolor 1 1 1 1",                               true },
            {"globalwidgetcommand myhud linkcvar mymodvar",                             true },
            {"screenshot",                                                              true },
            {"screenshot silent",                                                       true },
            {"screenshot myshot",                                                       true },
            {"screenshot save/quick.sav",                                               false},
            {"screenshot ../autoexec.cfg",                                              false},
            {"screenshot \"foo;quit\"",                                                 false},
            {"screenshot foo 65536 65536",                                              false},
            {"screenshotJPEG save/x.jpg",                                               false},
            {"SETA mymodvar 1",                                                         false},
        };
        int before = failed;
        for (size_t k = 0; k < sizeof(extraCases) / sizeof(extraCases[0]); k++) {
            const bool got = FilterAllows(extraCases[k].text);
            const bool eng = EngineAllows(extraCases[k].text);
            if (got != extraCases[k].allowed || eng != extraCases[k].allowed) {
                printf("FAIL hardening [");
                Printable(extraCases[k].text);
                printf("]: expected %s, got filter=%s engine=%s\n", extraCases[k].allowed ? "allowed" : "refused",
                       got ? "allowed" : "refused", eng ? "allowed" : "refused");
                failed++;
            }
        }
        if (failed == before) {
            printf("hardening cases (%zu): OK\n", sizeof(extraCases) / sizeof(extraCases[0]));
        }
        cgi.Cmd_Exists = NULL;
    }

    return failed || disagree ? 1 : 0;
}
