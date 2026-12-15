// SPDX-License-Identifier: GPL-2.0-or-later
#include "../client.h"
#include "../snd_local.h"
#include "../snd_native_new.h"
#include <cassert>

clientConnection_t clc;
static int opens, closes, reads, loads, defaults;
long FS_FOpenFileRead(const char *name, fileHandle_t *file, qboolean, qboolean) {
    *file = 0;
    if (!strcmp(name, "sound/default.wav")) ++defaults;
    if (strstr(name, "missing") || !strcmp(name, "sound/default.wav")) return -1;
    *file = ++opens;
    return strstr(name, "empty") ? 0 : 47128;
}
void FS_FCloseFile(fileHandle_t file) { assert(file == opens); ++closes; }
size_t FS_Read(void *, size_t n, fileHandle_t) { reads += n; return n; }
long FS_ReadFile(const char *, void **) { return -1; }
void FS_FreeFile(void *) { abort(); }
void *Z_TagMalloc(int, int) { abort(); }
void Z_Free(void *) { abort(); }
void Com_Printf(const char *, ...) {}
void Com_DPrintf(const char *, ...) {}
void Com_Error(int, const char *, ...) { abort(); }
int Cvar_VariableIntegerValue(const char *) { return 0; }
int Q_stricmp(const char *a, const char *b) { return strcasecmp(a, b); }
void Q_strncpyz(char *out, const char *s, size_t n) { snprintf(out, n, "%s", s); }
size_t Com_sprintf(char *, size_t, const char *, ...) { abort(); }
void UI_LoadResource(const char *) { abort(); }
void S_NATIVE_SfxLoaded(sfx_t *sfx) {
    if (sfx->iFlags & SFX_FLAG_STREAMED) return;
    assert(S_IsResident(sfx) && !sfx->data && sfx->length == 47128);
    sfx->buffer = ++loads;
}

int main() {
    s_bSoundStarted = qtrue;
    s_numSfx = 1;
    strcpy(s_knownSfx[0].name, "default");
    const int effect = S_RegisterSound("test.mp3", 0, qtrue);
    assert(effect && S_RegisterSound("TEST.MP3", 0, qtrue) == effect);
    assert(!reads && opens == 1 && loads == 1);
    assert(!S_RegisterSound("missing.mp3", 0, qtrue));
    assert(!S_RegisterSound("empty.mp3", 0, qtrue));
    assert(defaults == 2 && opens == 2 && opens == closes);
    const int stream = S_RegisterSound("stream.mp3", 1, qtrue);
    assert(stream && !S_IsResident(&s_knownSfx[stream]) && opens == 2 && loads == 1);
    cvar_t cinematic = {}, ambient = {};
    s_cinematic = &cinematic;
    s_ambientVolume = &ambient;
    const char *name = "sound/vehicle/stuka_by02.mp3";
    const int muted = S_RegisterSound(name, 0, qtrue);
    assert(muted && (s_knownSfx[muted].iFlags & SFX_FLAG_UNREAD) && opens == 2);
    ambient.value = 1;
    assert(S_RegisterSound(name, 0, qtrue) == muted);
    ambient.value = 0;
    assert(S_RegisterSound(name, 0, qtrue) == muted);
    assert(!(s_knownSfx[muted].iFlags & SFX_FLAG_UNREAD) && loads == 2 && !reads && opens == closes);
    puts("MP3: resident reuse, missing and empty fallback, streaming and deferred registration passed");
}
