// Drive the cgame's real draw and key paths against all three quick-message tables.
#include "../../code/cgame/cg_local.h"
#include <cassert>
#include <cstdio>
#include <cstring>

cg_t cg;
cgs_t cgs;
clientGameImport_t cgi;
target_game_e cg_target_game;
int cg_protocol;
static const char *const *rows;
static int count, sent;
static char command[64];

int main()
{
    cgi.UI_DrawInstaMessage = [](const char *, const char *const *lines, int n) { rows = lines; count = n; };
    cgi.SendClientCommand = [](const char *text) {
        ++sent;
        snprintf(command, sizeof(command), "%s", text);
    };

    const int sizes[][6] = {{7, 9, 9, 9, 8}, {8, 8, 8, 8, 8}, {8, 8, 8, 8, 8, 6}};
    for (int game = TG_MOH; game <= TG_MOHTT; ++game) {
        cg_target_game = (target_game_e)game;
        cg_protocol = game == TG_MOH ? PROTOCOL_MOH : PROTOCOL_MOHTA;
        cg.iInstaMessageMenu = -1;
        CG_DrawInstantMessageMenu();
        const int groups = count;
        assert(groups == (game == TG_MOHTT ? 6 : 5));
        for (int group = 1; group <= groups; ++group) {
            cg.iInstaMessageMenu = -1;
            assert(CG_CheckCaptureKey('0' + group, qtrue, 0));
            assert(cg.iInstaMessageMenu == group);
            CG_DrawInstantMessageMenu();
            for (int line = 0; line <= 9; ++line) {
                cg.iInstaMessageMenu = group;
                sent = 0;
                const bool shown = line && line <= count && rows[line - 1] && *rows[line - 1];
                assert(shown == (line > 0 && line <= sizes[game][group - 1]));
                assert(!CG_CheckCaptureKey('0' + line, qfalse, 0));
                assert(!sent && cg.iInstaMessageMenu == group);
                CG_CheckCaptureKey('0' + line, qtrue, 0);
                assert(sent == int(shown));
                assert(cg.iInstaMessageMenu == (shown || !line ? 0 : group));
                if (shown) {
                    char expected[64];
                    snprintf(expected, sizeof(expected), "dmmessage 0 *%d%d\n", group, line);
                    assert(!strcmp(command, expected));
                }
            }
        }
    }
    puts("Quick messages: all 160 numeric selections and key releases passed");
}
