// The loader's side of sdk/modloader.h: the events code mods ask for, their settings, the paper HUD's cards and
// notes. kit.cpp reads each mod.toml (events = [...], [[setting]]) and puts in the hooks the events need; the hooks
// call the Dispatch functions here.
#pragma once
#include "../sdk/modloader.h"
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ml {
using LogFn = void (*)(const char*, ...);
void StartServices();
void Init(std::uint8_t* game, LogFn log);

// a mod's mod.toml: the events it named (unknown names are logged and skipped)
void Declare(const std::string& mod, const std::vector<std::string>& events);
bool Wants(int event);                                    // some mod asked for it (put its hook in)
void SetAvailable(int event, bool on);                    // its hook is in (Subscribe answers 1 only then)
// the loader changed the game's code here (HookCall leaves these bytes alone)
void LoaderWrote(const void* at, std::size_t len);
// the loader's game changes are in (MLApi.engine)
void EngineOn();
void SetPosSlot(int slot);                               // a machine's position in its vtable (kit.cpp, per build)
int PosSlot();
// where this build keeps the site's machine list, the driven machine's number, the local player's number and the
// first figure's number (Controlled, PlayerPos). The kit build's are the default; known = false on a build the
// loader has no figures for (Controlled and PlayerPos then answer 0).
void SetSite(bool known, std::uint32_t machines, std::uint32_t seat, std::uint32_t player, std::uint32_t walkers);

// the site's machine list (the inspector): count, the n-th machine (0 past the end), any machine's position
int MachineCount(std::uintptr_t site);
std::uintptr_t Machine(std::uintptr_t site, int n);
bool MachinePos(std::uintptr_t machine, double xyz[3]);
std::uint32_t SiteMachinesOffset();

// the hooks
void Tick(std::uintptr_t site);
void Frame(std::uintptr_t site);
void DrawItem(std::uintptr_t obj, std::uint8_t* item);
void TrailerItem(std::uintptr_t trailer, std::uint8_t* item);
std::uint64_t TrailerMask(std::uintptr_t trailer, std::uint32_t body, std::uint64_t mask);
void PhysicsStep(std::uintptr_t phys);
void MachinePanel(std::uintptr_t captures);
void CabScreen(std::uint8_t* screen, void* a, void* b, int after);
void Camera(std::uintptr_t camera);

// the paper HUD (kit_spawner.cpp): the cards handed in lately (copies, valid until the next call), a new passing
// note (nullptr when none since the last call)
int Cards(MLCard* out, int max);
const char* TakeToast();
void Toast(const char* t);                               // a passing note from the loader itself
// hot reload: every event callback of this module is dropped and their slots freed (true), once no callback runs.
// false (and why) for a module that used HookCall: its hooks stay, so it must stay loaded.
bool DropModule(void* module, std::string* why);
}

extern "C" std::uint8_t g_modMouse;                      // a mod's window has the mouse (kit_thunks.asm)
extern "C" const MLApi* ModLoaderApi(int version);
