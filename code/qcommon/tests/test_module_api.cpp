// Load the actual libraries without starting a map or opening a display.
#include "../q_shared.h"
#include "../qcommon.h"
#include "../../renderercommon/tr_public.h"
#include "../../cgame/cg_public.h"
#include "../../fgame/g_public.h"
#include "../../sys/sys_loadlib.h"

#define CHECK(test) do { if (!(test)) { fprintf(stderr, "Failed: %s\n", #test); return 1; } } while (0)

static void QDECL Print(int, const char *, ...) {}

int main(int argc, char **argv)
{
    CHECK(argc == 3 || argc == 4);
    CHECK(strstr(argv[1], "game.v" XSTRING(GAME_API_VERSION) DLL_SUFFIX DLL_EXT));
    void *game = Sys_LoadLibrary(argv[1]);
    CHECK(game);
    CHECK(!Sys_LoadFunction(game, "GetGameAPI"));
    auto getGame = reinterpret_cast<decltype(&GAME_ENTRY)>(Sys_LoadFunction(game, XSTRING(GAME_ENTRY)));
    CHECK(getGame);
    game_import_t imports = {};
    CHECK(!getGame(&imports, sizeof(imports) - sizeof(void *)));
    CHECK(!getGame(nullptr, sizeof(imports)));
    auto *exports = static_cast<game_export_t *>(getGame(&imports, sizeof(imports)));
    CHECK(exports && exports->apiversion == GAME_API_VERSION);
    Sys_UnloadLibrary(game);

    void *cgame = Sys_LoadLibrary(argv[2]);
    CHECK(cgame);
    CHECK(!Sys_LoadFunction(cgame, "GetCGameAPI"));
    auto getCGame = reinterpret_cast<decltype(&CGAME_ENTRY)>(Sys_LoadFunction(cgame, XSTRING(CGAME_ENTRY)));
    CHECK(getCGame);
    CHECK(!getCGame(sizeof(clientGameImport_t) - sizeof(void *)));
    CHECK(getCGame(sizeof(clientGameImport_t)));
    Sys_UnloadLibrary(cgame);

    if (argc == 4) {
        using GetRefAPI_fn = refexport_t *(QDECL *)(int, refimport_t *);
        void *renderer = Sys_LoadLibrary(argv[3]);
        CHECK(renderer);
        auto getRef = reinterpret_cast<GetRefAPI_fn>(Sys_LoadFunction(renderer, "GetRefAPI"));
        CHECK(getRef);
        refimport_t ri = {};
        ri.Printf = Print;
        CHECK(!getRef(REF_API_VERSION, nullptr));
        CHECK(!getRef(REF_API_VERSION - 1, &ri));
        Sys_UnloadLibrary(renderer);
    }
    return 0;
}
