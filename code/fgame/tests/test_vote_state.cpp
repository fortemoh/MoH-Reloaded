#include "../../qcommon/q_shared.h"
#include "../../qcommon/qcommon.h"
#include "../vote_state.h"
#include <cstdio>

#define CHECK(test) do { if (!(test)) { fprintf(stderr, "Failed: %s\n", #test); return 1; } } while (0)

static int kicked = -1;
static int queued = 0;

int main()
{
    game_import_t engine = {};
    engine.KickClientForReason = [](int slot, const char *) { kicked = slot; };
    engine.SendConsoleCommand = [](const char *) { queued++; };

    VoteState vote = {100, 0, 3};
    CHECK(!vote.CancelForClient(2));
    vote.Execute(engine, "clientkick 3\n");
    CHECK(kicked == 3 && !queued && !vote.Pending());

    // A disconnect or a new connection to the target slot cancels the vote.
    kicked = -1;
    vote = {100, 0, 3};
    CHECK(vote.CancelForClient(3));
    vote.Execute(engine, "clientkick 3\n");
    CHECK(kicked == -1 && !queued);

    vote = {100, 0, 0};
    vote.Schedule(200);
    CHECK(!vote.startTime && vote.Pending() && !vote.Due(3199));
    CHECK(vote.CancelForClient(0));
    CHECK(!vote.Due(3201));
    vote.Execute(engine, "clientkick 0\n");
    CHECK(kicked == -1 && !queued);

    vote = {100, 0, 3};
    vote.Schedule(200);
    CHECK(!vote.CancelForClient(0) && vote.Due(3201));
    vote.Execute(engine, "clientkick 3\n");
    CHECK(kicked == 3 && !queued && !vote.Pending());

    vote = {100, 0, -1};
    CHECK(!vote.CancelForClient(0));
    vote.Execute(engine, "restart\n");
    CHECK(queued == 1 && !vote.Pending());
    return 0;
}
