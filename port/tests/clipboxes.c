// Keep all potentially touching sweeps on the collision module's full trace path.
#include "../../code/cgame/cg_predict.c"
#include <assert.h>

clientGameImport_t cgi;
static centity_t remote;
static int boxes, traces;

static clipHandle_t box(const vec3_t mins, const vec3_t maxs, int contents)
{
    assert(contents == CONTENTS_BBOX);
    boxes++;
    return 1;
}

static void trace(trace_t *out, const vec3_t start, const vec3_t end, const vec3_t mins, const vec3_t maxs,
                  int model, int mask, const vec3_t origin, const vec3_t angles, qboolean cylinder)
{
    assert(model == 1 && origin[0] == remote.netLerpOrigin[0]);
    *out = (trace_t){.fraction = 0.5f};
    traces++;
}

static void check(float x, float endX, float minY, float maxY, int flags, int mask, int expected)
{
    vec3_t start = {0}, end = {endX, 0, 0}, mins = {-16, minY, 0}, maxs = {16, maxY, 94};
    trace_t hit = {.fraction = 1};
    remote.netLerpOrigin[0] = x;
    remote.currentState.eFlags = flags;
    boxes = traces = 0;
    CG_ClipMoveToEntities(start, mins, maxs, end, -1, mask, &hit, qtrue);
    assert(boxes == expected && traces == expected);
    assert(expected ? hit.entityNum == 7 && hit.fraction == 0.5f : hit.fraction == 1);
}

int main(void)
{
    vec3_t lo = {-16, -16, 0}, hi = {16, 16, 94};
    cgi.CM_TempBoxModel = box;
    cgi.CM_TransformedBoxTrace = trace;
    remote.currentState.number = 7;
    remote.currentState.solid = BoundingBoxToInteger(lo, hi);
    remote.lerpOrigin[0] = 5000; // displayed position differs from the server's
    cg_numSolidEntities = 1;
    cg_solidEntities[0] = &remote;
    check(500, 0, -16, 16, 0, CONTENTS_BBOX, 0);
    check(-500, 0, -16, 16, 0, CONTENTS_BBOX, 0);
    check(500, 600, -16, 16, 0, CONTENTS_BBOX, 1);
    check(32, 0, -16, 16, 0, CONTENTS_BBOX, 1);
    check(0, 0, -16, 16, 0, CONTENTS_SOLID, 0);
    check(500, 0, -16, 16, EF_LINKANGLES, CONTENTS_BBOX, 1);
    check(500, 0, -8, 16, 0, CONTENTS_BBOX, 1);
    check(500, 0, -8, 8, 0, CONTENTS_BBOX, 1);
    puts("Entity sweeps, masks, network origins, rotated boxes and capsule fallback passed");
}
