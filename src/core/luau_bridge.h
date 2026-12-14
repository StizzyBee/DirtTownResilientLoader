// The game's Luau for modders: the loader's `loader` library in every mod script, and MLApi.luau / LuauFunction for
// code mods (luau_bridge.cpp).
#pragma once
#include <cstdint>
struct MLApi;
struct MLLuau;
namespace luau {
// find the game's Luau and hook its script sandbox; api is the loader's own MLApi table (HookCall, Toast...)
void InitSession(std::uint8_t* game, void (*log)(const char*, ...), const MLApi* api);
bool Init(std::uint8_t* game, void (*log)(const char*, ...), const MLApi* api);
const MLLuau* Api();                                     // null when the game's Luau was not found
int LuauFunction(const char* mod, const char* lib, const char* name, int (*fn)(void*));
// hot reload: takes out the Luau functions this module added (so its new build may add them again), how many.
// Scripts started before keep the old ones, so a module that added any is kept loaded.
int Forget(void* module);
int Session(int* player);                                // MLApi.Session: 1 in a multiplayer session, *player 0 = host
int Shows(char (*out)[208], int max);                 // scripts' loader.show lines now up
struct MarkerOut { float x, y, dist; char text[96]; };
int Markers(MarkerOut* out, int max, float w, float h);
struct GaugeOut { float frac; char label[64]; char value[24]; };
int Gauges(GaugeOut* out, int max);                     // loader.gauge bars now up
void Flush();                                           // write the store's changed files now (game exit)   // loader.marker labels on screen, from the frame
int CompleteNow(std::uintptr_t site, const char* name);   // world.complete_job, from the frame
int RemoveNow(std::uintptr_t site, const char* name);   // world.remove, from the frame
bool TakeSpawn(char* item, int n, bool* station, float* move);   // move[4]: a world.move when move[0] != 0   // a script's loader.spawn, for the spawner
void SetSite(std::uintptr_t site);                       // the site of the last tick (loader.player_pos, loader.controlled)
}
