// Exercise the actual cgame integration, with a fake snapshot stream and model registry.
#include "../../code/cgame/cg_remotepredict.cpp"
#include <cassert>
#include <cstdio>

cg_t cg;
cgs_t cgs;
clientGameImport_t cgi;
target_game_e cg_target_game;
static cvar_t on, off;
cvar_t *cg_lagometer = &off;
static snapshot_t current;
static int latest, missing, inactive, reads, clicks, lookups;
static bool available;

static const char *models[MAX_MODELS];
const char *CG_ConfigString(int id)
{
    const int m = id - CS_MODELS;
    assert(m > 0 && m < MAX_MODELS);
    return models[m] ? models[m] : "";
}
int CG_PointContents(const vec3_t, int) { return 0; }
void CG_Trace(trace_t *, const vec3_t, const vec3_t, const vec3_t, const vec3_t, int, int, qboolean, qboolean, const char *)
{
    assert(false); // an excluded mode must never try placement
}

static void modes()
{
    cg.snap = &current;
    cg_remotePrediction = cg_remotePredictionPlace = &on;
    cg_remotePredictionMaxLead = cl_movefps = cl_movesubgrid = &off;
    on.integer = 1;
    cgi.GetCurrentSnapshotNumber = [](int *n, int *time) { *n = latest; *time = latest * 50; };
    cgi.GetSnapshot = [](int n, snapshot_t *snap) {
        ++reads;
        snap->serverTime = n * 50;
        snap->snapFlags = n == inactive ? SNAPFLAG_NOT_ACTIVE : 0;
        snap->ps.clientNum = 1;
        snap->numEntities = 1;
        snap->entities[0].eType = ET_PLAYER;
        snap->entities[0].number = 1;
        return int(n != missing);
    };
    cgi.GetCurrentCmdNumber = [] { return 0; };
    cgi.GetUserCmd = [](int, usercmd_t *) -> qboolean { return qfalse; };
    cgi.GetRenderTimeFraction = [] { ++clicks; return 0.0f; };

    for (int mode = 0; mode < 3; ++mode) {
        CG_RP_Init();
        reads = clicks = missing = inactive = 0;
        latest = 5;
        cgs.gametype = mode == 0 ? GT_SINGLE_PLAYER : GT_FFA;
        cg.demoPlayback = mode == 1;
        on.integer = mode != 2;
        for (int i = 0; i < 12; ++i) CG_RP_BeginFrame();
        assert(!reads && !clicks && !s_frameActive && s_lastServerTime == 0 && s_frameLead < 0);
        centity_t other = {};
        other.currentState.eType = ET_PLAYER;
        other.currentState.number = 1;
        other.lerpOrigin[2] = 14;
        CG_RP_UpdateEntity(&other);
        assert(other.netLerpOrigin[2] == 14 && !s_ents[1].shownValid);

        cgs.gametype = GT_FFA;
        cg.demoPlayback = qfalse;
        on.integer = 1;
        CG_RP_BeginFrame();
        assert(reads == 1 && clicks == 1 && s_frameActive && s_ents[1].lastServerTime == 250);
        current.ps.pm_flags = PMF_SPECTATING;
        latest = 8;
        missing = 6;
        inactive = 7;
        CG_RP_BeginFrame();
        assert(reads == 4 && clicks == 2 && !s_frameActive && s_ents[1].lastServerTime == 400);
        current.ps.pm_flags = 0;
        current.ps.clientNum = 1; // following another player
        CG_RP_BeginFrame();
        assert(!s_frameActive && reads == 4);
        current.ps.clientNum = 0;
        CG_RP_BeginFrame();
        assert(s_frameActive && s_frameLead >= 0 && reads == 4);
        on.integer = 0;
        latest = 90;
        CG_RP_BeginFrame();
        assert(!s_frameActive && reads == 4);
        on.integer = 1;
        s_ents[2].shownValid = 1;
        missing = latest;
        CG_RP_BeginFrame();
        assert(reads == 5 && !s_frameActive && s_readGap);
        ++latest;
        CG_RP_BeginFrame();
        assert(reads == 6 && s_frameActive && !s_ents[2].shownValid && !s_readGap);
        CG_RP_Init(); // new connection, lower snapshot number and server time
        latest = 1;
        CG_RP_BeginFrame();
        assert(s_lastServerTime == 50 && s_ents[1].lastServerTime == 50 && s_frameActive);
        s_ents[2].shownValid = 1;
        s_lead.count = 4;
        static int reports;
        reports = 0;
        cg_lagometer = &on;
        cgi.Lagometer_Prediction = [](int, float, int, float, float) { ++reports; };
        cgs.serverFrameMsec = 25;
        ++latest;
        CG_RP_BeginFrame();
        assert(s_server.frameMsec == 25 && !s_ents[2].shownValid && !s_lead.count);
        assert(s_ents[1].lastServerTime == 100 && s_ents[1].poseCount == 1);
        assert(!reports && s_frameActive);
        ++latest;
        CG_RP_BeginFrame();
        assert(reports == 1);
        cg_lagometer = &off;
        cgs.serverFrameMsec = 50;
    }
    puts("modes: SP, demo, disabled, resume, collision origin, missing/inactive, spectator, follow, restart passed");
}

static void cache()
{
    static int model;
    cgi.R_Model_GetHandle = [](qhandle_t h) -> dtiki_t * {
        ++lookups;
        model = h;
        return available ? reinterpret_cast<dtiki_t *>(&model) : nullptr;
    };
    cgi.TIKI_NumAnims = [](dtiki_t *) { return 65536; };
    cgi.Anim_NameForNum = [](dtiki_t *, int a) { return (model + a) % 2 ? "test_jump" : "test_death"; };
    for (int m = 1; m < MAX_MODELS; ++m) cgs.model_draw[m] = m;
    rpAnim_t out;
    CG_RP_Anim(1, 7, &out);
    assert(out.cls == RPL_NONE);
    available = true; // a missing model must not poison the key
    lookups = 0;
    for (int i = 0; i < 101; ++i) {
        for (int m = 1; m <= 64; ++m) {
            CG_RP_Anim(m, 7, &out);
            assert(out.cls == (m % 2 ? RPL_DEAD : RPL_JUMP));
        }
    }
    assert(lookups == 64);
    // Force nine keys into the last bucket, exercising both wrap and a saturated window.
    memset(s_animKey, 0, sizeof(s_animKey));
    int found = 0;
    for (int a = 0; a < 65536 && found < 9; ++a) {
        uint32_t key = (1u << 16) + a + 1;
        if ((key * 2654435761u) >> 20 != RP_ANIM_CACHE - 1) continue;
        ++found;
        int before = lookups;
        for (int n = 0; n < 100; ++n) {
            CG_RP_Anim(1, a, &out);
            assert(out.cls == (a % 2 ? RPL_DEAD : RPL_JUMP));
        }
        assert(lookups == before + 1);
    }
    assert(found == 9 && s_animKey[0] && !s_animKey[7]);
    CG_RP_Init();
    CG_RP_Anim(1, 7, &out);
    assert(lookups == 74);
    // A server can reuse this slot for a different model.
    s_learn.runCount[1] = s_learn.runCount[2] = 1;
    s_learn.runSpeed[1][0] = s_learn.runSpeed[2][0] = 260;
    s_ents[5].modelindex = 1;
    s_ents[6].modelindex = 2;
    s_ents[5].shownValid = s_ents[6].shownValid = 1;
    CG_RP_ModelUnloaded(1);
    cgs.model_draw[1] = 2;
    CG_RP_Anim(1, 7, &out);
    assert(out.cls == RPL_JUMP && lookups == 75);
    assert(!RP_LearnRunSpeed(&s_learn, 1) && RP_LearnRunSpeed(&s_learn, 2) == 260);
    assert(!s_ents[5].shownValid && s_ents[6].shownValid);
    puts("cache: absent model, 64 models, saturated wraparound, repeat hits, reset and reuse passed");
}

static void attachments()
{
    static snapshot_t snap;
    models[1] = "models/other/item";
    models[2] = "Models/Weapons/first";
    models[MAX_MODELS - 1] = "models/weapons/second";
    auto attach = [](int p, int m) {
        entityState_t &e = snap.entities[snap.numEntities++];
        e.parent = p;
        e.modelindex = m;
    };
    attach(-1, 2);
    attach(RP_MAX_ENTS, 2);
    attach(ENTITYNUM_NONE, 2);
    attach(0, -1);
    attach(0, 0);
    attach(0, MAX_MODELS);
    attach(0, 1);
    attach(RP_MAX_ENTS - 1, MAX_MODELS - 1);
    attach(0, 2);
    attach(0, MAX_MODELS - 1);
    attach(1, 1);

    for (int pass = 0; pass < 2; ++pass) {
        int result[RP_MAX_ENTS] = {};
        CG_RP_Weapons(&snap, result);
        for (int p = 0; p < RP_MAX_ENTS; ++p) {
            int expected = 0;
            for (int i = 0; i < snap.numEntities; ++i) {
                const entityState_t &e = snap.entities[i];
                const int m = e.modelindex;
                if (e.parent == p && m > 0 && m < MAX_MODELS
                    && !Q_stricmpn(CG_ConfigString(CS_MODELS + m), "models/weapons/", 15)) {
                    expected = m;
                    break;
                }
            }
            assert(result[p] == expected);
        }
        assert(result[0] == (pass ? MAX_MODELS - 1 : 2));
        models[2] = "models/other/replacement";
    }
    puts("attachments: first match, slot replacement, mixed case and ID boundaries passed");
}

int main(int argc, char **argv)
{
    if (argc == 1 || !strcmp(argv[1], "modes")) modes();
    if (argc == 1 || !strcmp(argv[1], "cache")) cache();
    if (argc == 1 || !strcmp(argv[1], "attachments")) attachments();
}
