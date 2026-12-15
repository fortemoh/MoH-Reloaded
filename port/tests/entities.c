// SPDX-License-Identifier: GPL-2.0-or-later
#include "../../code/cgame/cg_ents.c"
#include <assert.h>

cg_t cg;
cgs_t cgs;
clientGameImport_t cgi;
static refEntity_t parent;
static snapshot_t snap;
static vec3_t lightPos, soundPos, velocity;
static int tags, updates, lights, listener, present;

qboolean CG_LightStyleColor(int style, int realtime, vec4_t color, qboolean clamp)
{
    abort();
}

static refEntity_t *find(int id) { return present && id == 5 ? &parent : NULL; }
static orientation_t tag(refEntity_t *model, int number)
{
    orientation_t t = {0};
    assert(model == &parent && number == 7);
    VectorSet(t.origin, 1, 2, 3);
    ++tags;
    return t;
}

static void light(const vec3_t pos, float radius, float r, float g, float b, int type)
{
    VectorCopy(pos, lightPos);
    ++lights;
}

static void sound(int number, const vec3_t pos, const vec3_t vel, qboolean local)
{
    VectorCopy(pos, soundPos);
    VectorCopy(vel, velocity);
    listener = local;
    ++updates;
}

int main(void)
{
    centity_t ent = {0};
    cg.snap = &snap;
    cgi.R_GetRenderEntity = find;
    cgi.TIKI_Orientation = tag;
    cgi.S_UpdateEntity = sound;
    cgi.R_AddLightToScene = light;
    ent.currentState.constantLight = 0x01ffffff;
    ent.currentState.parent = 5;
    ent.currentState.tag_num = 7;
    VectorSet(ent.currentState.pos.trDelta, 4, 5, 6);
    VectorSet(ent.lerpOrigin, 7, 8, 9);
    VectorSet(parent.origin, 10, 20, 30);
    AxisClear(parent.axis);

    CG_EntityEffects(&ent, qtrue);
    assert(!tags && lights == 1 && updates == 1 && !listener);
    assert(VectorCompare(lightPos, ent.lerpOrigin) && VectorCompare(soundPos, lightPos));
    assert(VectorCompare(velocity, ent.currentState.pos.trDelta));
    present = 1;
    CG_EntityEffects(&ent, qtrue);
    assert(tags == 1 && lights == 2 && updates == 2);
    assert(lightPos[0] == 11 && lightPos[1] == 22 && lightPos[2] == 33 && VectorCompare(lightPos, soundPos));
    CG_EntityEffects(&ent, qfalse); // script event
    assert(tags == 2 && lights == 3 && updates == 2);

    ent.currentState.constantLight = 0xffffff;
    snap.ps.clientNum = 5;
    CG_EntityEffects(&ent, qtrue);
    assert(tags == 2 && lights == 3 && updates == 3 && listener);
    assert(VectorCompare(soundPos, vec3_origin) && VectorCompare(velocity, vec3_origin));
    ent.currentState.solid = SOLID_BMODEL;
    cgs.inlineModelMidpoints[0][2] = 40;
    CG_EntityEffects(&ent, qtrue);
    assert(tags == 2 && updates == 4 && !listener && soundPos[2] == 49 && VectorCompare(velocity, vec3_origin));
    puts("Shared effect origins, missing parent, event, local sound and brush midpoint passed");
}
