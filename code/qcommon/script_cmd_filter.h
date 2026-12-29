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

// script_cmd_filter.h -- strict allowlist and statement validator for map script console commands
// (stuffcmd / stuffsrv). Shares statement splitting and tokenization with cmd.c via cmd_split.h.

#ifndef SCRIPT_CMD_FILTER_H
#define SCRIPT_CMD_FILTER_H

#include "q_shared.h"
#include "cmd_split.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef qboolean (*scriptCvarWritableFn_t)(const char *name);
typedef qboolean (*scriptCvarExistsFn_t)(const char *name);

static inline qboolean ScriptCmd_InList(const char *name, const char *const *list, size_t count)
{
    size_t i;

    if (!name || !name[0]) {
        return qfalse;
    }
    for (i = 0; i < count; i++) {
        if (!Q_stricmp(name, list[i])) {
            return qtrue;
        }
    }
    return qfalse;
}

// Fallback list of sensitive cvar names blocked for scripts even before registration.
static inline qboolean ScriptCvar_IsSensitiveName(const char *name)
{
    static const char *const sensitiveNames[] = {
        "rconPassword", "sv_privatePassword", "password", "g_password",
        "net_socksPassword", "net_socksUsername", "net_socksServer", "net_socksPort", "net_socksEnabled",
        "cl_cdkey", "sv_banFile", "com_pipefile", "cl_allowDownload", "sv_allowDownload", "sv_dlURL",
        "fs_basepath", "fs_homepath", "fs_homeconfigpath", "fs_homedatapath", "fs_homestatepath",
        "fs_steampath", "fs_gogpath", "fs_microsoftstorepath", "fs_apppath", "fs_game", "fs_basegame", "fs_filedir",
        "com_homepath", "com_basegame", "activeAction", "nextdemo", "nextmap", "sv_maplist",
        "g_lastsave", "rconAddress", "cl_timedemoLog", "config"
    };

    if (!name || !name[0]) {
        return qtrue;
    }
    return ScriptCmd_InList(name, sensitiveNames, ARRAY_LEN(sensitiveNames));
}

// Safe non-cvar commands allowed from map scripts (excludes exec, vstr, alias, writeconfig, map, quit, etc.).
static inline qboolean ScriptCmd_IsAllowedCommand(const char *name)
{
    static const char *const allowedCommands[] = {"echo", "wait", "say", "sayto", "tell"};
    return ScriptCmd_InList(name, allowedCommands, ARRAY_LEN(allowedCommands));
}

// Cvar-modifying commands allowed from map scripts, subject to isWritable(arg1) (excludes seta, unset, cvar_restart, print).
static inline qboolean ScriptCmd_IsAllowedCvarCommand(const char *name)
{
    static const char *const allowedCvarCommands[] = {
        "set", "sets", "setu", "toggle", "add", "subtract", "scale", "append", "bitset", "reset"
    };
    return ScriptCmd_InList(name, allowedCvarCommands, ARRAY_LEN(allowedCvarCommands));
}

// Evaluates a single tokenized command (argv0, optional argv1) against the script allowlist.
// Used both by the ingress text filter and by Cmd_ExecuteScriptString at execution time.
static inline qboolean ScriptCmd_IsCallAllowed(
    const char            *cmdName,
    const char            *arg1,
    scriptCvarWritableFn_t isWritable,
    scriptCvarExistsFn_t   cvarExists
)
{
    if (!cmdName || !cmdName[0]) {
        return qtrue;
    }

    if (ScriptCmd_IsAllowedCvarCommand(cmdName)) {
        return (arg1 && arg1[0] && isWritable && isWritable(arg1)) ? qtrue : qfalse;
    }

    if (ScriptCmd_IsAllowedCommand(cmdName)) {
        return qtrue;
    }

    // Bare "<cvar> [value]" only if it is an existing script-writable cvar
    if (cvarExists && isWritable && cvarExists(cmdName) && isWritable(cmdName)) {
        return qtrue;
    }

    return qfalse;
}

// Validates an entire raw text buffer as Cbuf_ExecuteScript will split and execute it.
// Rejects any disallowed statement, any statement >= MAX_CMD_LINE - 1, or any unclosed block comment.
static inline qboolean ScriptCmd_IsTextAllowed(
    const char            *text,
    scriptCvarWritableFn_t isWritable,
    scriptCvarExistsFn_t   cvarExists
)
{
    size_t    remaining;
    cmdScan_t scan = {qfalse, qfalse, 0};
    char      line[MAX_CMD_LINE];
    char      cmdName[MAX_CMD_LINE];
    char      arg1[MAX_CMD_LINE];

    if (!text) {
        return qfalse;
    }

    remaining = strlen(text);
    while (remaining > 0) {
        int         stmtLen = Cmd_StatementLength(text, (int)remaining, &scan);
        const char *p;

        if (stmtLen >= MAX_CMD_LINE - 1 || ((size_t)stmtLen == remaining && scan.block)) {
            return qfalse;
        }

        memcpy(line, text, (size_t)stmtLen);
        line[stmtLen] = '\0';

        if ((size_t)stmtLen == remaining) {
            text += remaining;
            remaining = 0;
        } else {
            text += stmtLen + 1;
            remaining -= (size_t)(stmtLen + 1);
        }

        p = line;
        if (!Cmd_StatementToken(&p, cmdName, sizeof(cmdName))) {
            continue;
        }
        Cmd_StatementToken(&p, arg1, sizeof(arg1));
        if (!ScriptCmd_IsCallAllowed(cmdName, arg1, isWritable, cvarExists)) {
            return qfalse;
        }
    }

    return qtrue;
}

#ifdef __cplusplus
}
#endif

#endif // SCRIPT_CMD_FILTER_H
