// Keep all potentially touching sweeps on the collision module's full trace path.
#include "../../code/cgame/cg_predict.c"
#include <assert.h>

clientGameImport_t cgi;
static centity_t remote;
static int boxes, traces;
static qboolean predicted, down;
static vec3_t ahead, met; // where the server will have them, where the move met them

qboolean CG_RP_ServerOrigin(const centity_t *cent, int cmdTime, vec3_t origin)
{
    assert(cent == &remote && cmdTime == 1000);
    VectorCopy(ahead, origin);
    return predicted;
}

static clipHandle_t box(const vec3_t mins, const vec3_t maxs, int contents)
{
    assert(contents == CONTENTS_BBOX);
    boxes++;
    return 1;
}

static void trace(trace_t *out, const vec3_t start, const vec3_t end, const vec3_t mins, const vec3_t maxs,
                  int model, int mask, const vec3_t origin, const vec3_t angles, qboolean cylinder)
{
    assert(model == 1 && (cg_moveTime || origin[0] == remote.netLerpOrigin[0]));
    VectorCopy(origin, met);
    *out = (trace_t){.fraction = 0.5f};
    traces++;
}

static void check(float x, float endX, float minY, float maxY, int flags, int mask, int expected)
{
    vec3_t start = {0}, end = {endX, 0, 0}, mins = {-16, minY, 0}, maxs = {16, maxY, 94};
    remote.netLerpOrigin[0] = x;
    remote.currentState.eFlags = flags;
    for (int soa = 0; soa < 2; soa++) { // one by one, and four at a time
        trace_t hit = {.fraction = 1};
        cg_solidSoAEnabled = soa;
        CG_InvalidateSolidSoA();
        boxes = traces = 0;
        CG_ClipMoveToEntities(start, mins, maxs, end, -1, mask, &hit, qtrue);
        assert(boxes == expected && traces == expected);
        assert(expected ? hit.entityNum == 7 && hit.fraction == 0.5f : hit.fraction == 1);
    }
}

// Our own movement: the other player where the server will have them, beside us when that is inside us
static void move(float x, float y, float aheadX, float aheadY, qboolean known, int expected, float metX, float metY)
{
    remote.netLerpOrigin[1] = y;
    VectorSet(ahead, aheadX, aheadY, 0);
    predicted   = known;
    cg_moveMet  = qfalse;
    cg_moveTime = 1000;
    check(x, down ? 0 : 2, -16, 16, 0, CONTENTS_BBOX, expected);
    cg_moveTime             = 0;
    remote.netLerpOrigin[1] = 0;
    assert(cg_moveMet == (known && fabs(x) < 256 && fabs(aheadX) < 50)); // near, met or not: they move on
    assert(!expected || (fabs(met[0] - metX) < 0.001f && fabs(met[1] - metY) < 0.001f));
}

static qboolean certified;
static clipHandle_t inlineModel(int index) { return 1; }
static qboolean inlineBounds(clipHandle_t model, vec3_t mins, vec3_t maxs)
{
    VectorSet(mins, -64, -4, 0);
    VectorSet(maxs, 64, 4, 128);
    return certified;
}

// a door, whose collision may reach past its bounds
static void door(float x, int flags, qboolean known, int expected)
{
    vec3_t start = {0}, end = {2, 0, 0}, mins = {-16, -16, 0}, maxs = {16, 16, 94};
    trace_t hit = {.fraction = 1};
    remote.netLerpOrigin[0] = x;
    remote.currentState.eFlags = flags;
    certified = known;
    traces = 0;
    CG_InvalidateSolidSoA();
    CG_ClipMoveToEntities(start, mins, maxs, end, -1, CONTENTS_SOLID, &hit, qtrue);
    assert(traces == expected);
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
    check(500, 0, -8, 16, 0, CONTENTS_BBOX, 0);
    check(500, 0, -8, 8, 0, CONTENTS_BBOX, 0);
    remote.netLerpOrigin[1] = 28; // past our box, within the capsule: its radius is the box's half width in X
    check(0, 0, -8, 8, 0, CONTENTS_BBOX, 1);
    remote.netLerpOrigin[1] = 0;
    // (half width 16 here, ours and theirs, and an eighth between)
    move(20, 0, 70, 0, qtrue, 0, 0, 0);         // not where the snapshots had them any more
    move(100, 0, 36, 0, qtrue, 1, 36, 0);       // they will be there
    move(20, 0, 70, 0, qfalse, 1, 20, 0);       // not predicted: the stock position
    move(400, 0, 36, 0, qtrue, 0, 0, 0);        // too far to get here
    move(0, 40, 3, 30, qtrue, 1, 3, 32.125f);   // leaning on us: beside us
    move(0, -40, 3, -30, qtrue, 1, 3, -32.125f);
    move(-40, 0, -31, 4, qtrue, 1, -32.125f, 4);
    move(20, 0, 39, 0, qtrue, 0, 0, 0);         // 5 units off at the end of the move
    down = qtrue;
    move(20, 0, 32.125f, 0, qtrue, 0, 0, 0);    // beside us, straight down
    move(20, 0, 10, 0, qtrue, 0, 0, 0);         // inside us: put beside us first
    move(20, 0, 32.125f, 0, qfalse, 1, 20, 0);
    down = qfalse;
    remote.currentState.solid = SOLID_BMODEL;
    cgi.CM_InlineModel        = inlineModel;
    cgi.CM_InlineModelBounds  = inlineBounds;
    door(81, 0, qtrue, 1);
    door(500, 0, qtrue, 0);
    door(500, 0, qfalse, 1);
    door(500, EF_LINKANGLES, qtrue, 1);
    puts("Entity sweeps, doors, masks, network origins, players our own movement meets, rotated boxes and wide capsules passed");
}
