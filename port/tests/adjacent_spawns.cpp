// The engine's adjacent spawn search, included by compattest.sh. Give every
// start four valid offsets, then hit the limit partway through the last one.
#include <cassert>
#include <cstdio>
#include <cstdlib>

struct Vector {
    Vector(float = 0, float = 0, float = 0) {}
    Vector operator+(Vector) const { return {}; }
    Vector operator-(Vector) const { return {}; }
};
struct PlayerStart {
    bool m_bForbidSpawns = false, m_bDeleteOnSpawn = false;
    Vector origin, angles;
    void setOrigin(Vector) {}
    void setAngles(Vector) {}
};
struct {
    PlayerStart spot;
    int NumObjects() { return 300; }
    PlayerStart *ObjectAt(int) { return &spot; }
} m_spawnpoints;
struct {
    PlayerStart *spawnpoint;
    float fMetric;
} points[1024];
struct {
    bool allsolid, startsolid;
    float fraction;
    struct { float normal[3]; } plane;
    Vector endpos;
} trace = {false, false, 0.5f, {{0, 0, 1}}};
using trace_t = decltype(trace);
struct Entity { Vector mins, maxs; };
constexpr int MASK_PLAYERSOLID = 1, CONTENTS_BODY = 2, qfalse = 0;
#define ARRAY_LEN(a) int(sizeof(a) / sizeof(a[0]))
static int probes, skipped;
static struct { struct { int length() { return 0; } } spawnpoint; } level;
template<class... T> bool G_SightTrace(T...) { return ++probes > skipped; }
template<class... T> trace_t G_Trace(T...) { return trace; }
template<class... T> float MetricFunction(T...) { return float(probes); }

struct Team {
    void test(int blocked) {
        Entity p, *player = &p;
        Vector offset[4];
        PlayerStart *spot;
        int numSpots;
        skipped = blocked;
        probes = 0;
#include "adjacent.inc"
        assert(numSpots == ARRAY_LEN(points));
        assert(probes == numSpots + skipped);
        for (int i = 0; i < numSpots; ++i) {
            assert(points[i].spawnpoint->m_bDeleteOnSpawn);
            assert(points[i].fMetric == i + 1 + skipped);
            delete points[i].spawnpoint;
        }
    }
};

int main()
{
    for (int i = 0; i < 4; ++i) Team().test(i);
    puts("Adjacent spawns: 1,024 candidate limit reached on each offset");
}
