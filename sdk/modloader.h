// Dirt Town Mod Loader 4.0: what a code mod (a .dll in its mod folder) gets from the loader.
//
// The loader owns every change to the game's code. A mod never patches the game itself: it asks for events (the
// moments it wants to run in) and the loader calls it there. Two mods can then never fight over the same bytes,
// and when the game updates only the loader has to follow.
// A mod that needs a place no event covers asks the loader to hook
// a call for it: HookCall (API version 2, loader 2.0.3). The loader checks the bytes, chains mods that hook the same
// call and refuses calls it changed itself.
//
//   1. mod.toml names the events the mod uses, so the loader puts those hooks in at start:
//          loader = "2.0"
//          events = ["tick", "frame"]
//      and the mod's settings, which the loader writes to mod_configs\<mod>.ini for players to edit:
//          [[setting]]
//          name = "lowboy ramps up"
//          default = "PageUp"
//          help = "Folds up the ramps of the nearest lowboy."
//   2. In the mod's DLL:
//          #include "modloader.h"
//          static const MLApi* ml;
//          static void OnTick(uintptr_t site) { if (ml->KeyPressed("heavy_haul", "lowboy ramps up")) ...; }
//          BOOL WINAPI DllMain(HINSTANCE, DWORD why, LPVOID) {
//              if (why == DLL_PROCESS_ATTACH && (ml = MLBind())) ml->Subscribe("heavy_haul", ML_TICK, (void*)&OnTick);
//              return TRUE;
//          }
//
// Everything here is plain C so any compiler can use it. Callbacks run on the game's threads: keep them short, and
// catch your own faults (__try / __except): the loader guards each call too and turns a mod off after a few faults.
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ML_API_VERSION 5                                 // MLApi below; a newer loader keeps every older version
                                                         // 1: loader 2.0.0-2.0.2   2: 2.0.3, adds HookCall
                                                         // 3: 2.0.4, adds game_id, game_version, steam_branch, engine
                                                         // 4: 2.3.0, adds luau, LuauFunction
                                                         // 5: 2.3.1, adds Session

// ---- events (mod.toml events = [...] uses the names in quotes)
typedef enum MLEvent {
    ML_TICK = 1,          // "tick"            void (uintptr_t site): once per simulation step (main thread)
    ML_FRAME,             // "frame"           void (uintptr_t site): once per frame, inside the game's Dear ImGui frame
    ML_DRAW_ITEM,         // "draw_item"       void (uintptr_t object, uint8_t* item): every draw item, before it is drawn
                          //                   (item: axes float4 x3 at +0, position double x3 at +0x40, record +0x7A)
    ML_TRAILER_ITEM,      // "trailer_item"    void (uintptr_t trailer, uint8_t* item): a trailer's draw items
    ML_TRAILER_MASK,      // "trailer_mask"    uint64_t (uintptr_t trailer, uint32_t body, uint64_t mask): a trailer's
                          //                   soil mask; return the mask to use (chained through every mod)
    ML_PHYSICS_STEP,      // "physics_step"    void (uintptr_t physics): just before each physics step (physics thread)
    ML_MACHINE_PANEL,     // "machine_panel"   void (uintptr_t captures): the machine panel, after its DIFF row: add rows
                          //                   with the game's row routine (+0xC0 -> the machine, +0xB8 the panel)
    ML_CAB_SCREEN,        // "cab_screen"      void (uint8_t* screen, void* a, void* b, int after): around the game's
                          //                   draw of the in-cab screen (after = 0 before it, 1 after it)
    ML_CAMERA,            // "camera"          void (uintptr_t camera): before the game's camera update
    ML_EVENT_COUNT
} MLEvent;

// ---- a card of the loader's paper HUD (bottom centre): what is in reach and its keys. Hand one in every frame
// (or tick) it should show; it goes away a moment after the last.
typedef struct MLCard {
    const char* title;                                    // small caps heading: "Lowboy ramps"
    const char* state;                                    // a line under it: "Up"
    int keys;                                             // 0..3
    const char* key[3];                                   // key chips: "PgUp" (MLApi.KeyName gives a setting's)
    const char* what[3];                                  // what each does: "Fold them up"
    const char* hint;                                     // a small line at the bottom, or 0
} MLCard;

// ---- the game's Dear ImGui (1.92.9 docking), for a mod that draws its own windows in ML_FRAME. Build with the same
// Dear ImGui and the loader's imconfig (docs/CODE_MODS.md), then each frame:
//     MLImGui g; if (!ml->ImGui(&g)) return;
//     ImGui::SetCurrentContext((ImGuiContext*)g.context);   (once: ImGui::SetAllocatorFunctions(g.alloc, g.free, g.user))
typedef struct MLImGui {
    void* context;                                        // ImGuiContext* (null outside a frame)
    void* (*alloc)(size_t, void*);
    void (*free)(void*, void*);
    void* user;
    void* font_bold;                                      // ImFont*: the game's Roboto-Bold, -Regular, -Black, CourierPrime
    void* font_regular;
    void* font_black;
    void* font_mono;
    void* font_mono_bold;
    float scale;                                          // the paper's scale (1 at 1080 lines)
} MLImGui;

typedef struct MLApi {
    int version;                                          // ML_API_VERSION of this table
    const char* loader_version;                           // "4.0.1"
    uint8_t* game;                                        // dirttown.exe in memory (its base)

    // write a line to mods\modloader.log: "<mod>: <text>"
    void (*Log)(const char* mod, const char* fmt, ...);
    // be called at an event (the mod's mod.toml must list it, or the hook is not in). 0 = not available.
    int (*Subscribe)(const char* mod, int event, void* fn);

    // mod_configs\<mod>.ini (the [[setting]] list of the mod's mod.toml). Keys: "F10", "Alt+I", "Up or O", "none".
    int (*KeyHeld)(const char* mod, const char* name);    // down now (and the game's window is in front)
    int (*KeyPressed)(const char* mod, const char* name); // went down since the last time this mod asked
    int (*KeyName)(const char* mod, const char* name, char* out, int n);   // as a chip: "PgUp"; "" when off
    int (*Setting)(const char* mod, const char* name, char* out, int n);   // the text after "=" (the default if unset)
    int (*SetSetting)(const char* mod, const char* name, const char* value);   // writes it back into the file

    // the paper HUD
    void (*Card)(const MLCard* card);                     // this frame: a card (see MLCard)
    void (*Toast)(const char* text);                      // a passing note: a slip at the top for a moment
    void (*FreeMouse)(const char* mod, int on);           // the mouse is for your window, not the game's camera
    int (*ImGui)(MLImGui* out);                           // the game's ImGui, in ML_FRAME (0 when there is none)
    float (*NoticeBottom)(void);                          // where notes at the top of the screen may start (y)

    // the site
    uintptr_t (*Controlled)(uintptr_t site);              // the machine you drive, or your walker on foot (0: none)
    int (*PlayerPos)(uintptr_t site, double xyz[3]);      // where you are (seated: the machine's place)
    int (*MachineName)(uintptr_t machine, char* out, int n);   // "lowboy_2"

    // ---- version 2 (loader 2.0.3). Only read these when version >= 2: an older loader's table ends above.

    // Send one call in the game's code to fn instead. site_rva is the call's address and expected_target_rva the
    // function it calls now, both as offsets from the game's base (dirttown.exe+0x...). The instruction at site_rva
    // must be a 5-byte call (E8) or jmp (E9) to expected_target_rva, or nothing is changed and 0 comes back (the log
    // says why: another build of the game, or the loader changed that call itself). On success *orig is what fn calls
    // to run the game's code: the original function, or the mod that hooked the same call before (mods chain, the
    // last one is called first). fn has the signature of the function the game calls. Works on any game build: the
    // mod brings the addresses for the build it knows (check ml->game's build first if it supports several).
    int (*HookCall)(const char* mod, uint32_t site_rva, uint32_t expected_target_rva, void* fn, void** orig);

    // ---- version 3 (loader 2.0.4). Only read these when version >= 3.

    // Which game this is. game_id is the game's own build id, the 12 hex digits its main menu shows
    // ("9b728dc85f75"): the same id means the same dirttown.exe, whichever Steam branch it came from. A mod with
    // its own addresses (HookCall) picks them by game_id. "" when it was not found.
    const char* game_id;
    const char* game_version;                             // "0.1.0" ("" when not found)
    const char* steam_branch;                             // the branch picked in Steam: "public", "staging" ("" not Steam)
    // Check individual subscription results even when integration is available.
    // Loader 4 skips native plugins on unknown game builds.
    int engine;

    // ---- version 4 (loader 2.3.0). Only read these when version >= 4.

    // Optional. Null when extended Luau is disabled or unavailable.
    const struct MLLuau* luau;
    // Add a function every mod script gets, as lib.name (lib "loader" or a table of your own, made when missing;
    // the game's own globals and the loader's libraries cannot be replaced). Call it from DllMain: scripts made
    // after the call get it. fn is a lua_CFunction: int fn(lua_State* L), its results pushed, their count returned.
    int (*LuauFunction)(const char* mod, const char* lib, const char* name, int (*fn)(void* L));

    // ---- version 5 (loader 2.3.1). Only read these when version >= 5.

    // Multiplayer. 1 while this game is in a session (hosting or joined), 0 in single player. *player (may be null)
    // gets this game's player number in it: 0 is the host. Only the host's game owns the site: money, the shop,
    // jobs, the weather and the ground written on a guest's game stay on that game alone and the players' worlds
    // drift apart, so a code mod that changes the world does it only when Session(&p) == 0 || p == 0.
    // Everyone in a session needs the same mods (the game compares official-format mods file for file).
    int (*Session)(int* player);
    // Which player's game simulates this machine: its driver's, the host's when nobody drives it (0 in single player;
    // -1 unknown, -2 not on the site). Only that game runs its step() and its state streams from there to the others,
    // so only that game moves it, puts it down or writes its joints. Keep a machine's own state in its joints: they
    // reach every player with the machine and come back on a join or a hand-over, where script variables reset.
    int (*Simulator)(uintptr_t site, uintptr_t machine);
} MLApi;

// ---- the game's Luau C API (Luau's lua.h / lualib.h, same meaning, L is a lua_State*). Raise errors with
// luaL_error as the LAST thing your function does, with no C++ objects alive in it (Luau unwinds through you).
#define ML_LUA_GLOBALSINDEX (-10002)
typedef struct MLLuau {
    int (*gettop)(void* L);
    void (*settop)(void* L, int idx);
    int (*type)(void* L, int idx);                        // 0 nil 1 boolean 2 lightuserdata 3 number 4 vector 5 string ...
    const char* (*typename_)(void* L, int t);
    void (*pushvalue)(void* L, int idx);
    void (*pushnil)(void* L);
    void (*pushnumber)(void* L, double n);
    void (*pushinteger)(void* L, int n);
    void (*pushboolean)(void* L, int b);
    void (*pushstring)(void* L, const char* s);
    void (*pushlstring)(void* L, const char* s, size_t len);
    void (*pushvector)(void* L, float x, float y, float z);
    void (*pushcclosurek)(void* L, int (*fn)(void*), const char* debugname, int nup, void* cont);
    void (*createtable)(void* L, int narr, int nrec);
    void (*getfield)(void* L, int idx, const char* k);
    void (*setfield)(void* L, int idx, const char* k);
    void (*rawget)(void* L, int idx);
    void (*rawset)(void* L, int idx);
    int (*toboolean)(void* L, int idx);
    double (*checknumber)(void* L, int arg);
    int (*checkinteger)(void* L, int arg);
    const char* (*checklstring)(void* L, int arg, size_t* len);
    void (*checktype)(void* L, int arg, int t);
    void (*checkany)(void* L, int arg);
    const char* (*tolstring)(void* L, int idx, size_t* len);   // luaL_tolstring: any value as text, pushed too
    int (*error)(void* L, const char* fmt, ...);          // luaL_error: does not return
} MLLuau;

// version.dll exports this; MLBind below finds it
typedef const MLApi* (*MLGetApiFn)(int version);

#ifdef __cplusplus
}  // extern "C"
#endif

// The loader's table, or null when the game runs without loader 2.0 (then do nothing). Looks the loader up by the
// full path of the game folder's version.dll: Windows' own version.dll is loaded too. With an older loader it falls
// back to the oldest table: check ml->version before using what a newer version added (HookCall needs 2,
// game_id and engine need 3).
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
static inline const MLApi* MLBind(void) {
    wchar_t p[MAX_PATH + 16];
    DWORD n = GetModuleFileNameW(NULL, p, MAX_PATH);
    if (!n || n >= MAX_PATH) return 0;
    while (n && p[n - 1] != L'\\' && p[n - 1] != L'/') n--;
    const wchar_t* tail = L"version.dll";
    for (int i = 0; tail[i]; i++) p[n++] = tail[i];
    p[n] = 0;
    HMODULE h = GetModuleHandleW(p);
    MLGetApiFn get = h ? (MLGetApiFn)(void*)GetProcAddress(h, "ModLoaderApi") : 0;
    if (!get) return 0;
    const MLApi* api = get(ML_API_VERSION);
    return api ? api : get(1);
}
#endif
