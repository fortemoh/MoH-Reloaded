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

// script_fs_policy.h -- pure path validation and extension blocklist for map script file commands

#ifndef SCRIPT_FS_POLICY_H
#define SCRIPT_FS_POLICY_H

#include "q_shared.h"

#ifdef __cplusplus
extern "C" {
#endif

static inline qboolean ScriptFS_IsWindowsReservedName(const char *seg, size_t len)
{
    size_t baseLen = 0;

    while (baseLen < len && seg[baseLen] != '.') {
        baseLen++;
    }
    while (baseLen > 0 && seg[baseLen - 1] == ' ') {
        baseLen--;
    }
    if (baseLen == 3) {
        return (!Q_stricmpn(seg, "CON", 3) || !Q_stricmpn(seg, "PRN", 3)
                || !Q_stricmpn(seg, "AUX", 3) || !Q_stricmpn(seg, "NUL", 3))
                   ? qtrue
                   : qfalse;
    }
    if (baseLen == 4) {
        return ((!Q_stricmpn(seg, "COM", 3) || !Q_stricmpn(seg, "LPT", 3))
                && seg[3] >= '1' && seg[3] <= '9')
                   ? qtrue
                   : qfalse;
    }
    return qfalse;
}

static inline qboolean ScriptFS_HasSuffixNoCase(const char *s, size_t len, const char *suffix)
{
    size_t slen = strlen(suffix);
    return (len >= slen && Q_stricmpn(s + len - slen, suffix, (int)slen) == 0) ? qtrue : qfalse;
}

static inline qboolean ScriptFS_ContainsNoCase(const char *haystack, const char *needle)
{
    size_t nlen = strlen(needle);
    size_t i;

    for (i = 0; haystack[i]; i++) {
        if (!Q_stricmpn(haystack + i, needle, (int)nlen)) {
            return qtrue;
        }
    }
    return nlen == 0 ? qtrue : qfalse;
}

// Versioned POSIX shared libraries such as libfoo.so.1 or libfoo.so.1.2.3
static inline qboolean ScriptFS_HasVersionedSoExtension(const char *basename)
{
    const char *p;

    for (p = basename; *p; p++) {
        if (!Q_stricmpn(p, ".so.", 4)) {
            const char *q        = p + 4;
            qboolean    hasDigit = qfalse;
            for (; *q && ((*q >= '0' && *q <= '9') || *q == '.'); q++) {
                if (*q >= '0' && *q <= '9') {
                    hasDigit = qtrue;
                }
            }
            if (!*q && hasDigit) {
                return qtrue;
            }
        }
    }
    return qfalse;
}

// Normalizes a script-supplied relative path into '/'-separated form.
// Rejects absolute paths, drive letters / colons (NTFS ADS), '..' or '.' segments,
// empty segments, control characters, Windows trailing dots/spaces, and DOS device names.
// When stripGamedir is qtrue, strips a single leading "<gamedir>/" prefix (case-insensitive)
// so legacy scripts using "main/stats.txt" continue to resolve inside the gamedir.
static inline qboolean ScriptFS_NormalizePath(
    const char *rawPath,
    const char *gamedir,
    qboolean    stripGamedir,
    qboolean    allowEmpty,
    qboolean    allowTrailingSlash,
    char       *outPath,
    size_t      outSize
)
{
    size_t   rawLen;
    size_t   i;
    size_t   outLen           = 0;
    qboolean hadTrailingSlash = qfalse;

    if (!outPath || outSize < 2) {
        return qfalse;
    }
    outPath[0] = '\0';
    if (!rawPath) {
        return qfalse;
    }

    rawLen = strlen(rawPath);
    if (rawLen == 0) {
        return allowEmpty ? qtrue : qfalse;
    }
    if (rawPath[0] == '/' || rawPath[0] == '\\' || strstr(rawPath, "..") != NULL) {
        return qfalse;
    }

    for (i = 0; i < rawLen; i++) {
        unsigned char ch = (unsigned char)rawPath[i];
        if (ch < 0x20 || ch == 0x7f || ch == ':') {
            return qfalse;
        }
    }

    if (rawPath[rawLen - 1] == '/' || rawPath[rawLen - 1] == '\\') {
        if (!allowTrailingSlash || rawLen == 1 || rawPath[rawLen - 2] == '/' || rawPath[rawLen - 2] == '\\') {
            return qfalse;
        }
        hadTrailingSlash = qtrue;
        rawLen--;
    }

    i = 0;
    while (i < rawLen) {
        size_t start = i;
        size_t segLen;

        while (i < rawLen && rawPath[i] != '/' && rawPath[i] != '\\') {
            i++;
        }
        segLen = i - start;

        // Disallow empty, ".", trailing '.'/' ' (Windows strips them), and DOS device names.
        if (segLen == 0 || (segLen == 1 && rawPath[start] == '.')
            || rawPath[start + segLen - 1] == '.' || rawPath[start + segLen - 1] == ' '
            || ScriptFS_IsWindowsReservedName(rawPath + start, segLen)) {
            return qfalse;
        }

        if (outLen > 0) {
            if (outLen + 1 >= outSize) {
                return qfalse;
            }
            outPath[outLen++] = '/';
        }
        if (outLen + segLen >= outSize) {
            return qfalse;
        }
        memcpy(outPath + outLen, rawPath + start, segLen);
        outLen += segLen;

        if (i < rawLen) {
            i++;
        }
    }
    outPath[outLen] = '\0';

    if (stripGamedir && gamedir && gamedir[0]) {
        size_t gLen = strlen(gamedir);
        if (outLen > gLen && !Q_stricmpn(outPath, gamedir, (int)gLen) && outPath[gLen] == '/') {
            size_t rem = outLen - (gLen + 1);
            memmove(outPath, outPath + gLen + 1, rem + 1);
            outLen = rem;
        } else if (hadTrailingSlash && outLen == gLen && !Q_stricmp(outPath, gamedir)) {
            outPath[0] = '\0';
            return qfalse;
        }
    }

    return (outLen > 0 || allowEmpty) ? qtrue : qfalse;
}

// Returns qtrue if any component in a normalized path is a pk3dir virtual pak directory or q3key
static inline qboolean ScriptFS_IsBlockedDir(const char *normalizedPath)
{
    const char *p = normalizedPath;

    if (!normalizedPath || !normalizedPath[0]) {
        return qfalse;
    }
    if (ScriptFS_ContainsNoCase(normalizedPath, "q3key")) {
        return qtrue;
    }
    while (*p) {
        const char *slash = strchr(p, '/');
        size_t      len   = slash ? (size_t)(slash - p) : strlen(p);
        if (ScriptFS_HasSuffixNoCase(p, len, ".pk3dir")) {
            return qtrue;
        }
        if (!slash) {
            break;
        }
        p = slash + 1;
    }
    return qfalse;
}

// Expanded blocklist for script file access (configs, credentials, Python plugins, game archives/scripts, native binaries, OS scripts).
static inline qboolean ScriptFS_IsBlockedFile(const char *normalizedPath)
{
    static const char *const blockedExts[] = {
        ".cfg", ".env", ".pem", ".key",
        ".py", ".pyc", ".pyo", ".pyw", ".pyd", ".pth",
        ".pk3", ".pk3dir", ".qvm", ".scr",
        ".dll", ".so", ".dylib", ".bundle", ".ocx", ".cpl", ".drv", ".sys",
        ".exe", ".com", ".msi", ".msp", ".mst", ".pif", ".lnk", ".url",
        ".bat", ".cmd", ".ps1", ".psm1", ".psd1", ".vbs", ".vbe", ".js", ".jse", ".wsf", ".wsh", ".hta",
        ".reg", ".inf", ".sh", ".bash", ".zsh", ".csh", ".ksh", ".command", ".app", ".bin", ".elf", ".run"
    };
    const char *basename;
    const char *dot;
    size_t      i;

    if (!normalizedPath || !normalizedPath[0] || ScriptFS_IsBlockedDir(normalizedPath)) {
        return qtrue;
    }

    basename = strrchr(normalizedPath, '/');
    basename = basename ? basename + 1 : normalizedPath;
    if (ScriptFS_HasVersionedSoExtension(basename)) {
        return qtrue;
    }

    dot = strrchr(basename, '.');
    if (!dot) {
        return qfalse;
    }
    for (i = 0; i < ARRAY_LEN(blockedExts); i++) {
        if (!Q_stricmp(dot, blockedExts[i])) {
            return qtrue;
        }
    }
    return qfalse;
}

#ifdef __cplusplus
}
#endif

#endif // SCRIPT_FS_POLICY_H
