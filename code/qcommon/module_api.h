#pragma once

// Put the ABI in the symbol name so an incompatible host or module fails
// lookup before either side can read the other's function table.
#define GAME_API_VERSION 16
#define CGAME_IMPORT_API_VERSION 4

#define MODULE_ENTRY_NAME_(name, version) name##version
#define MODULE_ENTRY_NAME(name, version) MODULE_ENTRY_NAME_(name, version)
#define GAME_ENTRY MODULE_ENTRY_NAME(GetGameAPI_v, GAME_API_VERSION)
#define CGAME_ENTRY MODULE_ENTRY_NAME(GetCGameAPI_v, CGAME_IMPORT_API_VERSION)
