/*
===========================================================================
Copyright (C) 1999-2005 Id Software, Inc.

This file is part of Quake III Arena source code.

Quake III Arena source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

Quake III Arena source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Quake III Arena source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/
#ifndef CMD_SPLIT_H
#define CMD_SPLIT_H

#define MAX_CMD_LINE 8192

// The command buffer, key bindings, and command filters must agree on statement boundaries and tokens.
typedef struct {
    qboolean block, line;
    int comment; // first comment, or the end of the statement
} cmdScan_t;

static inline int Cmd_StatementLength(const char *text, int size, cmdScan_t *scan)
{
    int i, quoted = 0;
    scan->comment = size;
    for (i = 0; i < size; ++i) {
        if (text[i] == '"') {
            quoted ^= 1;
        }
        if (!quoted) {
            if (i + 1 < size) {
                if (!scan->block && !scan->line && text[i] == '/') {
                    scan->line = text[i + 1] == '/' ? qtrue : qfalse;
                    scan->block = text[i + 1] == '*' ? qtrue : qfalse;
                    if (scan->line || scan->block) {
                        scan->comment = i;
                    }
                } else if (scan->block && text[i] == '*' && text[i + 1] == '/') {
                    scan->block = qfalse;
                    ++i; // Cbuf drops the closing slash
                    break;
                }
            }
            if (!scan->line && !scan->block && text[i] == ';') {
                break;
            }
        }
        if (!scan->block && (text[i] == '\n' || text[i] == '\r')) {
            scan->line = qfalse;
            break;
        }
    }
    if (scan->comment > i) {
        scan->comment = i;
    }
    return i;
}

// Reads the next token from a single statement exactly as Cmd_TokenizeString2(text, qfalse) does.
static inline qboolean Cmd_StatementToken(const char **text, char *tok, size_t tokSize)
{
    const char *s   = *text;
    size_t      len = 0;

    if (!tok || tokSize == 0) {
        return qfalse;
    }

    while (1) {
        while (*s && (unsigned char)*s <= ' ') {
            s++;
        }
        if (!*s || (s[0] == '/' && s[1] == '/')) {
            tok[0] = '\0';
            *text  = s;
            return qfalse;
        }
        if (s[0] != '/' || s[1] != '*') {
            break;
        }
        while (*s && (s[0] != '*' || s[1] != '/')) {
            s++;
        }
        if (!*s) {
            tok[0] = '\0';
            *text  = s;
            return qfalse;
        }
        s += 2;
    }

    if (*s == '"') {
        for (s++; *s && *s != '"'; s++) {
            if (len + 1 < tokSize) {
                tok[len++] = *s;
            }
        }
        if (*s) {
            s++;
        }
    } else {
        for (; (unsigned char)*s > ' ' && *s != '"' && (s[0] != '/' || (s[1] != '/' && s[1] != '*')); s++) {
            if (len + 1 < tokSize) {
                tok[len++] = *s;
            }
        }
    }
    tok[len] = '\0';
    *text    = s;
    return qtrue;
}
#endif
