// SPDX-License-Identifier: GPL-2.0-or-later
#include "../tr_sphere_shade.cpp"
#include <cassert>

trGlobals_t tr;
backEndState_t backEnd;
refimport_t ri;
static backEndData_t data;
backEndData_t *backEndData = &data;

static void add(int id, int parent, float x)
{
    refEntity_t entity = {};
    entity.reType = RT_MODEL;
    entity.entityNumber = id;
    entity.lightingOrigin[0] = x;
    AxisClear(entity.axis);
    RE_AddRefEntityToScene(&entity, parent);
}

static int red(trRefEntity_t *entity)
{
    backEnd.currentEntity = entity;
    RB_SetupEntityGridLighting();
    assert(entity->bLightGridCalculated);
    return ((byte *)&entity->iGridLighting)[0];
}

int main()
{
    tr.registered = qtrue;
    tr.identityLight = 1;
    tr.identityLightByte = 255;
    R_InitNextFrame();
    add(10, ENTITYNUM_NONE, 90);
    add(77, ENTITYNUM_NONE, 10);
    RE_ClearScene();
    add(10, ENTITYNUM_NONE, 10);
    add(20, 10, 50);
    add(30, 20, 60);
    add(40, 10, 70);
    add(50, 77, 80); // parent exists only in the earlier scene

    trRefEntity_t *scene = data.entities + 2;
    backEnd.refdef.entities = scene;
    backEnd.refdef.num_entities = 5;
    assert(RE_GetRenderEntity(10) == &scene[0].e);
    assert(!RE_GetRenderEntity(77));
    assert(RE_GetRenderEntity(30)->parentEntity == 1);
    assert(scene[4].e.parentEntity == ENTITYNUM_NONE);
    for (int i = 0; i < 4; ++i)
        assert(R_LightingRoot(&scene[i]) == scene);
    assert(R_LightingRoot(&scene[4]) == &scene[4]);

    dlight_t light = {};
    light.origin[0] = 20;
    light.radius = 10;
    light.color[0] = 0.0625f;
    backEnd.refdef.rdflags = RDF_NOWORLDMODEL;
    backEnd.refdef.dlights = &light;
    backEnd.refdef.num_dlights = 1;
    backEnd.currentSphere = &backEnd.spareSphere;
    assert(red(&scene[2]) == 196); // only the root is in range
    assert(scene[0].bLightGridCalculated && !data.entities[0].bLightGridCalculated);
    assert(red(&scene[4]) == 150);
    backEnd.refdef.num_dlights = 0; // a fresh sample would return 150
    for (int i = 0; i < 4; ++i)
        assert(red(&scene[i]) == 196);

    // Sphere placement stays on the attachment, only its traces use the root.
    backEnd.currentEntity = &scene[2];
    scene[2].e.tiki = reinterpret_cast<dtiki_t *>(&data); // presence check only
    assert(RB_Sphere_CalculateSphereOrigin());
    assert(backEnd.currentSphere->worldOrigin[0] == 60 && backEnd.currentSphere->traceOrigin[0] == 10);

    trRefEntity_t independent = {};
    assert(R_LightingRoot(&independent) == &independent && red(&independent) == 150);
    add(10, ENTITYNUM_NONE, 99);
    add(60, 10, 0);
    assert(RE_GetRenderEntity(10) == &scene[0].e && R_LightingRoot(&scene[6]) == scene);

    R_InitNextFrame();
    assert(!RE_GetRenderEntity(10));
    for (int i = 0; i < 4; ++i)
        add(i, ENTITYNUM_NONE, 50);
    backEnd.refdef.entities = data.entities;
    backEnd.refdef.num_entities = 4;
    assert(R_LightingRoot(&data.entities[3]) == &data.entities[3]);
    assert(red(&data.entities[3]) == 150);
    puts("Queued entity lighting roots, scene offsets, sphere origins and cache reuse passed");
}
