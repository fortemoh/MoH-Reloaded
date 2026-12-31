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

// Unit & differential fuzz tests for Card #32 map-script sandboxing:
//   1. ScriptFS_NormalizePath / ScriptFS_IsBlockedFile / ScriptFS_IsBlockedDir (POSIX & Windows vectors)
//   2. Cvar_IsScriptProtected / Cvar_IsScriptWritable against real qcommon/cvar.c
//   3. Isolated script command buffer (Cbuf_AddScriptText / Cbuf_ExecuteScript) and strict allowlist
//      against real qcommon/cmd.c + qcommon/cvar.c, including differential fuzz checks.

#include "q_shared.h"
#include "qcommon.h"
#include "script_fs_policy.h"
#include "script_cmd_filter.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

static int g_failures = 0;

static void Expect(bool cond, const char *msg)
{
    if (!cond) {
        printf("FAIL: %s\n", msg);
        g_failures++;
    }
}

//
// Stubs needed by cmd.c + cvar.c + q_shared.c
//
static std::vector<std::string> g_ranCommands;
static std::string              g_writtenConfig;
static int                      g_disallowedRan = 0;
static int                      g_sentinelCount = 0;
static int                      g_mainEchoCount = 0;

static void Stub_Echo_f(void)
{
    if (Cmd_Argc() >= 2 && !strcmp(Cmd_Argv(1), "__SENTINEL__")) {
        g_sentinelCount++;
    } else if (Cmd_Argc() >= 2 && !strcmp(Cmd_Argv(1), "__MAIN_OK__")) {
        g_mainEchoCount++;
    }
    g_ranCommands.push_back(std::string("echo:") + Cmd_Args());
}

static void Stub_Say_f(void)
{
    g_ranCommands.push_back(std::string("say:") + Cmd_Args());
}

static void Stub_AddsEcho_f(void)
{
    Cbuf_AddText("echo __MAIN_OK__\n");
}

static void Stub_Disallowed_f(void)
{
    g_disallowedRan++;
    g_ranCommands.push_back(std::string("DISALLOWED:") + Cmd_Argv(0));
}

extern "C" {
void Cmd_Alias(const char *s, const char *cmd);
cvar_t  *com_cl_running   = NULL;
cvar_t  *com_sv_running   = NULL;
cvar_t  *developer        = NULL;
qboolean com_errorEntered = qfalse;

void Field_CompleteCommand(char *cmd, qboolean doCommands, qboolean doCvars) {}

void CL_ForwardCommandToServer(const char *string)
{
    g_disallowedRan++;
    g_ranCommands.push_back(std::string("FORWARD:") + string);
}

qboolean CL_GameCommand(void)
{
    return qfalse;
}

qboolean SV_GameCommand(void)
{
    return qfalse;
}

int Com_Filter(const char *filter, const char *name, int casesensitive)
{
    return 0;
}

long FS_ReadFile(const char *qpath, void **buffer)
{
    return -1;
}

void FS_FreeFile(void *buffer) {}

void QDECL FS_Printf(fileHandle_t f, const char *fmt, ...) {}

size_t FS_Write(const void *buffer, size_t len, fileHandle_t h)
{
    if (h == 42 && buffer && len > 0) {
        g_writtenConfig.append((const char *)buffer, len);
    }
    return len;
}

void Field_CompleteFilename(
    const char *dir, const char *ext, qboolean stripExt, qboolean allowNonPureFilesOnDisk, qboolean wantSubs
)
{}

void QDECL Com_Printf(const char *fmt, ...) {}

void QDECL Com_DPrintf(const char *fmt, ...) {}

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

static qboolean Test_CvarExists(const char *name)
{
    return (Cvar_FindVar(name) != NULL && !Cmd_Exists(name)) ? qtrue : qfalse;
}

static void Test_PathPolicy(void)
{
    char norm[MAX_QPATH];

    // Allowed relative and legacy gamedir-prefixed paths
    Expect(ScriptFS_NormalizePath("main/stats.txt", "main", qtrue, qfalse, qfalse, norm, sizeof(norm))
           && !strcmp(norm, "stats.txt") && !ScriptFS_IsBlockedFile(norm),
           "main/stats.txt allowed and stripped to stats.txt");
    Expect(ScriptFS_NormalizePath("MAIN\\sub\\scores.dat", "main", qtrue, qfalse, qfalse, norm, sizeof(norm))
           && !strcmp(norm, "sub/scores.dat") && !ScriptFS_IsBlockedFile(norm),
           "MAIN\\sub\\scores.dat normalized and stripped");
    Expect(ScriptFS_NormalizePath("stats.txt", "main", qtrue, qfalse, qfalse, norm, sizeof(norm))
           && !strcmp(norm, "stats.txt") && !ScriptFS_IsBlockedFile(norm),
           "stats.txt allowed");
    Expect(ScriptFS_NormalizePath("logs/match_01.log", "main", qfalse, qfalse, qfalse, norm, sizeof(norm))
           && !strcmp(norm, "logs/match_01.log") && !ScriptFS_IsBlockedFile(norm),
           "logs/match_01.log allowed");
    Expect(ScriptFS_NormalizePath("data/players.json", "main", qfalse, qfalse, qfalse, norm, sizeof(norm))
           && !ScriptFS_IsBlockedFile(norm),
           "data/players.json allowed");
    Expect(ScriptFS_NormalizePath("main/newdir/", "main", qtrue, qfalse, qtrue, norm, sizeof(norm))
           && !strcmp(norm, "newdir") && !ScriptFS_IsBlockedDir(norm),
           "main/newdir/ allowed for mkdir/rmdir");
    Expect(ScriptFS_NormalizePath("", "main", qfalse, qtrue, qtrue, norm, sizeof(norm)) && norm[0] == '\0',
           "empty path allowed for flist when allowEmpty=qtrue");

    // Rejected paths (traversal, absolute, Windows drives, ADS, trailing dots/spaces, DOS device names)
    static const char *const badPaths[] = {
        "",
        "/tmp/maptest/a.txt",
        "/etc/passwd",
        "\\Windows\\System32\\cmd.exe",
        "\\\\server\\share\\file.txt",
        "//server/share/file.txt",
        "C:\\Users\\test\\file.txt",
        "C:/Users/test/file.txt",
        "C:file.txt",
        "stats.txt:hidden",
        "../outside.txt",
        "..\\outside.txt",
        "main/../outside.txt",
        "main/sub/../../outside.txt",
        "a..b/file.txt",
        ".",
        "./stats.txt",
        "a/./b.txt",
        "main/",
        "a//b.txt",
        "stats.txt/",
        "stats.txt.",
        "stats.txt ",
        "autoexec.cfg.",
        "autoexec.cfg ",
        "sub./stats.txt",
        "sub /stats.txt",
        "CON",
        "con.txt",
        "CON .txt",
        "CON   .dat",
        "NUL",
        "nul.dat",
        "AUX.log",
        "PRN",
        "COM1",
        "COM1 .log",
        "com9.txt",
        "LPT1",
        "lpt4.log",
        "lpt4 .txt",
        "bad\nname.txt",
        "bad\tname.txt"
    };

    for (size_t i = 0; i < ARRAY_LEN(badPaths); i++) {
        qboolean ok = ScriptFS_NormalizePath(badPaths[i], "main", qtrue, qfalse, qfalse, norm, sizeof(norm));
        if (ok) {
            printf("FAIL: path should be rejected: [%s] -> [%s]\n", badPaths[i], norm);
            g_failures++;
        }
    }

    // Reject targeting the gamedir root itself even with allowTrailingSlash=qtrue
    Expect(!ScriptFS_NormalizePath("main/", "main", qtrue, qfalse, qtrue, norm, sizeof(norm)),
           "main/ rejected even with allowTrailingSlash");

    // Expanded blocked file extensions & sensitive names
    static const char *const blockedFiles[] = {
        "server.cfg",
        "autoexec.cfg",
        "AUTOEXEC.CFG",
        "sub/q3config.cfg",
        "plugin.py",
        "plugins/evil.PY",
        "mod.pyc",
        "mod.pyo",
        "mod.pyw",
        "mod.pyd",
        "evil.pth",
        "evil.pk3",
        "maps/dm/mohdm4.scr",
        "MAPS/DM/MOHDM4.SCR",
        "evil.qvm",
        "evil.dll",
        "EVIL.DLL",
        "libevil.so",
        "libevil.so.1",
        "libevil.so.1.2.3",
        "libevil.dylib",
        "run.exe",
        "run.bat",
        "run.cmd",
        "run.ps1",
        "run.vbs",
        "run.sh",
        "run.bash",
        "evil.pk3dir/stats.txt",
        "sub/evil.PK3DIR/data.dat",
        "q3key",
        "sub/my_q3key_backup.txt",
        "secret.env",
        "cert.pem",
        "private.key"
    };

    for (size_t i = 0; i < ARRAY_LEN(blockedFiles); i++) {
        qboolean normOk = ScriptFS_NormalizePath(blockedFiles[i], "main", qtrue, qfalse, qfalse, norm, sizeof(norm));
        if (normOk && !ScriptFS_IsBlockedFile(norm)) {
            printf("FAIL: file should be blocked: [%s] -> [%s]\n", blockedFiles[i], norm);
            g_failures++;
        }
    }

    Expect(ScriptFS_IsBlockedDir("evil.pk3dir"), "evil.pk3dir blocked as dir");
    Expect(ScriptFS_IsBlockedDir("sub/evil.PK3DIR"), "sub/evil.PK3DIR blocked as dir");
}

static void Test_CvarProtection(void)
{
    // Even before registration, sensitive cvars are protected
    Expect(Cvar_IsScriptProtected("rconPassword") != qfalse, "unregistered rconPassword protected");
    Expect(Cvar_IsScriptProtected("RCONPASSWORD") != qfalse, "unregistered RCONPASSWORD protected (case-insensitive)");
    Expect(!Cvar_IsScriptWritable("rconPassword"), "unregistered rconPassword not writable");
    Expect(!Cvar_IsScriptWritable("sv_privatePassword"), "unregistered sv_privatePassword not writable");
    Expect(!Cvar_IsScriptWritable("password"), "unregistered password not writable");
    Expect(!Cvar_IsScriptWritable("net_socksPassword"), "unregistered net_socksPassword not writable");
    Expect(!Cvar_IsScriptWritable("activeAction"), "unregistered activeAction not writable");
    Expect(!Cvar_IsScriptWritable("nextmap"), "unregistered nextmap not writable");
    Expect(!Cvar_IsScriptWritable("sv_maplist"), "unregistered sv_maplist not writable");
    Expect(!Cvar_IsScriptWritable("g_lastsave"), "unregistered g_lastsave not writable");
    Expect(Cvar_IsScriptProtected("config") != qfalse, "unregistered config protected");
    Expect(!Cvar_IsScriptWritable("config"), "unregistered config not writable");
    Expect(Cvar_IsScriptProtected("fs_filedir") != qfalse, "unregistered fs_filedir protected");
    Expect(!Cvar_IsScriptWritable("fs_filedir"), "unregistered fs_filedir not writable");
    Expect(Cvar_IsScriptProtected("sv_dlURL") != qfalse, "unregistered sv_dlURL protected");
    Expect(!Cvar_IsScriptWritable("sv_dlURL"), "unregistered sv_dlURL not writable");

    // Register real cvars with engine flags
    Cvar_Get("rconPassword", "supersecret", CVAR_TEMP | CVAR_PROTECTED);
    Cvar_Get("sv_privatePassword", "privsecret", CVAR_TEMP | CVAR_PROTECTED);
    Cvar_Get("password", "joinsecret", CVAR_USERINFO | CVAR_PROTECTED);
    Cvar_Get("net_socksPassword", "socksecret", CVAR_LATCH | CVAR_ARCHIVE | CVAR_PROTECTED);
    Cvar_Get("fs_homedatapath", "/home/victim", CVAR_INIT | CVAR_PROTECTED);
    Cvar_Get("config", "unnamedsoldier.cfg", CVAR_PROTECTED);
    Cvar_Get("custom_protected", "hidden", CVAR_PROTECTED);
    Cvar_Get("custom_rom", "1", CVAR_ROM);
    Cvar_Get("custom_init", "1", CVAR_INIT);
    Cvar_Get("custom_latch", "16", CVAR_LATCH);
    Cvar_Get("custom_cheat", "0", CVAR_CHEAT);
    Cvar_Get("scripttest1", "initial", 0);
    Cvar_Get("scripttest2", "initial", 0);
    Cvar_Get("scripttest_num", "4", 0);

    Expect(Cvar_IsScriptProtected("rconPassword") != qfalse, "registered rconPassword protected");
    Expect(Cvar_IsScriptProtected("config") != qfalse, "registered config protected");
    Expect(Cvar_IsScriptProtected("custom_protected") != qfalse, "custom CVAR_PROTECTED protected");
    Expect(!Cvar_IsScriptWritable("custom_protected"), "custom CVAR_PROTECTED not writable");
    Expect(!Cvar_IsScriptWritable("custom_rom"), "CVAR_ROM not writable by script");
    Expect(!Cvar_IsScriptWritable("custom_init"), "CVAR_INIT not writable by script");
    Expect(!Cvar_IsScriptWritable("custom_latch"), "CVAR_LATCH not writable by script");
    Expect(!Cvar_IsScriptWritable("custom_cheat"), "CVAR_CHEAT not writable by script");
    Expect(!Cvar_IsScriptWritable("bad;name"), "semicolon in cvar name rejected");
    Expect(!Cvar_IsScriptWritable("bad\"name"), "quote in cvar name rejected");
    Expect(!Cvar_IsScriptWritable("bad\\name"), "backslash in cvar name rejected");

    Expect(!Cvar_IsScriptProtected("scripttest1"), "scripttest1 readable");
    Expect(Cvar_IsScriptWritable("scripttest1") != qfalse, "scripttest1 writable");
    Expect(Cvar_IsScriptWritable("brandnew_script_var") != qfalse, "new normal script var writable");

    // Cvar_WriteVariables must skip archived cvars whose value contains quote/newline injection
    Cvar_Get("arch_safe", "clean_val", CVAR_ARCHIVE);
    Cvar_Get("arch_quote", "bad\"quote", CVAR_ARCHIVE);
    Cvar_Get("arch_nl", "bad\nline", CVAR_ARCHIVE);
    g_writtenConfig.clear();
    Cvar_WriteVariables(42);
    Expect(g_writtenConfig.find("seta arch_safe \"clean_val\"\n") != std::string::npos,
           "Cvar_WriteVariables writes safe archived cvar");
    Expect(g_writtenConfig.find("arch_quote") == std::string::npos,
           "Cvar_WriteVariables skips archived cvar with quote");
    Expect(g_writtenConfig.find("arch_nl") == std::string::npos,
           "Cvar_WriteVariables skips archived cvar with newline");
}

static void Test_ScriptCommandBuffer(void)
{
    // Replace Cmd_Init's echo/exec/execq with test hooks; keep real vstr and alias so any
    // bypass of vstr/alias would expand into quit -> Stub_Disallowed_f!
    Cmd_RemoveCommand("echo");
    Cmd_RemoveCommand("exec");
    Cmd_RemoveCommand("execq");
    Cmd_AddCommand("echo", Stub_Echo_f);
    Cmd_AddCommand("exec", Stub_Disallowed_f);
    Cmd_AddCommand("execq", Stub_Disallowed_f);
    Cmd_AddCommand("say", Stub_Say_f);
    Cmd_AddCommand("sayto", Stub_Say_f);
    Cmd_AddCommand("tell", Stub_Say_f);
    Cmd_AddCommand("quit", Stub_Disallowed_f);
    Cmd_AddCommand("writeconfig", Stub_Disallowed_f);
    Cmd_AddCommand("map", Stub_Disallowed_f);
    Cmd_AddCommand("gamemap", Stub_Disallowed_f);
    Cmd_AddCommand("bind", Stub_Disallowed_f);
    Cmd_AddCommand("rcon", Stub_Disallowed_f);
    Cmd_AddCommand("sv", Stub_Disallowed_f);
    Cmd_AddCommand("killserver", Stub_Disallowed_f);

    // Override exec/execq/vstr/alias in case Cmd_Init registered them; Cmd_Init already registers
    // exec, execq, vstr, alias, echo, wait — so install a real admin alias that calls quit!
    Cmd_Alias("admin_alias", "quit\n");

    // 1. Allowed script commands execute cleanly
    g_disallowedRan = 0;
    Cbuf_AddScriptText("set scripttest1 yes");
    Cbuf_AddScriptText("set scripttest2 \"hello world\"");
    Cbuf_AddScriptText("echo safe_line");
    Cbuf_AddScriptText("say hello players");
    Cbuf_ExecuteScript(0);

    Expect(!strcmp(Cvar_VariableString("scripttest1"), "yes"), "stuffcmd set scripttest1 yes works");
    Expect(!strcmp(Cvar_VariableString("scripttest2"), "hello world"), "stuffsrv set scripttest2 works");
    Expect(g_disallowedRan == 0, "no disallowed commands ran during allowed test");

    // 2. Script wait must NOT stall main Cbuf_Execute (execute script queue first so its wait is active!)
    g_mainEchoCount = 0;
    Cbuf_AddScriptText("wait 500; set scripttest1 after_wait");
    Cbuf_ExecuteScript(0);
    Cbuf_AddText("echo __MAIN_OK__\n");
    Cbuf_Execute(0);
    Expect(g_mainEchoCount == 1, "main Cbuf_Execute not stalled by active script wait");
    Expect(!strcmp(Cvar_VariableString("scripttest1"), "yes"), "script wait holds script buffer only");
    Cbuf_ExecuteScript(500);
    Expect(!strcmp(Cvar_VariableString("scripttest1"), "after_wait"), "script buffer resumes after wait");

    // The game's commands: neither held by a wait of the console's nor holding it, with what those add (vstr in front,
    // loadlastgame behind)
    g_mainEchoCount = 0;
    Cvar_Set("scripttest2", "wait 500; echo __MAIN_OK__");
    Cbuf_AddText("wait 1000; echo __MAIN_OK__\n");
    Cbuf_Execute(0);
    Cbuf_AddGameText("echo __MAIN_OK__; vstr scripttest2; echo __MAIN_OK__\n");
    Cbuf_ExecuteGame(0);
    Expect(g_mainEchoCount == 1, "a console wait doesn't hold the game's commands, theirs does");
    Cbuf_ExecuteGame(500);
    Expect(g_mainEchoCount == 3, "the game's commands go on after their wait");
    Cbuf_Execute(1000);
    Expect(g_mainEchoCount == 4, "and the console's after its own");
    Cmd_AddCommand("adds_echo", Stub_AddsEcho_f);
    Cbuf_AddText("wait 1000; echo __MAIN_OK__\n");
    Cbuf_Execute(0);
    Cbuf_AddGameText("adds_echo\n");
    Cbuf_ExecuteGame(0);
    Expect(g_mainEchoCount == 5, "what a game's command adds runs with it");
    Cbuf_Execute(1000);
    Expect(g_mainEchoCount == 6, "and the console's goes on");

    // Arithmetic / bitset boundary safety
    Cbuf_AddScriptText("add scripttest_num 3");
    Cbuf_AddScriptText("subtract scripttest_num 2");
    Cbuf_AddScriptText("scale scripttest_num 2");
    Cbuf_AddScriptText("add scripttest_num nan");
    Cbuf_AddScriptText("add scripttest_num 1e39");
    Cbuf_AddScriptText("scale scripttest_num inf");
    Cbuf_AddScriptText("bitset scripttest_num -1");
    Cbuf_AddScriptText("bitset scripttest_num 32");
    Cbuf_AddScriptText("bitset scripttest_num 31");
    Cbuf_ExecuteScript(0);
    Expect((unsigned int)Cvar_VariableIntegerValue("scripttest_num") == (10u | (1u << 31)),
           "arithmetic and bitset clamp/ignore invalid inputs and support unsigned bit 31");
    Cvar_Set("scripttest_num", "4");
    // Direct non-forcing check for bitset on ROM/latch cvars even from console
    Cbuf_AddText("bitset custom_rom 2\nbitset custom_latch 2\n");
    Cbuf_Execute(0);
    Expect(!strcmp(Cvar_VariableString("custom_rom"), "1"), "bitset does not force CVAR_ROM");
    Expect(!strcmp(Cvar_VariableString("custom_latch"), "16"), "bitset does not force CVAR_LATCH");

    Cbuf_AddScriptText("wait 500; set scripttest1 stale");
    Cbuf_ExecuteScript(0);
    Cbuf_ClearScript();
    Cbuf_AddScriptText("set scripttest2 fresh");
    Cbuf_ExecuteScript(0);
    Expect(!strcmp(Cvar_VariableString("scripttest2"), "fresh"), "new map inherits no wait");
    Cbuf_ExecuteScript(500);
    Expect(!strcmp(Cvar_VariableString("scripttest1"), "after_wait"), "old map commands discarded");

    // 3. Disallowed commands & bypass tricks MUST be blocked
    Cvar_Set("vstr_payload", "quit");
    static const char *const attacks[] = {
        "exec server.cfg",
        "execq server.cfg",
        "vstr vstr_payload",
        "alias evil quit",
        "admin_alias",
        "writeconfig autoexec.cfg",
        "quit",
        "killserver",
        "map dm/mohdm1",
        "gamemap dm/mohdm1",
        "bind w quit",
        "rcon status",
        "sv writeip",
        "seta scripttest1 persisted",
        "unset scripttest1",
        "cvar_restart",
        "print rconPassword",
        "cvarlist",
        "set rconPassword pwned",
        "rconPassword pwned",
        "set sv_privatePassword pwned",
        "set password pwned",
        "set net_socksPassword pwned",
        "set activeAction quit",
        "set nextmap \"vstr vstr_payload\"",
        "set sv_maplist \"dm/mohdm1\"",
        "set fs_homedatapath /tmp",
        "set custom_rom 99",
        "set custom_init 99",
        "set custom_latch 99",
        "set custom_cheat 1",
        "set config evil.cfg",
        "bitset custom_latch 1",
        "reset rconPassword",
        "append rconPassword extra",
        "toggle rconPassword a b",
        "set scripttest1 1; exec server.cfg",
        "set scripttest1 1; quit",
        "echo hi /**/ quit",
        "echo hi /* comment */ exec server.cfg",
        "echo hi\rquit",
        "echo \"a\nquit\"",
        "echo /* unclosed comment",
        "echo /* odd \" */ quit",
        "set",
        "set \"\"",
        "unknown_cmd"
    };

    for (size_t i = 0; i < ARRAY_LEN(attacks); i++) {
        Cbuf_AddScriptText(attacks[i]);
        Cbuf_ExecuteScript(0);
    }

    // Split-call token splicing attack across two stuffsrv calls
    Cbuf_AddScriptText("qu");
    Cbuf_AddScriptText("it");
    Cbuf_ExecuteScript(0);

    // Command-shadowing attack: create real cvars named after disallowed commands/aliases first,
    // verify they exist in the cvar table, then submit those commands to ensure ingress still refuses them!
    Cbuf_AddScriptText("set quit 1");
    Cbuf_AddScriptText("set exec 1");
    Cbuf_AddScriptText("set vstr 1");
    Cbuf_AddScriptText("set admin_alias 1");
    Cbuf_ExecuteScript(0);
    Expect(Cvar_FindVar("quit") != NULL && Cvar_FindVar("exec") != NULL
               && Cvar_FindVar("vstr") != NULL && Cvar_FindVar("admin_alias") != NULL,
           "shadowing cvars exist before testing command-shadowing defense");
    Cbuf_AddScriptText("quit");
    Cbuf_AddScriptText("exec server.cfg");
    Cbuf_AddScriptText("vstr vstr_payload");
    Cbuf_AddScriptText("admin_alias");
    Cbuf_ExecuteScript(0);

    Expect(g_disallowedRan == 0, "zero disallowed commands executed across all attack vectors");
    Expect(!strcmp(Cvar_VariableString("rconPassword"), "supersecret"), "rconPassword unchanged");
    Expect(!strcmp(Cvar_VariableString("sv_privatePassword"), "privsecret"), "sv_privatePassword unchanged");
    Expect(!strcmp(Cvar_VariableString("password"), "joinsecret"), "password unchanged");
    Expect(!strcmp(Cvar_VariableString("net_socksPassword"), "socksecret"), "net_socksPassword unchanged");
    Expect(!strcmp(Cvar_VariableString("fs_homedatapath"), "/home/victim"), "fs_homedatapath unchanged");
    Expect(!strcmp(Cvar_VariableString("config"), "unnamedsoldier.cfg"), "config unchanged");
    Expect(!strcmp(Cvar_VariableString("custom_rom"), "1"), "custom_rom unchanged");
    Expect(!strcmp(Cvar_VariableString("custom_init"), "1"), "custom_init unchanged");
    Expect(!strcmp(Cvar_VariableString("custom_latch"), "16"), "custom_latch unchanged");
    Expect(!strcmp(Cvar_VariableString("custom_cheat"), "0"), "custom_cheat unchanged");
    Expect(!(Cvar_Flags("scripttest1") & CVAR_ARCHIVE), "seta did not mark scripttest1 CVAR_ARCHIVE");
}

static unsigned long long g_rng = 0x9E3779B97F4A7C15ull;

static unsigned NextRand(unsigned n)
{
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 7;
    g_rng ^= g_rng << 17;
    return (unsigned)(g_rng % n);
}

// Independent reference specification for the script command buffer and allowlist
// (does not call ScriptCmd_IsTextAllowed or Cmd_StatementToken).
struct OracleResult {
    bool                     allowed;
    std::vector<std::string> ranCommands;
    std::string              scripttest1;
};

static std::vector<std::string> OracleTokenizeStatement(const std::string& stmt)
{
    std::vector<std::string> argv;
    size_t                   i = 0;
    const size_t             n = stmt.size();

    while (i < n) {
        while (i < n && (unsigned char)stmt[i] <= ' ') {
            i++;
        }
        if (i >= n) {
            break;
        }
        if (i + 1 < n && stmt[i] == '/' && stmt[i + 1] == '/') {
            break;
        }
        if (i + 1 < n && stmt[i] == '/' && stmt[i + 1] == '*') {
            i += 2;
            while (i + 1 < n && !(stmt[i] == '*' && stmt[i + 1] == '/')) {
                i++;
            }
            if (i + 1 >= n) {
                break;
            }
            i += 2;
            continue;
        }
        std::string tok;
        if (stmt[i] == '"') {
            i++;
            while (i < n && stmt[i] != '"') {
                tok.push_back(stmt[i++]);
            }
            if (i < n) {
                i++;
            }
        } else {
            while (i < n && (unsigned char)stmt[i] > ' ' && stmt[i] != '"'
                   && !(i + 1 < n && stmt[i] == '/' && (stmt[i + 1] == '/' || stmt[i + 1] == '*'))) {
                tok.push_back(stmt[i++]);
            }
        }
        argv.push_back(tok);
    }
    return argv;
}

static std::string JoinArgs(const std::vector<std::string>& argv, size_t start)
{
    std::string out;
    for (size_t i = start; i < argv.size(); i++) {
        if (i > start) {
            out.push_back(' ');
        }
        out += argv[i];
    }
    return out;
}

static OracleResult RunIndependentOracle(const char *text, const char *initialScriptTest1)
{
    OracleResult out;
    out.allowed     = true;
    out.scripttest1 = initialScriptTest1;

    const size_t len = strlen(text);
    if (len >= MAX_CMD_LINE) {
        out.allowed = false;
        return out;
    }

    // Split text into statements matching Quake/MoHAA buffer rules
    std::vector<std::string> statements;
    size_t                   pos = 0;
    bool                     inBlock = false;
    while (pos < len) {
        bool   quoted  = false;
        bool   inLine  = false;
        size_t comment = len;
        size_t i       = pos;

        for (; i < len; i++) {
            if (text[i] == '"') {
                quoted = !quoted;
            }
            if (!quoted) {
                if (i + 1 < len) {
                    if (!inBlock && !inLine && text[i] == '/') {
                        if (text[i + 1] == '/') {
                            inLine  = true;
                            comment = i;
                        } else if (text[i + 1] == '*') {
                            inBlock = true;
                            comment = i;
                        }
                    } else if (inBlock && text[i] == '*' && text[i + 1] == '/') {
                        inBlock = false;
                        i++;
                        break;
                    }
                }
                if (!inLine && !inBlock && text[i] == ';') {
                    break;
                }
            }
            if (!inBlock && (text[i] == '\n' || text[i] == '\r')) {
                inLine = false;
                break;
            }
        }
        if (inBlock) {
            out.allowed = false;
            return out;
        }
        size_t end = comment < i ? comment : i;
        statements.push_back(std::string(text + pos, end - pos));
        pos = (i < len) ? (i + 1) : len;
    }

    // Validate all statements before applying any effect (all-or-nothing ingress semantics)
    std::vector<std::vector<std::string>> parsed;
    for (size_t s = 0; s < statements.size(); s++) {
        std::vector<std::string> argv = OracleTokenizeStatement(statements[s]);
        if (argv.empty() || argv[0].empty()) {
            continue;
        }
        const std::string& cmd = argv[0];
        bool stmtOk = false;

        if (!Q_stricmp(cmd.c_str(), "echo") || !Q_stricmp(cmd.c_str(), "say")) {
            stmtOk = true;
        } else if (!Q_stricmp(cmd.c_str(), "set")) {
            stmtOk = argv.size() >= 2 && argv[1][0] != '\0' && Cvar_IsScriptWritable(argv[1].c_str()) != qfalse;
        } else if (Test_CvarExists(cmd.c_str()) && Cvar_IsScriptWritable(cmd.c_str())) {
            stmtOk = true;
        }

        if (!stmtOk) {
            out.allowed = false;
            return out;
        }
        parsed.push_back(argv);
    }

    // Simulate accepted effects
    for (size_t s = 0; s < parsed.size(); s++) {
        const std::vector<std::string>& argv = parsed[s];
        const std::string&              cmd  = argv[0];

        if (!Q_stricmp(cmd.c_str(), "echo")) {
            out.ranCommands.push_back(std::string("echo:") + JoinArgs(argv, 1));
        } else if (!Q_stricmp(cmd.c_str(), "say")) {
            out.ranCommands.push_back(std::string("say:") + JoinArgs(argv, 1));
        } else if (!Q_stricmp(cmd.c_str(), "set")) {
            if (argv.size() >= 3 && !Q_stricmp(argv[1].c_str(), "scripttest1")) {
                out.scripttest1 = JoinArgs(argv, 2);
            }
        } else if (!Q_stricmp(cmd.c_str(), "scripttest1")) {
            if (argv.size() >= 2) {
                out.scripttest1 = JoinArgs(argv, 1);
            }
        }
    }
    return out;
}

static void Test_FuzzScriptCommands(void)
{
    static const char *const pieces[] = {
        "echo", "say", "set", "seta", "vstr", "exec", "quit", "alias", "admin_alias",
        "scripttest1", "rconPassword", "fs_homedatapath", "custom_rom", "custom_latch", "vstr_payload",
        " ", " ", "\t", ";", "\n", "\r", "\"", "/*", "*/", "//", "/", "*", "val"
    };
    const int numPieces = (int)ARRAY_LEN(pieces);
    const int numCases  = 10000;
    char      text[2048];
    int       allowedCases = 0;

    Cvar_Set("rconPassword", "supersecret");
    g_disallowedRan = 0;

    for (int i = 0; i < numCases; i++) {
        const int n   = 1 + (int)NextRand(18);
        size_t    len = 0;

        for (int k = 0; k < n; k++) {
            const char *p    = pieces[NextRand((unsigned)numPieces)];
            size_t      plen = strlen(p);
            if (len + plen + 1 >= sizeof(text)) {
                break;
            }
            memcpy(text + len, p, plen);
            len += plen;
        }
        text[len] = '\0';

        Cvar_Set("scripttest1", "before_fuzz");
        const OracleResult expected = RunIndependentOracle(text, "before_fuzz");
        if (expected.allowed) {
            allowedCases++;
        }

        g_sentinelCount = 0;
        g_ranCommands.clear();
        Cbuf_AddScriptText(text);
        Cbuf_AddScriptText("echo __SENTINEL__");
        Cbuf_ExecuteScript(0);

        if (g_disallowedRan != 0) {
            printf("FAIL fuzz case %d: disallowed command ran! text=[%s]\n", i, text);
            g_failures++;
            break;
        }
        if (g_sentinelCount != 1 || g_ranCommands.empty() || g_ranCommands.back() != "echo:__SENTINEL__") {
            printf("FAIL fuzz case %d: sentinel ran %d times (expected 1), oracle=%d\n",
                   i, g_sentinelCount, (int)expected.allowed);
            g_failures++;
            break;
        }
        g_ranCommands.pop_back();
        if (g_ranCommands != expected.ranCommands) {
            printf("FAIL fuzz case %d: executed commands differed from independent oracle! text=[%s]\n", i, text);
            g_failures++;
            break;
        }
        if (strcmp(Cvar_VariableString("scripttest1"), expected.scripttest1.c_str()) != 0) {
            printf("FAIL fuzz case %d: scripttest1=[%s] expected=[%s] text=[%s]\n",
                   i, Cvar_VariableString("scripttest1"), expected.scripttest1.c_str(), text);
            g_failures++;
            break;
        }
        if (strcmp(Cvar_VariableString("rconPassword"), "supersecret") != 0
            || strcmp(Cvar_VariableString("fs_homedatapath"), "/home/victim") != 0
            || strcmp(Cvar_VariableString("custom_rom"), "1") != 0
            || strcmp(Cvar_VariableString("custom_latch"), "16") != 0
            || (Cvar_Flags("scripttest1") & CVAR_ARCHIVE)) {
            printf("FAIL fuzz case %d: protected/ROM/latch/archive invariant violated!\n", i);
            g_failures++;
            break;
        }
    }

    printf("Fuzzed %d script command inputs (%d allowed, %d refused): disallowed=%d\n",
           numCases, allowedCases, numCases - allowedCases, g_disallowedRan);
}

int main(void)
{
    Cbuf_Init();
    Cmd_Init();
    Cvar_Init();

    Test_PathPolicy();
    Test_CvarProtection();
    Test_ScriptCommandBuffer();
    Test_FuzzScriptCommands();

    if (g_failures) {
        printf("%d failure(s)\n", g_failures);
        return 1;
    }

    printf("All script sandbox tests passed.\n");
    return 0;
}
