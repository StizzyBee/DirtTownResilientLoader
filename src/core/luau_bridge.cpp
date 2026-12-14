// The game's Luau, opened up for modders (loader 2.3.0).
//
// The game runs official-format mods' scripts in Luau states it sandboxes: each state gets the standard libraries,
// the `machine` table, then luaL_sandbox() freezes _G. The loader hooks that luaL_sandbox call, so just before the
// freeze it adds its own libraries (`loader`, and whatever code mods registered with MLApi.LuauFunction).
//
// Nothing here uses a fixed address. Every Luau function is found through Luau's own standard libraries: their
// luaL_Reg tables in .rdata hold {name, function} pairs ("abs" -> math.abs), and those small functions call the C
// API in a fixed order (math.abs = luaL_checknumber then lua_pushnumber). Each API function is taken from one
// library function and, where possible, checked against a second. The game's script set-up is the function that
// refers to the string "dig.handles" and calls luaL_sandbox (a function that starts with a lua_pushnil call).
// A new game build moves all of these, and the loader follows them.
#include "luau_bridge.h"
#include <atomic>
#include "net.h"
#include "ml_api.h"
#include "../sdk/modloader.h"
#include <windows.h>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <string>
#include <mutex>
#include <iterator>
#include <algorithm>
#include <map>
#include <vector>
#include <vector>

namespace luau {
namespace {
using LogFn = void (*)(const char*, ...);
LogFn Log = [](const char*, ...) {};
std::uint8_t* g_ib = nullptr;
std::uint32_t g_textLo = 0, g_textHi = 0, g_rdLo = 0, g_rdHi = 0;
MLLuau g_lua{};
bool g_ready = false;
const MLApi* g_api = nullptr;
std::uintptr_t g_site = 0;

struct Fn { std::string mod, lib, name; int (*fn)(void*); };
std::vector<Fn> g_fns;
std::mutex g_fnLock;                                       // g_fns: code mods add (and hot reload takes) on other threads

// ---- finding things in the image
void Sections() {
    auto dos = (IMAGE_DOS_HEADER*)g_ib;
    auto nt = (IMAGE_NT_HEADERS64*)(g_ib + dos->e_lfanew);
    auto s = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++, s++) {
        std::uint32_t lo = s->VirtualAddress, hi = lo + s->Misc.VirtualSize;
        if (!memcmp(s->Name, ".text", 5)) { g_textLo = lo; g_textHi = hi; }
        if (!memcmp(s->Name, ".rdata", 6)) { g_rdLo = lo; g_rdHi = hi; }
    }
}
bool InText(std::uint64_t rva) { return rva >= g_textLo && rva < g_textHi; }
bool InRdata(std::uint64_t rva) { return rva >= g_rdLo && rva < g_rdHi; }
std::uint64_t Base() { return (std::uint64_t)g_ib; }

// a C string in .rdata at this absolute address, or nullptr
const char* Str(std::uint64_t va) {
    if (va < Base() || !InRdata(va - Base())) return nullptr;
    return (const char*)va;
}

// the function that starts at rva (per .pdata), with its end; false when rva is no function's start
bool FuncAt(std::uint32_t rva, std::uint32_t* end) {
    DWORD64 base = 0;
    auto rf = RtlLookupFunctionEntry(Base() + rva, &base, nullptr);
    if (!rf || rf->BeginAddress != rva) return false;
    if (end) *end = rf->EndAddress;
    return true;
}
bool FuncOf(std::uint32_t rva, std::uint32_t* begin, std::uint32_t* end) {
    DWORD64 base = 0;
    auto rf = RtlLookupFunctionEntry(Base() + rva, &base, nullptr);
    if (!rf) return false;
    // a chained entry (a function's cold part) points at its primary one
    while (rf->UnwindData & 1) rf = (PRUNTIME_FUNCTION)(Base() + (rf->UnwindData & ~1u));
    *begin = rf->BeginAddress; *end = rf->EndAddress;
    return true;
}

// the calls (E8) in the function at rva, in order, as {site, target}; only calls to a function start count
std::vector<std::pair<std::uint32_t, std::uint32_t>> Calls(std::uint32_t rva) {
    std::vector<std::pair<std::uint32_t, std::uint32_t>> out;
    std::uint32_t end = 0;
    if (!FuncAt(rva, &end)) return out;
    for (std::uint32_t i = rva; i + 5 <= end; i++) {
        if (g_ib[i] != 0xE8) continue;
        std::int32_t rel; memcpy(&rel, g_ib + i + 1, 4);
        std::uint32_t t = (std::uint32_t)(i + 5 + rel);
        if (InText(t) && FuncAt(t, nullptr)) { out.push_back({ i, t }); i += 4; }
    }
    return out;
}
std::uint32_t CallN(std::uint32_t fn, std::size_t n) {   // n from 1
    auto c = Calls(fn);
    return fn && n >= 1 && n <= c.size() ? c[n - 1].second : 0;
}

// a luaL_Reg table whose first two names are a and b; then a function in it by name
const std::uint64_t* g_regs[8];
const std::uint64_t* FindReg(const char* a, const char* b) {
    for (std::uint32_t o = g_rdLo; o + 32 <= g_rdHi; o += 8) {
        auto p = (const std::uint64_t*)(g_ib + o);
        const char* s0 = Str(p[0]);
        if (!s0 || strcmp(s0, a)) continue;
        const char* s1 = Str(p[2]);
        if (!s1 || strcmp(s1, b)) continue;
        if (!InText(p[1] - Base()) || !InText(p[3] - Base())) continue;
        return p;
    }
    return nullptr;
}
std::uint32_t RegFn(const std::uint64_t* reg, const char* name) {
    if (!reg) return 0;
    for (int i = 0; i < 64 && reg[2 * i]; i++) {
        const char* s = Str(reg[2 * i]);
        if (!s) break;
        if (!strcmp(s, name)) return (std::uint32_t)(reg[2 * i + 1] - Base());
    }
    return 0;
}

// the function that refers to a string (a rip-relative lea of it), the first one at least `minSize` long
std::uint32_t FuncUsing(const char* text, std::uint32_t minSize) {
    std::size_t n = strlen(text) + 1;
    for (std::uint32_t s = g_rdLo; s + n <= g_rdHi; s++) {
        if (memcmp(g_ib + s, text, n) || g_ib[s - 1] != 0) continue;
        for (std::uint32_t i = g_textLo; i + 7 <= g_textHi; i++) {
            std::uint8_t r = g_ib[i], op = g_ib[i + 1], m = g_ib[i + 2];
            if ((r != 0x48 && r != 0x4C) || op != 0x8D || (m & 0xC7) != 0x05) continue;
            std::int32_t d; memcpy(&d, g_ib + i + 3, 4);
            if (i + 7 + d != s) continue;
            std::uint32_t b, e;
            if (FuncOf(i, &b, &e) && e - b >= minSize) return b;
        }
    }
    return 0;
}


// the first rip-relative lea of a string that starts with `prefix` (its instruction's rva), or 0
std::uint32_t LeaOfPrefix(const char* prefix) {
    std::size_t n = strlen(prefix);
    for (std::uint32_t s = g_rdLo + 1; s + n <= g_rdHi; s++) {
        if (memcmp(g_ib + s, prefix, n) || g_ib[s - 1] != 0) continue;
        for (std::uint32_t i = g_textLo; i + 7 <= g_textHi; i++) {
            std::uint8_t r = g_ib[i], op = g_ib[i + 1], m = g_ib[i + 2];
            if ((r != 0x48 && r != 0x4C) || op != 0x8D || (m & 0xC7) != 0x05) continue;
            std::int32_t d; memcpy(&d, g_ib + i + 3, 4);
            if (i + 7 + d == s) return i;
        }
    }
    return 0;
}
// the disp32 of the last instruction in [lo, hi) whose bytes start with `pat` (0x100 = any byte), then disp32
std::uint32_t LastDisp(std::uint32_t lo, std::uint32_t hi, const int* pat, int n) {
    std::uint32_t found = 0;
    for (std::uint32_t i = lo; i + n + 4 <= hi; i++) {
        bool ok = true;
        for (int k = 0; k < n && ok; k++) ok = pat[k] == 0x100 || g_ib[i + k] == pat[k];
        if (ok) memcpy(&found, g_ib + i + n, 4);
    }
    return found;
}

// ---- the site's weather and clock: where they are on this build (the game's own "weather: tick ..." log line
// reads them all off the site, just before it calls its log)
struct SiteFields { bool ok = false; std::uint32_t money = 0, precip = 0, tick = 0, temp = 0, rain = 0, snow = 0, wet = 0, season = 0; } g_sf;
void FindSiteFields() {
    std::uint32_t lea = LeaOfPrefix("weather: tick %d, %s, temperature");
    if (!lea) { Log("luau: world: the game's weather line was not found: no world.weather / world.tick"); return; }
    std::uint32_t lo = lea > 0xA0 ? lea - 0xA0 : lea;
    static const int temp[] = { 0xC5, 0xFA, 0x10, 0x93 }, rain[] = { 0xC5, 0xFA, 0x10, 0x83 }, snow[] = { 0xC5, 0xFA, 0x10, 0x8B },
                     wet[] = { 0xC5, 0x100, 0x5A, 0x9B }, season[] = { 0x0F, 0xB6, 0x83 }, tick[] = { 0x8B, 0x93 };
    g_sf.temp = LastDisp(lo, lea, temp, 4); g_sf.rain = LastDisp(lo, lea, rain, 4); g_sf.snow = LastDisp(lo, lea, snow, 4);
    g_sf.wet = LastDisp(lo, lea, wet, 4); g_sf.season = LastDisp(lo, lea, season, 3);
    // the tick: the most used "mov edx, [rbx+disp32]" of the whole function
    std::uint32_t b = 0, e = 0;
    if (FuncOf(lea, &b, &e)) {
        std::uint32_t best = 0; int bestN = 0;
        for (std::uint32_t i = b; i + 6 <= e; i++) {
            if (g_ib[i] != 0x8B || g_ib[i + 1] != 0x93) continue;
            std::uint32_t d; memcpy(&d, g_ib + i + 2, 4);
            int c = 0;
            for (std::uint32_t j = b; j + 6 <= e; j++) if (g_ib[j] == 0x8B && g_ib[j + 1] == 0x93 && !memcmp(g_ib + j + 2, &d, 4)) c++;
            if (c > bestN) { bestN = c; best = d; }
        }
        g_sf.tick = best;
    }
    auto sane = [](std::uint32_t d) { return d >= 0x100 && d < 0x40000; };
    // the "falling" flag: the season code sets a byte to 1 right before it stores rain and snowfall
    // (mov byte [rcx + disp32], 1 a few bytes before the rain store), the snow and rain run only while it is set
    if (std::uint32_t sl = LeaOfPrefix("season: %s chosen at tick")) {
        for (std::uint32_t i = sl > 0x300 ? sl - 0x300 : 0; i < sl && !g_sf.precip; i++) {
            if (g_ib[i] != 0xC6 || (g_ib[i + 1] & 0xF8) != 0x80 || g_ib[i + 6] != 1) continue;
            std::uint32_t disp; memcpy(&disp, g_ib + i + 2, 4);
            for (std::uint32_t j = i + 7; j < i + 0x30; j++)
                if (!memcmp(g_ib + j, &g_sf.rain, 4) && g_sf.rain) { g_sf.precip = disp; break; }
        }
    }
    // the money: the sale adds the price to a double and stores it (vmovsd [reg + disp32], xmm0) just before
    // its "sell: %splayer %d sold" log line
    if (std::uint32_t ml = LeaOfPrefix("sell: %splayer %d sold")) {
        for (std::uint32_t i = ml > 0x80 ? ml - 0x80 : 0; i < ml; i++)
            // modrm: [reg + disp32] from any xmm (xmm0 on 6567, xmm1 on 48a77946f76f), no SIB
            if (g_ib[i] == 0xC5 && g_ib[i + 1] == 0xFB && g_ib[i + 2] == 0x11 && (g_ib[i + 3] & 0xC0) == 0x80 && (g_ib[i + 3] & 7) != 4) {
                std::uint32_t d; memcpy(&d, g_ib + i + 4, 4);
                if (d > 0x1000 && d < 0x100000) { g_sf.money = d; break; }
            }
    }
    Log("luau: world: money at site+0x%X%s", g_sf.money, g_sf.money ? "" : " (not found: world.money is off)");
    Log("luau: world: falling flag +0x%X%s", g_sf.precip, g_sf.precip ? "" : " (not found: set_weather cannot start snow or rain)");
    g_sf.ok = sane(g_sf.temp) && sane(g_sf.rain) && sane(g_sf.snow) && sane(g_sf.wet) && sane(g_sf.season) && sane(g_sf.tick);
    Log("luau: world: site tick +0x%X, temperature +0x%X, rain +0x%X, snowfall +0x%X, wetness +0x%X, season +0x%X%s",
        g_sf.tick, g_sf.temp, g_sf.rain, g_sf.snow, g_sf.wet, g_sf.season, g_sf.ok ? "" : ": NOT all found, world.weather is off");
}


// ---- sessions (multiplayer): whether this game is in one and which player it is (0 is the host). The game's own
// "ask the host" routine checks both before it sends anything: it tests the session flag (cmp byte [reg + disp32], 0)
// just before it picks the text "not in this session", and further on loads this game's player number into edx
// (mov edx, [reg + disp32]) to pass on as the asker. 6567: +0x16448 and +0x15D54, d688: +0x15E28 and +0x15734,
// 9b728: +0x15A88 and +0x153B4.
bool ReadSite(std::uint32_t off, void* out, std::size_t n);
struct SessionFields { std::uint32_t online = 0, player = 0, owners = 0, spawnBeside = 0; } g_ss;
void FindSession() {
    if (std::uint32_t l = LeaOfPrefix("not in this session")) {
        for (std::uint32_t i = l > 0x40 ? l - 0x40 : 0; i < l; i++)
            if (g_ib[i] == 0x80 && (g_ib[i + 1] & 0xF8) == 0xB8 && g_ib[i + 6] == 0) { memcpy(&g_ss.online, g_ib + i + 2, 4); break; }
        for (std::uint32_t i = l; i < l + 0x200 && i + 7 <= g_textHi; i++) {
            if (g_ib[i] == 0x41 && g_ib[i + 1] == 0x8B && (g_ib[i + 2] & 0xF8) == 0x90) { memcpy(&g_ss.player, g_ib + i + 3, 4); break; }
            if (g_ib[i] == 0x8B && (g_ib[i + 1] & 0xF8) == 0x90 && g_ib[i + 1] != 0x94) { memcpy(&g_ss.player, g_ib + i + 2, 4); break; }
        }
    }
    // who simulates each machine: a vector<int32> by machine number, the player's (the game's "asked of its simulator"
    // test: mov rcx, [rsi + disp32] ... cmp [rcx + rdx*4], r15d with the player's number). 6567: +0x15D58
    if (std::uint32_t l = LeaOfPrefix(": asked of its simulator"))
        for (std::uint32_t i = l > 0x40 ? l - 0x40 : 0; i + 7 < l; i++)
            if ((g_ib[i] == 0x48 || g_ib[i] == 0x49) && g_ib[i + 1] == 0x8B && (g_ib[i + 2] & 0xF8) == 0x88) {
                std::uint32_t d; memcpy(&d, g_ib + i + 3, 4);
                if (d == g_ss.player + 4) { g_ss.owners = d; break; }
            }
    // the game's spawn beside the player (the shop's): asks the host on a guest, tells every guest on the host
    if (std::uint32_t l = LeaOfPrefix("spawn beside: %s asked of the host")) {
        std::uint32_t b = 0, e = 0;
        static const std::uint8_t kPro[] = { 0x53, 0x48, 0x83, 0xEC, 0x40, 0x49, 0x89, 0xCA, 0x49, 0x89, 0xD3, 0x4C, 0x89, 0xC3 };
        if (FuncOf(l, &b, &e) && !memcmp(g_ib + b, kPro, sizeof kPro)) g_ss.spawnBeside = b;   // (site, row, why, flag)
    }
    auto sane = [](std::uint32_t d) { return d >= 0x1000 && d < 0x40000; };
    if (!sane(g_ss.online) || !sane(g_ss.player)) g_ss = {};
    Log("luau: sessions: in-session flag site+0x%X, this game's player site+0x%X, simulators site+0x%X, spawn beside "
        "game+0x%X%s", g_ss.online, g_ss.player, g_ss.owners, g_ss.spawnBeside,
        g_ss.online ? "" : " (NOT found: scripts see single player, and nothing is held back on a guest)");
}
// in a multiplayer session (host or guest)
bool Online() { std::uint8_t b = 0; return g_ss.online && ReadSite(g_ss.online, &b, 1) && b; }
// this game's player number in the session (0 the host, and 0 in single player)
int PlayerNo() { std::int32_t p = 0; if (!Online() || !ReadSite(g_ss.player, &p, 4)) return 0; return p; }
// whose game changes the world: single player, or the host's in a session
bool IsHost() { return !Online() || PlayerNo() == 0; }
// a world-changing call on a guest's game is not made: the host's game owns the site, and a change made on one guest's
// game alone would leave the players' worlds apart. Told once a call in the log.
bool GuestRefused(const char* fn) {
    if (IsHost()) return false;
    static std::vector<std::string> told;
    for (auto& t : told) if (t == fn) return true;
    told.push_back(fn);
    Log("luau: %s on a guest's game: not done, only the host's game changes the world in a session (loader.is_host())", fn);
    return true;
}

// ---- `terrain`: the ground under any point. Every machine carries the game's own ground queries as std::function
// members (what the game's body:height() and body:ground() use): a height at (x, z), a material id at a point, and
// the id's name. The loader finds their offsets in those two script functions, by their bytes.
struct TerrainFns { bool ok = false; std::uint32_t hCheck = 0, hStore = 0, hCall = 0, idCheck = 0, idStore = 0, idCall = 0,
                    nmCheck = 0, nmStore = 0, nmCall = 0; } g_tf;
std::uint32_t FindBytes(const std::uint8_t* pat, std::size_t n) {
    std::uint32_t hit = 0; int hits = 0;
    for (std::uint32_t i = g_textLo; i + n <= g_textHi; i++) if (g_ib[i] == pat[0] && !memcmp(g_ib + i, pat, n)) { hit = i; hits++; }
    return hits == 1 ? hit : 0;
}
// the disp32 after the first `op` bytes in [at, at + span) at or after `from` (0 when missing); *pos = where it was
std::uint32_t DispAfter(std::uint32_t at, std::uint32_t span, const char* op, std::size_t n, std::uint32_t* pos = nullptr) {
    for (std::uint32_t i = at; i + n + 4 <= at + span; i++)
        if (!memcmp(g_ib + i, op, n)) { std::uint32_t d; memcpy(&d, g_ib + i + n, 4); if (pos) *pos = i + (std::uint32_t)n + 4; return d; }
    return 0;
}
void FindTerrain() {
    static const std::uint8_t h[] = { 0x48, 0x83, 0xEC, 0x78, 0x4C, 0x8B, 0x49, 0x08, 0x48, 0x63, 0xD2, 0x48, 0x8D, 0x44, 0x24, 0x5F };
    static const std::uint8_t m[] = { 0x56, 0x53, 0x48, 0x83, 0xEC, 0x78, 0x4C, 0x8B, 0x4A, 0x08, 0x48, 0x8D, 0x44, 0x24, 0x5F, 0x48,
                                      0x89, 0xCB, 0x48, 0x89, 0xD6, 0x48, 0x83, 0xE0, 0xE0 };
    // 48a77946f76f: the material function loads its arguments in another order (same operands after them)
    static const std::uint8_t m2[] = { 0x56, 0x53, 0x48, 0x83, 0xEC, 0x78, 0x48, 0x89, 0xD6, 0x48, 0x8D, 0x54, 0x24, 0x5F, 0x48,
                                       0x89, 0xCB, 0x4C, 0x8B, 0x4E, 0x08, 0x48, 0x83, 0xE2, 0xE0 };
    std::uint32_t H = FindBytes(h, sizeof h), M = FindBytes(m, sizeof m);
    if (!M) M = FindBytes(m2, sizeof m2);
    if (H) {
        g_tf.hCheck = DispAfter(H, 0x80, "\x49\x83\xB9", 3); g_tf.hStore = DispAfter(H, 0x80, "\x49\x8D\x89", 3);
        g_tf.hCall = DispAfter(H, 0x80, "\x41\xFF\x91", 3);
    }
    if (M) {
        std::uint32_t after = 0;
        g_tf.idCheck = DispAfter(M, 0x90, "\x49\x83\xB9", 3); g_tf.idStore = DispAfter(M, 0x90, "\x49\x8D\x91", 3);
        g_tf.idCall = DispAfter(M, 0x90, "\x41\xFF\x91", 3, &after);
        if (after) {
            g_tf.nmCheck = DispAfter(after, 0x40, "\x48\x83\xB8", 3); g_tf.nmStore = DispAfter(after, 0x40, "\x48\x8D\x90", 3);
            std::uint32_t p2 = 0; DispAfter(after, 0x40, "\x48\x8D\x90", 3, &p2);
            g_tf.nmCall = p2 ? DispAfter(p2, 0x10, "\xFF\x90", 2) : 0;
        }
    }
    g_tf.ok = g_tf.hCheck && g_tf.hStore && g_tf.hCall && g_tf.hCall == g_tf.hStore + 0x18 && g_tf.idCall == g_tf.idStore + 0x18 &&
              g_tf.nmCall == g_tf.nmStore + 0x18;
    Log("luau: terrain: height at machine+0x%X, material at +0x%X, names at +0x%X (functions +0x%X, +0x%X)%s", g_tf.hStore,
        g_tf.idStore, g_tf.nmStore, H, M, g_tf.ok ? "" : ": NOT found, terrain is off");
}
bool IsFnStart(std::uintptr_t p) {
    if (p < Base()) return false;
    std::uint64_t r = p - Base();
    return InText(r) && FuncAt((std::uint32_t)r, nullptr);
}
// a machine of this site that carries the ground queries (any will do: they ask the same ground)
std::uintptr_t GroundCarrier() {
    if (!g_tf.ok || !g_site) return 0;
    int n = ml::MachineCount(g_site);
    for (int i = 0; i < n; i++) {
        std::uintptr_t m = ml::Machine(g_site, i);
        if (!m) continue;
        __try {
            std::uintptr_t c = *(std::uintptr_t*)(m + g_tf.hCall), c2 = *(std::uintptr_t*)(m + g_tf.idCall), c3 = *(std::uintptr_t*)(m + g_tf.nmCall);
            if (*(std::uintptr_t*)(m + g_tf.hCheck) && IsFnStart(c) && IsFnStart(c2) && IsFnStart(c3)) {
                static std::uintptr_t said = 0;
                if (said != m) { said = m; Log("luau: terrain: asking machine %d at %p (site %p), height invoker game+0x%llX, storage %p %p",
                    i, (void*)m, (void*)g_site, (unsigned long long)(c - Base()), *(void**)(m + g_tf.hStore), *(void**)(m + g_tf.hStore + 8)); }
                return m;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    return 0;
}
bool GroundHeight(double x, double z, double* out) {
    std::uintptr_t m = GroundCarrier();
    if (!m) return false;
    float fx = (float)x, fz = (float)z;
    using Fn = float (*)(void*, float*, float*);
    __try { *out = (*(Fn*)(m + g_tf.hCall))((void*)(m + g_tf.hStore), &fx, &fz); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    return std::isfinite(*out);
}
// the material at a point: its id (-1: none) and name (copied, at most n-1 bytes)
bool GroundMaterial(double x, double y, double z, int* id, char* name, int n) {
    std::uintptr_t m = GroundCarrier();
    if (!m) return false;
    alignas(32) double pos[4] = { x, y, z, 0 };
    alignas(16) std::uint8_t out[64] = {};
    struct GStr { char* p; std::uint64_t len; char buf[16]; };
    alignas(16) GStr s{};
    name[0] = 0;
    __try {
        using IdFn = void (*)(void*, void*, double*);
        (*(IdFn*)(m + g_tf.idCall))(out, (void*)(m + g_tf.idStore), pos);
        memcpy(id, out, 4);
        if (*id == -1 || !*(std::uintptr_t*)(m + g_tf.nmCheck)) return true;
        int key = *id;
        using NmFn = void (*)(GStr*, void*, int*);
        (*(NmFn*)(m + g_tf.nmCall))(&s, (void*)(m + g_tf.nmStore), &key);
        if (s.p && s.len < 256) snprintf(name, (size_t)n, "%.*s", (int)s.len, s.p);   // a long name's heap copy is left (rare, small)
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    return true;
}

template <class T> T As(std::uint32_t rva) { return rva ? (T)(g_ib + rva) : nullptr; }

// ---- the loader's library, `loader`
MLLuau& L_ = g_lua;
int LibLog(void* L) {
    int n = L_.gettop(L);
    std::string line;
    for (int i = 1; i <= n; i++) {
        std::size_t len = 0;
        const char* s = L_.tolstring(L, i, &len);
        if (i > 1) line += ' ';
        line.append(s ? s : "", len);
        L_.settop(L, -2);                                  // tolstring pushed a copy
    }
    Log("luau: %s", line.c_str());
    return 0;
}
int LibToast(void* L) {
    const char* s = L_.checklstring(L, 1, nullptr);
    if (g_api) g_api->Toast(s);
    return 0;
}
int LibPlayerPos(void* L) {
    double p[3];
    if (!g_api || !g_site || !g_api->PlayerPos(g_site, p)) { L_.pushnil(L); return 1; }
    L_.pushvector(L, (float)p[0], (float)p[1], (float)p[2]);
    return 1;
}
// loader.session() -> { online = in a multiplayer session, host = this game is the host (or single player),
// player = this game's player number, 0 for the host }; loader.is_host() -> whose game changes the world
int LibSession(void* L) {
    L_.createtable(L, 0, 3);
    L_.pushboolean(L, Online()); L_.setfield(L, -2, "online");
    L_.pushboolean(L, IsHost()); L_.setfield(L, -2, "host");
    L_.pushinteger(L, PlayerNo()); L_.setfield(L, -2, "player");
    return 1;
}
int LibIsHost(void* L) { L_.pushboolean(L, IsHost()); return 1; }
// loader.simulator(name) -> the player whose game simulates that machine (its driver, the host when nobody drives
// it; 0 in single player), nil when there is no such machine. loader.simulated_here(name) -> that player is this game:
// only there does the machine's step() run and only there may a script move it or write its joints
int SimulatorOf(const char* want) {
    int n = g_api && g_site ? ml::MachineCount(g_site) : 0;
    char name[128];
    for (int i = 0; i < n; i++) {
        std::uintptr_t m = ml::Machine(g_site, i);
        if (m && g_api->MachineName(m, name, sizeof name) && !strcmp(name, want)) return net::Simulator(g_site, (std::uint64_t)i);
    }
    return -2;
}
int LibSimulator(void* L) {
    int who = SimulatorOf(L_.checklstring(L, 1, nullptr));
    if (who < -1) L_.pushnil(L); else L_.pushinteger(L, who);
    return 1;
}
int LibSimulatedHere(void* L) {
    int who = SimulatorOf(L_.checklstring(L, 1, nullptr));
    L_.pushboolean(L, who >= 0 && who == PlayerNo());
    return 1;
}
int LibControlled(void* L) {
    char name[128];
    std::uintptr_t m = g_api && g_site ? g_api->Controlled(g_site) : 0;
    if (!m || !g_api->MachineName(m, name, sizeof name)) { L_.pushnil(L); return 1; }
    L_.pushstring(L, name);
    return 1;
}


// ---- `world`: the site, read only
bool ReadSite(std::uint32_t off, void* out, std::size_t n) {
    if (!g_site || !off) return false;
    __try { memcpy(out, (const void*)(g_site + off), n); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
int WorldTick(void* L) {
    std::int32_t t = 0;
    if (!g_sf.ok || !ReadSite(g_sf.tick, &t, 4)) { L_.pushnil(L); return 1; }
    L_.pushinteger(L, t);
    return 1;
}
int WorldWeather(void* L) {
    float temp = 0, rain = 0, snow = 0, wet = 0; std::uint8_t season = 0;
    if (!g_sf.ok || !ReadSite(g_sf.temp, &temp, 4) || !ReadSite(g_sf.rain, &rain, 4) || !ReadSite(g_sf.snow, &snow, 4) ||
        !ReadSite(g_sf.wet, &wet, 4) || !ReadSite(g_sf.season, &season, 1)) { L_.pushnil(L); return 1; }
    static const char* names[] = { "summer", "fall", "winter", "spring" };
    L_.createtable(L, 0, 5);
    L_.pushstring(L, season < 4 ? names[season] : "summer"); L_.setfield(L, -2, "season");
    L_.pushnumber(L, temp); L_.setfield(L, -2, "temperature");
    L_.pushnumber(L, rain); L_.setfield(L, -2, "rain");
    L_.pushnumber(L, snow); L_.setfield(L, -2, "snowfall");
    L_.pushnumber(L, wet); L_.setfield(L, -2, "wetness");
    return 1;
}

// ---- stage 3: changing the world. world.set_weather holds values on the site each tick (the game's weather model
// would put its own back); loader.spawn queues an order the spawner runs in its next frame (not inside a script step)
struct WeatherHold { bool on = false, has[5] = {}; float v[4] = {}; std::uint8_t season = 0; } g_wh;
void ApplyWeather() {
    if (!g_wh.on || !g_site || !g_sf.ok) return;
    std::uint32_t off[4] = { g_sf.temp, g_sf.rain, g_sf.snow, g_sf.wet };
    __try {
        for (int i = 0; i < 4; i++) if (g_wh.has[i]) *(float*)(g_site + off[i]) = g_wh.v[i];
        if (g_wh.has[4]) *(std::uint8_t*)(g_site + g_sf.season) = g_wh.season;
        if (g_sf.precip && (g_wh.has[1] || g_wh.has[2]))
            *(std::uint8_t*)(g_site + g_sf.precip) = (g_wh.has[1] && g_wh.v[1] > 0) || (g_wh.has[2] && g_wh.v[2] > 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) { g_wh.on = false; }
}
// world.set_weather{ temperature, rain, snowfall, wetness, season } holds those (the rest stays the game's);
// world.set_weather(nil) gives the weather back to the game
int WorldSetWeather(void* L) {
    if (GuestRefused("world.set_weather")) return 0;
    if (L_.type(L, 1) != 6) { g_wh = {}; Log("luau: world.set_weather: back to the game's weather"); return 0; }
    static const char* keys[4] = { "temperature", "rain", "snowfall", "wetness" };
    static const float lo[4] = { -60, 0, 0, 0 }, hi[4] = { 60, 500, 10, 1 };
    WeatherHold w; w.on = true;
    for (int i = 0; i < 4; i++) {
        L_.getfield(L, 1, keys[i]);
        if (L_.type(L, -1) != 0) {
            double v = L_.checknumber(L, -1);
            w.has[i] = true; w.v[i] = (float)(v < lo[i] ? lo[i] : v > hi[i] ? hi[i] : v);
        }
        L_.settop(L, -2);
    }
    L_.getfield(L, 1, "season");
    if (L_.type(L, -1) != 0) {
        const char* s = L_.checklstring(L, -1, nullptr);
        static const char* names[] = { "summer", "fall", "winter", "spring" };
        for (int i = 0; i < 4; i++) if (!strcmp(s, names[i])) { w.has[4] = true; w.season = (std::uint8_t)i; }
        if (!w.has[4]) L_.error(L, "world.set_weather: season is summer, fall, winter or spring");
    }
    L_.settop(L, -2);
    g_wh = w;
    ApplyWeather();
    return 0;
}
struct SpawnReq { std::string item; bool station; int move = 0; float x = 0, z = 0, yaw = 0; };
std::vector<SpawnReq> g_spawns;
CRITICAL_SECTION g_spawnCs; bool g_spawnCsInit = false;
std::uintptr_t FindByName(const char* want);
// world.move in a session: only the game that simulates a machine moves it (its state streams to the others; a move
// on another game is undone by the next state). Told once a machine in the log.
bool MovableHere(const char* want) {
    if (!net::Online(g_site)) return true;
    int n = g_api ? ml::MachineCount(g_site) : 0;
    char name[128];
    for (int i = 0; i < n; i++) {
        std::uintptr_t m = ml::Machine(g_site, i);
        if (!m || !g_api->MachineName(m, name, sizeof name) || strcmp(name, want)) continue;
        if (net::SimulatedHere(g_site, (std::uint64_t)i)) return true;
        static std::vector<std::string> told;
        bool seen = false; for (auto& t : told) if (t == want) seen = true;
        if (!seen) { told.push_back(want); Log("luau: world.move(%s): player %d's game simulates it, so only that game moves it", want, net::Simulator(g_site, (std::uint64_t)i)); }
        return false;
    }
    return true;                                         // no such machine: world.move says so itself
}

// world.money() -> this player's game's balance; world.add_money(amount) adds (negative takes), returns the new one
int WorldMoney(void* L) {
    double v = 0;
    if (!g_sf.money || !ReadSite(g_sf.money, &v, 8) || !std::isfinite(v)) { L_.pushnil(L); return 1; }
    L_.pushnumber(L, v); return 1;
}
int WorldAddMoney(void* L) {
    double add = L_.checknumber(L, 1), v = 0;
    if (GuestRefused("world.add_money")) { L_.pushnil(L); return 1; }
    if (!std::isfinite(add) || !g_sf.money || !ReadSite(g_sf.money, &v, 8)) { L_.pushnil(L); return 1; }
    v += add;
    __try { *(double*)(g_site + g_sf.money) = v; } __except (EXCEPTION_EXECUTE_HANDLER) { L_.pushnil(L); return 1; }
    Log("luau: world.add_money(%.2f): balance %.2f", add, v);
    L_.pushnumber(L, v); return 1;
}
// world.move(name, x, z [, yaw degrees]): a machine put down there in the next frame, the game's own put-down
int WorldMove(void* L) {
    const char* name = L_.checklstring(L, 1, nullptr);
    if (!MovableHere(name)) { L_.pushboolean(L, 0); return 1; }
    SpawnReq r{ name, false, 1, (float)L_.checknumber(L, 2), (float)L_.checknumber(L, 3), L_.type(L, 4) == 3 ? (float)L_.checknumber(L, 4) : 0.0f };
    if (!g_spawnCsInit) { InitializeCriticalSection(&g_spawnCs); g_spawnCsInit = true; }
    EnterCriticalSection(&g_spawnCs);
    bool ok = g_spawns.size() < 8 && FindByName(name);
    if (ok) g_spawns.push_back(r);
    LeaveCriticalSection(&g_spawnCs);
    L_.pushboolean(L, ok);
    return 1;
}
extern std::uint32_t g_claimFn, g_doneRecs;
int JobIndex(const char* want);
int WorldCompleteJob(void* L) {
    const char* name = L_.checklstring(L, 1, nullptr);
    if (GuestRefused("world.complete_job")) { L_.pushboolean(L, 0); return 1; }
    if (!g_spawnCsInit) { InitializeCriticalSection(&g_spawnCs); g_spawnCsInit = true; }
    EnterCriticalSection(&g_spawnCs);
    bool ok = g_claimFn && g_spawns.size() < 8 && JobIndex(name) >= 0;
    if (ok) { SpawnReq r{ name, false, 3 }; g_spawns.push_back(r); }
    LeaveCriticalSection(&g_spawnCs);
    L_.pushboolean(L, ok);
    return 1;
}
// world.remove(name): the machine (and what it carries) taken off the site in the next frame, the game's own removal
std::uint32_t g_removeFn = 0;
int WorldRemove(void* L) {
    const char* name = L_.checklstring(L, 1, nullptr);
    if (GuestRefused("world.remove")) { L_.pushboolean(L, 0); return 1; }
    if (!g_spawnCsInit) { InitializeCriticalSection(&g_spawnCs); g_spawnCsInit = true; }
    EnterCriticalSection(&g_spawnCs);
    bool ok = g_removeFn && g_spawns.size() < 8 && FindByName(name);
    if (ok) { SpawnReq r{ name, false, 2 }; g_spawns.push_back(r); }
    LeaveCriticalSection(&g_spawnCs);
    L_.pushboolean(L, ok);
    return 1;
}
// loader.spawn(item [, "station"]): the shop item (its row name, "dozer" or a mod's item id) is ordered in the next
// frame, beside the player ("station": at the forward station). True when queued; the log says what came.
int LoaderSpawn(void* L) {
    const char* item = L_.checklstring(L, 1, nullptr);
    bool station = false;
    if (L_.type(L, 2) == 5) station = !strcmp(L_.checklstring(L, 2, nullptr), "station");
    if (!g_spawnCsInit) { InitializeCriticalSection(&g_spawnCs); g_spawnCsInit = true; }
    EnterCriticalSection(&g_spawnCs);
    bool ok = g_spawns.size() < 8;
    if (ok) g_spawns.push_back({ item, station });
    LeaveCriticalSection(&g_spawnCs);
    L_.pushboolean(L, ok);
    return 1;
}
// one machine: { name = "dozer", position = vector } (position missing when the game gives none)
bool PushMachine(void* L, std::uintptr_t m) {
    char name[128];
    if (!g_api->MachineName(m, name, sizeof name)) return false;
    double p[3];
    bool pos = ml::MachinePos(m, p);
    L_.createtable(L, 0, 2);
    L_.pushstring(L, name); L_.setfield(L, -2, "name");
    if (pos) { L_.pushvector(L, (float)p[0], (float)p[1], (float)p[2]); L_.setfield(L, -2, "position"); }
    return true;
}
int WorldMachines(void* L) {
    int n = g_api && g_site ? ml::MachineCount(g_site) : 0;
    L_.createtable(L, n, 0);
    int k = 0;
    for (int i = 0; i < n; i++) {
        std::uintptr_t m = ml::Machine(g_site, i);
        if (!m) continue;
        L_.pushinteger(L, ++k);
        if (!PushMachine(L, m)) { L_.settop(L, -2); --k; continue; }
        L_.rawset(L, -3);
    }
    return 1;
}

// the site's job (its mission): the tasks at site+g_jobs.tasks (0x1E0 each: name std::string +8, the job sheet's
// line +0x28, material +0x88, area centre x/z +0x140, width/length +0x148, turn +0x150) and their state at
// site+g_jobs.state (0xA0 each: done byte +0, progress float +4). Found from the mission's own log lines.
struct JobFields { std::uint32_t tasks = 0, state = 0; } g_jobs;
static bool NearAdd1E0(std::uint32_t i) {
    for (std::uint32_t k = i - 20; k < i; k++) if (!memcmp(g_ib + k, "\x48\x05\xE0\x01\x00\x00", 6)) return true;
    return false;
}
void FindJobs() {
    std::uint32_t l = LeaOfPrefix("mission: task %zu, %s, %s at tick"), b = 0, e = 0;
    if (!l || !FuncOf(l, &b, &e)) return;
    // the task list: "imul rax, rdx, 0x1E0; add rax, [rbx + disp32]" (48 69 C2 E0 01 00 00 48 03 83 disp)
    for (std::uint32_t i = l; i < l + 0x30; i++)
        if (!memcmp(g_ib + i, "\x48\x69\xC2\xE0\x01\x00\x00\x48\x03\x83", 10)) { memcpy(&g_jobs.tasks, g_ib + i + 10, 4); break; }
    // the state list: the done scan walks tasks (add rax, 0x1E0) and states (add rcx, 0xA0) side by side; its
    // "mov rcx, [rbx + disp32]" (48 8B 8B disp) comes before
    for (std::uint32_t i = b; i + 16 < e && !g_jobs.state; i++)
        if (!memcmp(g_ib + i, "\x48\x81\xC1\xA0\x00\x00\x00", 7) && NearAdd1E0(i))
            for (std::uint32_t j = i; j > i - 0x60; j--)
                if (g_ib[j] == 0x48 && g_ib[j + 1] == 0x8B && g_ib[j + 2] == 0x8B) { memcpy(&g_jobs.state, g_ib + j + 3, 4); break; }
}
void GameStr(std::uintptr_t a, char* out, size_t cap) {    // a std::string in the game (GCC layout: data, size, buffer)
    std::uint64_t n = *(std::uint64_t*)(a + 8);
    const char* p = *(const char**)a;
    if (n >= cap) n = cap - 1;
    memcpy(out, p, (size_t)n); out[n] = 0;
}
struct TaskRead { char name[128], sheet[256], mat[32]; float a[6]; bool done; float prog; };
bool ReadTask(std::uintptr_t t, std::uintptr_t st, TaskRead* r) {
    memset(r, 0, sizeof *r);
    __try {
        memcpy(r->a, (void*)(t + 0x140), 24);
        GameStr(t + 8, r->name, sizeof r->name); GameStr(t + 0x28, r->sheet, sizeof r->sheet); GameStr(t + 0x88, r->mat, sizeof r->mat);
        if (st) { r->done = *(std::uint8_t*)st != 0; r->prog = *(float*)(st + 4); }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// world.complete_job(name): the task marked done through the game's own claim step (the host's "done by player's
// crew", found from its log line): (site, player, vector of { u32 task, u8 done, float amount })
std::uint32_t g_claimFn = 0, g_doneRecs = 0;
int JobIndex(const char* want) {
    std::uintptr_t tb = 0, te = 0;
    if (!g_jobs.tasks || !ReadSite(g_jobs.tasks, &tb, 8) || !ReadSite(g_jobs.tasks + 8, &te, 8) || te < tb) return -1;
    static TaskRead r;
    for (int i = 0, n = (int)((te - tb) / 0x1E0); i < n && i < 256; i++)
        if (ReadTask(tb + (std::uintptr_t)i * 0x1E0, 0, &r) && !strcmp(r.name, want)) return i;
    return -1;
}
int WorldJobs(void* L) {
    std::uintptr_t tb = 0, te = 0, sb = 0, se = 0;
    if (!g_jobs.tasks || !ReadSite(g_jobs.tasks, &tb, 8) || !ReadSite(g_jobs.tasks + 8, &te, 8) || te < tb || (te - tb) % 0x1E0) { L_.createtable(L, 0, 0); return 1; }
    if (g_jobs.state) { ReadSite(g_jobs.state, &sb, 8); ReadSite(g_jobs.state + 8, &se, 8); }
    int n = (int)((te - tb) / 0x1E0), ns = se > sb ? (int)((se - sb) / 0xA0) : 0;
    if (n > 256) n = 256;
    L_.createtable(L, n, 0);
    static TaskRead r;
    for (int i = 0; i < n; i++) {
        if (!ReadTask(tb + (std::uintptr_t)i * 0x1E0, i < ns ? sb + (std::uintptr_t)i * 0xA0 : 0, &r)) break;
        const char* name = r.name; const char* sheet = r.sheet; const char* mat = r.mat; float* a = r.a; bool done = r.done; float prog = r.prog;
        if (g_doneRecs) {                              // the game's done record: the tick it was done, -1 while open
            std::uintptr_t rb = 0, re = 0; std::int32_t at = -1;
            if (ReadSite(g_doneRecs, &rb, 8) && ReadSite(g_doneRecs + 8, &re, 8) && re > rb && (re - rb) / 0x14 > (std::uintptr_t)i) {
                __try { at = *(std::int32_t*)(rb + (std::uintptr_t)i * 0x14); } __except (EXCEPTION_EXECUTE_HANDLER) {}
                done = at >= 0;
            }
        }
        L_.pushinteger(L, i + 1);
        L_.createtable(L, 0, 10);
        L_.pushstring(L, name); L_.setfield(L, -2, "name");
        L_.pushstring(L, sheet); L_.setfield(L, -2, "sheet");
        if (*mat) { L_.pushstring(L, mat); L_.setfield(L, -2, "material"); }
        L_.pushnumber(L, a[0]); L_.setfield(L, -2, "x");
        L_.pushnumber(L, a[1]); L_.setfield(L, -2, "z");
        L_.pushnumber(L, a[2]); L_.setfield(L, -2, "width");
        L_.pushnumber(L, a[3]); L_.setfield(L, -2, "length");
        L_.pushnumber(L, a[4]); L_.setfield(L, -2, "yaw");
        L_.pushboolean(L, done); L_.setfield(L, -2, "done");
        L_.pushnumber(L, prog); L_.setfield(L, -2, "progress");
        L_.rawset(L, -3);
    }
    return 1;
}
std::uintptr_t FindByName(const char* want) {
    int n = g_api && g_site ? ml::MachineCount(g_site) : 0;
    char name[128];
    for (int i = 0; i < n; i++) {
        std::uintptr_t m = ml::Machine(g_site, i);
        if (m && g_api->MachineName(m, name, sizeof name) && !strcmp(name, want)) return m;
    }
    return 0;
}
int WorldFind(void* L) {
    const char* want = L_.checklstring(L, 1, nullptr);
    std::uintptr_t m = FindByName(want);
    if (!m || !PushMachine(L, m)) L_.pushnil(L);
    return 1;
}

// ---- world.info(name): another machine's readings. The game's machine.* script functions each call one slot of a
// small interface object whose +8 is the script's machine. A copy of the calling script's interface with another
// machine at +8 asks the same of that machine. The slots are read from the game's machine library by name.
struct InfoField { const char* name; bool isBool; std::uint32_t slot; };
InfoField g_info[] = { { "running", true }, { "occupied", true }, { "stalled", true }, { "towing", true },
                       { "rpm", false }, { "speed", false }, { "forward_speed", false }, { "throttle", false },
                       { "load", false }, { "wet", false } };
std::uint32_t g_cbFn = 0;   // lua_callbacks-like: returns where the script's context pointer is kept
void FindInfo() {
    auto reg = FindReg("lever", "pressed");
    int found = 0;
    for (auto& f : g_info) {
        std::uint32_t fn = RegFn(reg, f.name);
        if (!fn) continue;
        for (std::uint32_t i = fn; i < fn + 0x40; i++) {
            if (!g_cbFn && g_ib[i] == 0xE8) { std::int32_t d; memcpy(&d, g_ib + i + 1, 4); g_cbFn = i + 5 + d; }
            std::uint8_t mr = g_ib[i + 1];   // call [reg + disp]: FF /2, no SIB
            if (g_ib[i] == 0xFF && (mr & 0xF8) == 0x50 && mr != 0x54) { f.slot = g_ib[i + 2]; break; }
            if (g_ib[i] == 0xFF && (mr & 0xF8) == 0x90 && mr != 0x94) { memcpy(&f.slot, g_ib + i + 2, 4); break; }
        }
        if (f.slot && f.slot < 0x400 && !(f.slot & 7)) found++; else f.slot = 0;
    }
    Log("luau: world.info: %d of %d readings found (context +0x%X)", found, (int)(sizeof g_info / sizeof g_info[0]), g_cbFn);
}
int WorldInfo(void* L) {
    const char* want = L_.checklstring(L, 1, nullptr);
    std::uintptr_t m = FindByName(want);
    if (!m || !g_cbFn) { L_.pushnil(L); return 1; }
    alignas(16) std::uint8_t fake[0x40];
    std::uintptr_t* vt = nullptr;
    __try {
        auto cb = (void** (*)(void*))(Base() + g_cbFn);
        void** ud = cb(L);
        std::uintptr_t iface = ud && *ud ? *(std::uintptr_t*)*ud : 0;
        if (!iface) { L_.pushnil(L); return 1; }
        memcpy(fake, (void*)iface, sizeof fake);
        // only machines of the calling script's machine class (machines made in the game's machine format):
        // built-in classes keep their readings elsewhere and would give junk
        std::uintptr_t own = *(std::uintptr_t*)(fake + 8);
        if (!own || *(std::uintptr_t*)own != *(std::uintptr_t*)m) { L_.pushnil(L); return 1; }
        *(std::uintptr_t*)(fake + 8) = m;
        vt = *(std::uintptr_t**)fake;
    } __except (EXCEPTION_EXECUTE_HANDLER) { L_.pushnil(L); return 1; }
    L_.createtable(L, 0, 12);
    L_.pushstring(L, want); L_.setfield(L, -2, "name");
    for (auto& f : g_info) {
        if (!f.slot) continue;
        bool ok = true; double v = 0; bool b = false;
        __try {
            std::uintptr_t fn = vt[f.slot / 8];
            if (f.isBool) b = ((bool (*)(void*))fn)(fake); else v = ((double (*)(void*))fn)(fake);
        } __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
        if (!ok || (!f.isBool && !std::isfinite(v))) continue;
        if (f.isBool) L_.pushboolean(L, b); else L_.pushnumber(L, v);
        L_.setfield(L, -2, f.name);
    }
    return 1;
}

// loader.key_held(mod, setting) / loader.key_pressed(mod, setting): a key of the mod's mod.toml [[setting]] list
// (mod_configs\<mod>.ini), the same keys code mods read. pressed: went down since this mod last asked.
int LoaderKeyHeld(void* L) {
    const char* mod = L_.checklstring(L, 1, nullptr); const char* name = L_.checklstring(L, 2, nullptr);
    L_.pushboolean(L, g_api && g_api->KeyHeld(mod, name));
    return 1;
}
int LoaderKeyPressed(void* L) {
    const char* mod = L_.checklstring(L, 1, nullptr); const char* name = L_.checklstring(L, 2, nullptr);
    L_.pushboolean(L, g_api && g_api->KeyPressed(mod, name));
    return 1;
}
// loader.show(id, text [, seconds]): a line of text on screen (left side, the loader's paper look), kept for
// `seconds` (1 by default: a script that shows something every tick keeps it up); loader.show(id, nil) takes it off
struct ShowLine { std::string id, text; ULONGLONG until; };
std::vector<ShowLine> g_shows;
SRWLOCK g_showLock = SRWLOCK_INIT;

// loader.marker(id, x, y, z, text [, seconds]): a label pinned to a point in the world (drawn where the game's
// camera sees it, with the distance); loader.marker(id, nil) takes it off
struct MarkerPt { std::string id, text; double x, y, z; ULONGLONG until; };
std::vector<MarkerPt> g_marks;
int LoaderMarker(void* L) {
    const char* id = L_.checklstring(L, 1, nullptr);
    bool off = L_.type(L, 2) == 0;
    MarkerPt m{ id, "", 0, 0, 0, 0 };
    if (!off) {
        m.x = L_.checknumber(L, 2); m.y = L_.checknumber(L, 3); m.z = L_.checknumber(L, 4);
        m.text = L_.type(L, 5) == 0 ? "" : std::string(L_.tolstring(L, 5, nullptr)).substr(0, 90);
        double secs = L_.type(L, 6) == 3 ? L_.checknumber(L, 6) : 1.0;
        if (secs < 0.05) secs = 0.05; if (secs > 600) secs = 600;
        m.until = GetTickCount64() + (ULONGLONG)(secs * 1000);
    }
    AcquireSRWLockExclusive(&g_showLock);
    auto it = g_marks.begin();
    while (it != g_marks.end() && it->id != id) ++it;
    if (off) { if (it != g_marks.end()) g_marks.erase(it); }
    else if (it != g_marks.end()) *it = m;
    else if (g_marks.size() < 32) g_marks.push_back(m);
    ReleaseSRWLockExclusive(&g_showLock);
    return 0;
}
// the game's camera: a block near the site with the eye (3 doubles, z again at +0x18, a step behind), the forward direction
// (3 floats at +0x20), near plane and vertical field of view (floats at -0x68, -0x64). Found by those rules, kept
// while they still hold.
std::intptr_t g_camOff = 0;
bool CamOk(std::uintptr_t c) {
    double* e = (double*)c; float* f = (float*)(c + 0x20);
    float nearp = *(float*)(c - 0x68), fov = *(float*)(c - 0x64);
    if (!std::isfinite(e[0]) || !std::isfinite(e[1]) || !std::isfinite(e[2]) || !std::isfinite(e[3]) || fabs(e[3] - e[2]) > 2) return false;
    if (fabs(e[0]) > 1e5 || fabs(e[2]) > 1e5 || fabs(e[1]) > 1e4 || fabs(e[0]) + fabs(e[2]) < 1) return false;
    float l = f[0] * f[0] + f[1] * f[1] + f[2] * f[2];
    return l > 0.98f && l < 1.02f && nearp > 0.01f && nearp < 5 && fov > 10 && fov < 150;
}
bool CamFind(std::uintptr_t site) {
    __try { if (g_camOff && CamOk(site + g_camOff)) return true; } __except (EXCEPTION_EXECUTE_HANDLER) {}
    g_camOff = 0;
    static ULONGLONG last = 0; ULONGLONG now = GetTickCount64();
    if (now - last < 2000) return false;                     // a search at most every 2 s
    last = now;
    for (std::intptr_t o = -0x40000; o < 0x40000; o += 8) {
        std::uintptr_t c = site + o;
        MEMORY_BASIC_INFORMATION mi;
        if ((o & 0xFFF) == 0 && (!VirtualQuery((void*)(c - 0x100), &mi, sizeof mi) || mi.State != MEM_COMMIT)) { o += 0xFF8; continue; }
        __try { if (CamOk(c)) { g_camOff = o; Log("luau: camera at site%+lld", (long long)o); return true; } }
        __except (EXCEPTION_EXECUTE_HANDLER) { o = (o | 0xFFF) - 7; }
    }
    return false;
}
int LoaderShow(void* L) {
    const char* id = L_.checklstring(L, 1, nullptr);
    const char* text = L_.type(L, 2) == 0 ? nullptr : L_.tolstring(L, 2, nullptr);
    double secs = L_.type(L, 3) == 3 ? L_.checknumber(L, 3) : 1.0;
    if (secs < 0.05) secs = 0.05; if (secs > 600) secs = 600;
    AcquireSRWLockExclusive(&g_showLock);
    auto it = g_shows.begin();
    while (it != g_shows.end() && it->id != id) ++it;
    if (!text) { if (it != g_shows.end()) g_shows.erase(it); }
    else {
        ULONGLONG until = GetTickCount64() + (ULONGLONG)(secs * 1000);
        if (it != g_shows.end()) { it->text = text; it->until = until; }
        else if (g_shows.size() < 16) g_shows.push_back({ id, std::string(text).substr(0, 200), until });
    }
    ReleaseSRWLockExclusive(&g_showLock);
    return 0;
}
// world.nearest(position [, part of a name]) -> the nearest machine's table and its distance, or nil
int WorldNearest(void* L) {
    L_.checkany(L, 1);
    // a vector comes in as 3 floats; read it through vector.magnitude-free way: ask Luau for x, y, z fields
    L_.getfield(L, 1, "x"); double x = L_.checknumber(L, -1);
    L_.getfield(L, 1, "y"); double y = L_.checknumber(L, -1);
    L_.getfield(L, 1, "z"); double z = L_.checknumber(L, -1);
    L_.settop(L, L_.gettop(L) - 3);
    const char* part = L_.gettop(L) >= 2 && L_.type(L, 2) == 5 ? L_.checklstring(L, 2, nullptr) : nullptr;
    int n = g_api && g_site ? ml::MachineCount(g_site) : 0;
    std::uintptr_t best = 0; double bestD = 1e300;
    char name[128];
    for (int i = 0; i < n; i++) {
        std::uintptr_t m = ml::Machine(g_site, i);
        double p[3];
        if (!m || !ml::MachinePos(m, p)) continue;
        if (part && (!g_api->MachineName(m, name, sizeof name) || !strstr(name, part))) continue;
        double d = (p[0] - x) * (p[0] - x) + (p[1] - y) * (p[1] - y) + (p[2] - z) * (p[2] - z);
        if (d < bestD) { bestD = d; best = m; }
    }
    if (!best || !PushMachine(L, best)) { L_.pushnil(L); return 1; }
    L_.pushnumber(L, std::sqrt(bestD));
    return 2;
}


// ---- terrain edits: the ground is a grid of 32-byte cells (4 layers: material ids as bytes at +0x0C, thicknesses
// as floats at +0x10; the height is their sum). GetCell gives a cell's current record (an edit's, else the base
// array's), SetCell queues a new record the way the game's own edits do (it marks the tile for the mesh, physics
// and the other players). The grid's place in the site comes from the ground-height code the machines carry.
// The grid's fields sit g_gridShift further on newer games (0 up to 5c25, 0x18 on 4b79): read from GetCell's own
// "div dword ptr [rcx + width]", 0x9C on the older ones.
std::uint32_t g_getCell = 0, g_setCell = 0, g_gridOff = 0, g_gridShift = 0;
void FindTerrainEdit() {
    // push rdi, rsi, rbx; mov r9, [rcx + disp32]; mov eax, edx; mov r8d, edx; xor edx, edx; div dword ptr [rcx + width]
    static const std::uint8_t head[] = { 0x57, 0x56, 0x53, 0x4C, 0x8B, 0x89 };
    static const std::uint8_t tail[] = { 0x89, 0xD0, 0x41, 0x89, 0xD0, 0x31, 0xD2, 0xF7, 0xB1 };
    int hits = 0;
    for (std::uint32_t i = g_textLo; i + 0x20 < g_textHi; i++) {
        if (g_ib[i] != 0x57 || memcmp(g_ib + i, head, sizeof head) || memcmp(g_ib + i + 10, tail, sizeof tail)) continue;
        std::uint32_t w; memcpy(&w, g_ib + i + 19, 4);
        if (w < 0x9C || w > 0x19C) continue;
        hits++; g_getCell = i; g_gridShift = w - 0x9C;
    }
    if (hits != 1) g_getCell = 0;
    g_setCell = FuncUsing("ground: edit budget exceeded, dropping edit", 0x80);
    Log("luau: terrain edits: get cell +0x%X, set cell +0x%X, grid fields +0x%X%s", g_getCell, g_setCell, g_gridShift,
        g_getCell && g_setCell ? "" : ": NOT found, terrain.dig/fill/flatten are off");
}
// the grid's offset in the site, read once from the height code (the invoker jumps to it; it takes the grid
// with lea r10, [rcx + disp32])
bool Grid(std::uintptr_t* grid) {
    if (!g_getCell || !g_setCell || !g_site) return false;
    if (!g_gridOff) {
        std::uintptr_t m = GroundCarrier();
        if (!m) return false;
        __try {
            std::uintptr_t inv = *(std::uintptr_t*)(m + g_tf.hCall) - Base();
            for (std::uint32_t i = (std::uint32_t)inv; i < inv + 0x20; i++) {
                if (g_ib[i] != 0xE9) continue;
                std::int32_t d; memcpy(&d, g_ib + i + 1, 4);
                std::uint32_t t = i + 5 + d;
                for (std::uint32_t j = t; j < t + 0x200; j++)
                    if (g_ib[j] == 0x4C && g_ib[j + 1] == 0x8D && g_ib[j + 2] == 0x91) { memcpy(&g_gridOff, g_ib + j + 3, 4); break; }
                break;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
        Log("luau: terrain edits: the grid at site+0x%X", g_gridOff);
        if (!g_gridOff) return false;
    }
    *grid = g_site + g_gridOff;
    return true;
}
struct GridInfo { std::uint32_t w, h; float cell; std::int32_t ox, oz; };
bool ReadGrid(std::uintptr_t g, GridInfo* gi) {
    g += g_gridShift;
    __try {
        gi->w = *(std::uint32_t*)(g + 0x9C); gi->h = *(std::uint32_t*)(g + 0xA0); gi->cell = *(float*)(g + 0xAC);
        gi->ox = *(std::int32_t*)(g + 0xBC); gi->oz = *(std::int32_t*)(g + 0xC0);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    return gi->w && gi->h && gi->w <= 16384 && gi->h <= 16384 && gi->cell > 0.01f && gi->cell < 100.0f;
}
// change every cell within `radius` of (x, z): fn(height now, cell centre distance) -> new height; the top layer
// takes the difference (a dig eats down through the layers). Returns the cubic metres added (negative: removed)
enum class Shape { Dig, Fill, Flatten };
struct HeldEdit { double x, z, r, a; Shape shape; int mat; };
std::vector<HeldEdit> g_held;
ULONGLONG g_siteAt = 0;                                    // when this site started (its load overwrites early edits)
double EditNow(double x, double z, double radius, double amount, Shape shape, int material);
double EditGround(double x, double z, double radius, double amount, Shape shape, int material) {
    if (GetTickCount64() - g_siteAt < 3000) {             // still loading: held, applied 3 s in (SetSite)
        if (g_held.size() < 256) g_held.push_back({ x, z, radius, amount, shape, material });
        return 0;
    }
    return EditNow(x, z, radius, amount, shape, material);
}
void ApplyHeldEdits() {
    if (g_held.empty() || GetTickCount64() - g_siteAt < 3000) return;
    auto todo = std::move(g_held); g_held.clear();
    for (auto& e : todo) EditNow(e.x, e.z, e.r, e.a, e.shape, e.mat);
    Log("luau: terrain: %zu edit(s) made while the site loaded, applied now", todo.size());
}
double EditNow(double x, double z, double radius, double amount, Shape shape, int material) {
    std::uintptr_t g; GridInfo gi;
    if (!Grid(&g) || !ReadGrid(g, &gi)) return 0;
    if (radius > 12) radius = 12;
    using GetFn = std::uint8_t* (*)(std::uintptr_t, std::uint32_t);
    using SetFn = void (*)(std::uintptr_t, std::uint32_t, const void*);
    auto get = (GetFn)(Base() + g_getCell); auto set = (SetFn)(Base() + g_setCell);
    int r = (int)std::ceil(radius / gi.cell);
    int cx = (int)std::floor(x / gi.cell) - gi.ox, cz = (int)std::floor(z / gi.cell) - gi.oz;
    double area = (double)gi.cell * gi.cell, total = 0;
    for (int dz = -r; dz <= r; dz++) for (int dx = -r; dx <= r; dx++) {
        int ix = cx + dx, iz = cz + dz;
        if (ix < 0 || iz < 0 || ix >= (int)gi.w || iz >= (int)gi.h) continue;
        double px = (ix + gi.ox + 0.5) * gi.cell - x, pz = (iz + gi.oz + 0.5) * gi.cell - z, dist = std::sqrt(px * px + pz * pz);
        if (dist > radius) continue;
        double edge = radius > gi.cell ? (std::min)(1.0, (radius - dist) / (std::max)(gi.cell * 2.0, radius * 0.35)) : 1.0;
        std::uint32_t idx = (std::uint32_t)iz * gi.w + (std::uint32_t)ix;
        std::uint8_t c[32];
        __try { std::uint8_t* p = get(g, idx); if (!p) continue; memcpy(c, p, 32); } __except (EXCEPTION_EXECUTE_HANDLER) { return total; }
        float* th = (float*)(c + 0x10);
        double now = th[0] + th[1] + th[2] + th[3], want = now;
        if (shape == Shape::Dig) want = now - amount * edge;
        else if (shape == Shape::Fill) want = now + amount * edge;
        else want = now + (amount - now) * edge;
        if (want < 0) want = 0;
        double diff = want - now;
        if (std::fabs(diff) < 1e-4) continue;
        if (diff > 0) {                                   // onto the top layer (or a new one of `material`)
            int top = 3; while (top > 0 && th[top] <= 0) top--;
            if (material >= 0 && material < 256 && c[0x0C + top] != material && th[top] > 0 && top < 3) { top++; c[0x0C + top] = (std::uint8_t)material; }
            else if (material >= 0 && material < 256 && th[top] <= 0) c[0x0C + top] = (std::uint8_t)material;
            th[top] += (float)diff;
        } else {                                          // off the top, down through the layers
            double left = -diff;
            for (int l = 3; l >= 0 && left > 0; l--) { double take = (std::min<double>)(th[l], left); th[l] -= (float)take; left -= take; }
        }
        __try { set(g, idx, c); } __except (EXCEPTION_EXECUTE_HANDLER) { return total; }
        total += diff * area;
    }
    return total;
}
// terrain.dig(x, z, radius, depth) / terrain.fill(x, z, radius, height [, material id]) /
// terrain.flatten(x, z, radius, ground height): cubic metres moved (dig: removed, as a positive number)
int TerrainDig(void* L) {
    if (GuestRefused("terrain.dig")) { L_.pushnumber(L, 0); return 1; }
    double v = EditGround(L_.checknumber(L, 1), L_.checknumber(L, 2), L_.checknumber(L, 3), L_.checknumber(L, 4), Shape::Dig, -1);
    L_.pushnumber(L, -v); return 1;
}
int TerrainFill(void* L) {
    if (GuestRefused("terrain.fill")) { L_.pushnumber(L, 0); return 1; }
    int mat = L_.type(L, 5) == 3 ? (int)L_.checknumber(L, 5) : -1;
    L_.pushnumber(L, EditGround(L_.checknumber(L, 1), L_.checknumber(L, 2), L_.checknumber(L, 3), L_.checknumber(L, 4), Shape::Fill, mat));
    return 1;
}
int TerrainFlatten(void* L) {
    if (GuestRefused("terrain.flatten")) { L_.pushnumber(L, 0); return 1; }
    L_.pushnumber(L, EditGround(L_.checknumber(L, 1), L_.checknumber(L, 2), L_.checknumber(L, 3), L_.checknumber(L, 4), Shape::Flatten, -1));
    return 1;
}
// terrain.height(x, z) -> metres, or nil
int TerrainHeight(void* L) {
    double x = L_.checknumber(L, 1), z = L_.checknumber(L, 2), h = 0;
    if (!GroundHeight(x, z, &h)) { L_.pushnil(L); return 1; }
    L_.pushnumber(L, h);
    return 1;
}
// terrain.material(x, y, z) -> name, id (nil when the point is in no material)
int TerrainMaterial(void* L) {
    double x = L_.checknumber(L, 1), y = L_.checknumber(L, 2), z = L_.checknumber(L, 3);
    int id = -1; char name[64];
    if (!GroundMaterial(x, y, z, &id, name, sizeof name) || id == -1) { L_.pushnil(L); return 1; }
    L_.pushstring(L, name);
    L_.pushinteger(L, id);
    return 2;
}

// ---- 2.4.0: loader.gauge, the store table, world.events

// loader.gauge(id, label, value, min, max [, seconds]): a bar on screen (right side, the paper look), kept for
// `seconds` (1 by default, so a script that sets it every tick keeps it up); loader.gauge(id, nil) takes it off
struct GaugeLine { std::string id, label; double v, lo, hi; ULONGLONG until; };
std::vector<GaugeLine> g_gauges;
int LoaderGauge(void* L) {
    const char* id = L_.checklstring(L, 1, nullptr);
    bool off = L_.type(L, 2) == 0;
    GaugeLine g{ id, "", 0, 0, 1, 0 };
    if (!off) {
        g.label = std::string(L_.tolstring(L, 2, nullptr)).substr(0, 60);
        g.v = L_.checknumber(L, 3);
        g.lo = L_.type(L, 4) == 3 ? L_.checknumber(L, 4) : 0;
        g.hi = L_.type(L, 5) == 3 ? L_.checknumber(L, 5) : 1;
        double secs = L_.type(L, 6) == 3 ? L_.checknumber(L, 6) : 1.0;
        if (secs < 0.05) secs = 0.05; if (secs > 600) secs = 600;
        g.until = GetTickCount64() + (ULONGLONG)(secs * 1000);
    }
    AcquireSRWLockExclusive(&g_showLock);
    auto it = g_gauges.begin();
    while (it != g_gauges.end() && it->id != id) ++it;
    if (off) { if (it != g_gauges.end()) g_gauges.erase(it); }
    else if (it != g_gauges.end()) *it = g;
    else if (g_gauges.size() < 12) g_gauges.push_back(g);
    ReleaseSRWLockExclusive(&g_showLock);
    return 0;
}

// store.get(mod, key) / store.set(mod, key, value) / store.keys(mod) / store.clear(mod): values a mod keeps
// between game starts (text, numbers, true/false), in mods\.data\<mod>.txt, one "key=type:value" a line.
// Written at most once a second, and when the game leaves a site.
struct StoreVal { char t; std::string s; double n; };
struct StoreMod { std::map<std::string, StoreVal> v; bool loaded = false, dirty = false; };
std::map<std::string, StoreMod> g_store;
std::mutex g_storeLock;
ULONGLONG g_storeAt = 0;
std::wstring StorePath(const std::string& mod) {
    wchar_t w[MAX_PATH]; GetModuleFileNameW(nullptr, w, MAX_PATH);
    std::wstring p(w); p = p.substr(0, p.find_last_of(L"\\/") + 1) + L"mods\\.data";
    CreateDirectoryW(p.c_str(), nullptr);
    return p + L"\\" + std::wstring(mod.begin(), mod.end()) + L".txt";
}
bool StoreName(const char* m) {
    if (!m || !*m || strlen(m) > 64) return false;
    for (const char* c = m; *c; c++) if (!isalnum((unsigned char)*c) && *c != '_' && *c != '-') return false;
    return true;
}
StoreMod& StoreGet(const std::string& mod) {
    StoreMod& s = g_store[mod];
    if (s.loaded) return s;
    s.loaded = true;
    FILE* f = _wfopen(StorePath(mod).c_str(), L"rb");
    if (!f) return s;
    char line[4200];
    while (fgets(line, sizeof line, f)) {
        size_t n = strlen(line); while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
        char* eq = strchr(line, '='); if (!eq || eq[1] == 0 || eq[2] != ':') continue;
        *eq = 0; StoreVal v{ eq[1], "", 0 };
        const char* val = eq + 3;
        if (v.t == 'n') v.n = atof(val); else if (v.t == 'b') v.n = val[0] == '1'; else if (v.t == 's') {
            for (const char* c = val; *c; c++) {             // \n and \\ kept escaped in the file
                if (*c == '\\' && c[1] == 'n') { v.s += '\n'; c++; } else if (*c == '\\' && c[1] == '\\') { v.s += '\\'; c++; } else v.s += *c;
            }
        } else continue;
        s.v[line] = v;
    }
    fclose(f);
    return s;
}
void StoreFlush(bool now) {
    std::lock_guard<std::mutex> lk(g_storeLock);
    ULONGLONG t = GetTickCount64();
    if (!now && t - g_storeAt < 1000) return;
    g_storeAt = t;
    for (auto& [mod, s] : g_store) {
        if (!s.dirty) continue;
        std::wstring p = StorePath(mod), tmp = p + L".tmp";
        FILE* f = _wfopen(tmp.c_str(), L"wb");
        if (!f) { Log("store: %s: could not write %ls", mod.c_str(), p.c_str()); continue; }
        for (auto& [k, v] : s.v) {
            if (v.t == 'n') fprintf(f, "%s=n:%.17g\n", k.c_str(), v.n);
            else if (v.t == 'b') fprintf(f, "%s=b:%d\n", k.c_str(), v.n != 0);
            else {
                std::string e; for (char c : v.s) { if (c == '\n') e += "\\n"; else if (c == '\\') e += "\\\\"; else if (c != '\r') e += c; }
                fprintf(f, "%s=s:%s\n", k.c_str(), e.c_str());
            }
        }
        bool ok = !ferror(f);
        if (!fclose(f) && ok && MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING)) s.dirty = false;
        else Log("store: save failed for %s, will retry", mod.c_str());
    }
}
struct StoreAtExit { ~StoreAtExit() { __try { StoreFlush(true); } __except (EXCEPTION_EXECUTE_HANDLER) {} } } g_storeAtExit;
const char* StoreMod_(void* L) {
    const char* m = L_.checklstring(L, 1, nullptr);
    if (!StoreName(m)) L_.error(L, "store: the mod name is letters, digits, _ and - (64 at most)");
    return m;
}
int StoreGetL(void* L) {
    const char* m = StoreMod_(L); const char* k = L_.checklstring(L, 2, nullptr);
    std::lock_guard<std::mutex> lk(g_storeLock);
    auto& s = StoreGet(m); auto it = s.v.find(k);
    if (it == s.v.end()) { L_.pushnil(L); return 1; }
    if (it->second.t == 'n') L_.pushnumber(L, it->second.n);
    else if (it->second.t == 'b') L_.pushboolean(L, it->second.n != 0);
    else L_.pushlstring(L, it->second.s.data(), it->second.s.size());
    return 1;
}
int StoreSetL(void* L) {
    const char* m = StoreMod_(L); size_t kl = 0; const char* k = L_.checklstring(L, 2, &kl);
    if (!kl || kl > 128 || strpbrk(k, "=\r\n")) L_.error(L, "store.set: a key is 1 to 128 characters without = or line breaks");
    int t = L_.type(L, 3);
    StoreVal v{ 0, "", 0 };
    if (t == 3) { v.t = 'n'; v.n = L_.checknumber(L, 3); }
    else if (t == 1) { v.t = 'b'; v.n = L_.toboolean(L, 3); }
    else if (t == 5) { size_t n = 0; const char* s = L_.checklstring(L, 3, &n); if (n > 4000) L_.error(L, "store.set: text is 4000 characters at most"); v.t = 's'; v.s.assign(s, n); }
    else if (t != 0) L_.error(L, "store.set: a value is text, a number, true/false or nil");
    std::lock_guard<std::mutex> lk(g_storeLock);
    auto& s = StoreGet(m);
    if (!v.t) s.v.erase(k);
    else { if (s.v.size() >= 1000 && !s.v.count(k)) L_.error(L, "store.set: 1000 keys a mod at most"); s.v[k] = v; }
    s.dirty = true;
    return 0;
}
int StoreKeysL(void* L) {
    const char* m = StoreMod_(L);
    std::lock_guard<std::mutex> lk(g_storeLock);
    auto& s = StoreGet(m);
    L_.createtable(L, (int)s.v.size(), 0);
    int i = 0;
    for (auto& kv : s.v) { L_.pushinteger(L, ++i); L_.pushstring(L, kv.first.c_str()); L_.rawset(L, -3); }
    return 1;
}
int StoreClearL(void* L) {
    const char* m = StoreMod_(L);
    std::lock_guard<std::mutex> lk(g_storeLock);
    auto& s = StoreGet(m); s.v.clear(); s.dirty = true;
    return 0;
}

// world.events([since]) -> list, cursor: what happened on the site since `since` (a cursor an earlier call gave;
// nothing: only the cursor, to start from now). Each event: { n = number, kind = "added" | "removed" |
// "boarded" | "left" | "site", name = machine name (site: "entered" / "left") , tick = site tick }.
// The loader looks once a tick; the last 256 events are kept.
struct Ev { std::int64_t n; const char* kind; std::string name; std::int32_t tick; };
std::vector<Ev> g_events;
std::int64_t g_evN = 0;
SRWLOCK g_evLock = SRWLOCK_INIT;
std::vector<std::string> g_evMachines;
std::string g_evInside;
// Only retain history once a consumer has asked for an event cursor.
std::atomic<bool> g_watchEvents{false};
void EvAdd(const char* kind, const std::string& name, std::int32_t tick) {
    AcquireSRWLockExclusive(&g_evLock);
    g_events.push_back({ ++g_evN, kind, name, tick });
    if (g_events.size() > 256) g_events.erase(g_events.begin(), g_events.begin() + (g_events.size() - 256));
    ReleaseSRWLockExclusive(&g_evLock);
}
void EvPoll(std::uintptr_t site, bool newSite) {
    std::int32_t tick = 0; ReadSite(g_sf.tick, &tick, 4);
    if (newSite) {
        g_evMachines.clear(); g_evInside.clear();
        static bool inSite = false;                          // the site object can change once while loading
        if (inSite != (site != 0)) EvAdd("site", site ? "entered" : "left", tick);
        inSite = site != 0;
        if (!site) return;
    }
    if (!site || !g_api) return;
    std::vector<std::string> now;
    char nm[128];
    for (int i = 0, n = ml::MachineCount(site); i < n; i++) {
        std::uintptr_t m = ml::Machine(site, i);
        if (m && g_api->MachineName(m, nm, sizeof nm)) now.push_back(nm);
    }
    std::sort(now.begin(), now.end());
    if (!newSite) {
        std::vector<std::string> a, r;
        std::set_difference(now.begin(), now.end(), g_evMachines.begin(), g_evMachines.end(), std::back_inserter(a));
        std::set_difference(g_evMachines.begin(), g_evMachines.end(), now.begin(), now.end(), std::back_inserter(r));
        for (auto& x : a) EvAdd("added", x, tick);
        for (auto& x : r) EvAdd("removed", x, tick);
    }
    g_evMachines.swap(now);
    std::uintptr_t c = g_api->Controlled(site);
    std::string in = c && g_api->MachineName(c, nm, sizeof nm) ? nm : "";
    if (!strncmp(in.c_str(), "walker", 6)) in.clear();      // on foot: the player's own walker is not a machine
    if (in != g_evInside) {
        if (!g_evInside.empty()) EvAdd("left", g_evInside, tick);
        if (!in.empty()) EvAdd("boarded", in, tick);
        g_evInside = in;
    }
}
int WorldEvents(void* L) {
    g_watchEvents.store(true, std::memory_order_relaxed);
    bool from = L_.type(L, 1) == 3;
    std::int64_t since = from ? (std::int64_t)L_.checknumber(L, 1) : 0;
    AcquireSRWLockShared(&g_evLock);
    std::int64_t cur = g_evN;
    std::vector<Ev> out;
    if (from) for (auto& e : g_events) if (e.n > since) out.push_back(e);
    ReleaseSRWLockShared(&g_evLock);
    L_.createtable(L, (int)out.size(), 0);
    int i = 0;
    for (auto& e : out) {
        L_.pushinteger(L, ++i);
        L_.createtable(L, 0, 4);
        L_.pushnumber(L, (double)e.n); L_.setfield(L, -2, "n");
        L_.pushstring(L, e.kind); L_.setfield(L, -2, "kind");
        L_.pushstring(L, e.name.c_str()); L_.setfield(L, -2, "name");
        L_.pushinteger(L, e.tick); L_.setfield(L, -2, "tick");
        L_.rawset(L, -3);
    }
    L_.pushnumber(L, (double)cur);
    return 2;
}

void SetFn(void* L, const char* lib, const char* name, int (*fn)(void*)) {
    L_.pushcclosurek(L, fn, name, 0, nullptr);
    L_.setfield(L, -2, name);
    (void)lib;
}

// what the game's own scripts already have: a code mod may not replace these
bool Reserved(const char* lib) {
    static const char* k[] = { "machine", "math", "string", "table", "coroutine", "utf8", "bit32", "buffer",
                               "vector", "os", "debug", "_G", "print", "require", nullptr };
    for (int i = 0; k[i]; i++) if (!strcmp(lib, k[i])) return true;
    return false;
}

// put the libraries into a script's state; _G is still writable here
void Install(void* L) {
    std::vector<Fn> fns;
    { std::lock_guard<std::mutex> lk(g_fnLock); fns = g_fns; }
    int top = L_.gettop(L);
    L_.createtable(L, 0, 16);
    L_.pushstring(L, g_api ? g_api->loader_version : ""); L_.setfield(L, -2, "version");
    L_.pushstring(L, g_api && g_api->version >= 3 ? g_api->game_id : ""); L_.setfield(L, -2, "game_id");
    L_.pushstring(L, g_api && g_api->version >= 3 ? g_api->game_version : ""); L_.setfield(L, -2, "game_version");
    SetFn(L, "loader", "log", &LibLog);
    SetFn(L, "loader", "toast", &LibToast);
    SetFn(L, "loader", "player_pos", &LibPlayerPos);
    SetFn(L, "loader", "controlled", &LibControlled);
    SetFn(L, "loader", "spawn", &LoaderSpawn);
    SetFn(L, "loader", "key_held", &LoaderKeyHeld);
    SetFn(L, "loader", "key_pressed", &LoaderKeyPressed);
    SetFn(L, "loader", "show", &LoaderShow);
    SetFn(L, "loader", "marker", &LoaderMarker);
    SetFn(L, "loader", "session", &LibSession);
    SetFn(L, "loader", "is_host", &LibIsHost);
    SetFn(L, "loader", "simulator", &LibSimulator);
    SetFn(L, "loader", "simulated_here", &LibSimulatedHere);
    SetFn(L, "loader", "gauge", &LoaderGauge);
    for (auto& f : fns) if (f.lib == "loader") SetFn(L, "loader", f.name.c_str(), f.fn);
    L_.setfield(L, ML_LUA_GLOBALSINDEX, "loader");
    L_.createtable(L, 0, 8);
    SetFn(L, "world", "tick", &WorldTick);
    SetFn(L, "world", "weather", &WorldWeather);
    SetFn(L, "world", "machines", &WorldMachines);
    SetFn(L, "world", "find", &WorldFind);
    SetFn(L, "world", "nearest", &WorldNearest);
    for (auto& f : fns) if (f.lib == "world") SetFn(L, "world", f.name.c_str(), f.fn);
    SetFn(L, "world", "info", &WorldInfo);
    SetFn(L, "world", "set_weather", &WorldSetWeather);
    SetFn(L, "world", "move", &WorldMove);
    SetFn(L, "world", "money", &WorldMoney);
    SetFn(L, "world", "add_money", &WorldAddMoney);
    SetFn(L, "world", "remove", &WorldRemove);
    SetFn(L, "world", "jobs", &WorldJobs);
    SetFn(L, "world", "complete_job", &WorldCompleteJob);
    SetFn(L, "world", "events", &WorldEvents);
    L_.setfield(L, ML_LUA_GLOBALSINDEX, "world");
    L_.createtable(L, 0, 4);
    SetFn(L, "terrain", "height", &TerrainHeight);
    SetFn(L, "terrain", "material", &TerrainMaterial);
    SetFn(L, "terrain", "dig", &TerrainDig);
    SetFn(L, "terrain", "fill", &TerrainFill);
    SetFn(L, "terrain", "flatten", &TerrainFlatten);
    for (auto& f : fns) if (f.lib == "terrain") SetFn(L, "terrain", f.name.c_str(), f.fn);
    L_.setfield(L, ML_LUA_GLOBALSINDEX, "terrain");
    L_.createtable(L, 0, 4);
    SetFn(L, "store", "get", &StoreGetL);
    SetFn(L, "store", "set", &StoreSetL);
    SetFn(L, "store", "keys", &StoreKeysL);
    SetFn(L, "store", "clear", &StoreClearL);
    L_.setfield(L, ML_LUA_GLOBALSINDEX, "store");
    // code mods' own tables
    std::vector<std::string> done;
    for (auto& f : fns) {
        if (f.lib == "loader" || f.lib == "world" || f.lib == "terrain" || f.lib == "store") continue;
        bool seen = false;
        for (auto& d : done) if (d == f.lib) seen = true;
        if (seen) continue;
        done.push_back(f.lib);
        L_.createtable(L, 0, 8);
        for (auto& g : fns) if (g.lib == f.lib) SetFn(L, g.lib.c_str(), g.name.c_str(), g.fn);
        L_.setfield(L, ML_LUA_GLOBALSINDEX, f.lib.c_str());
    }
    L_.settop(L, top);
}

using SandboxFn = void (*)(void*);
SandboxFn g_sandbox = nullptr;
long g_states = 0;
void OnSandbox(void* L) {
    __try {
        Install(L);
        if (!g_states++) Log("luau: the loader's libraries are in the game's scripts (loader + %d from code mods)", (int)g_fns.size());
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Log("luau: fault 0x%08X while adding the loader's libraries to a script", GetExceptionCode());
    }
    g_sandbox(L);
}

// ---- MLApi.LuauFunction
int ApiLuauFunction(const char* mod, const char* lib, const char* name, int (*fn)(void*)) {
    if (!g_ready) return 0;
    const char* m = mod ? mod : "?";
    if (!lib || !*lib || !name || !*name || !fn) { Log("%s: LuauFunction: no lib, name or function", m); return 0; }
    if (Reserved(lib) || !strcmp(lib, "store")) { Log("%s: LuauFunction %s.%s: %s is the game's own", m, lib, name, lib); return 0; }
    if (!strcmp(lib, "loader")) {
        static const char* own[] = { "log", "toast", "player_pos", "controlled", "version", "game_id", "game_version",
                                     "spawn", "key_held", "key_pressed", "show", "marker", "session", "is_host", "simulator", "simulated_here", "gauge", nullptr };
        for (int i = 0; own[i]; i++) if (!strcmp(name, own[i])) { Log("%s: LuauFunction loader.%s: the loader's own", m, name); return 0; }
    }
    if (!strcmp(lib, "world")) {
        static const char* own[] = { "tick", "weather", "machines", "find", "nearest", "info", "set_weather", "move", "money", "add_money", "remove", "jobs", "complete_job", "events", nullptr };
        for (int i = 0; own[i]; i++) if (!strcmp(name, own[i])) { Log("%s: LuauFunction world.%s: the loader's own", m, name); return 0; }
    }
    std::lock_guard<std::mutex> lk(g_fnLock);
    for (auto& f : g_fns) if (f.lib == lib && f.name == name) {
        Log("%s: LuauFunction %s.%s: %s added it already", m, lib, name, f.mod.c_str()); return 0;
    }
    g_fns.push_back({ m, lib, name, fn });
    Log("%s: Luau function %s.%s added", m, lib, name);
    return 1;
}
}  // namespace

const MLLuau* Api() { return g_ready ? &g_lua : nullptr; }
int LuauFunction(const char* mod, const char* lib, const char* name, int (*fn)(void*)) { return ApiLuauFunction(mod, lib, name, fn); }
int Forget(void* module) {
    std::lock_guard<std::mutex> lk(g_fnLock);
    int n = 0;
    for (size_t i = 0; i < g_fns.size();) {
        HMODULE o = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)g_fns[i].fn, &o);
        if (o == (HMODULE)module) { g_fns.erase(g_fns.begin() + i); n++; } else i++;
    }
    return n;
}
int Session(int* player) { int p = PlayerNo(); if (player) *player = p; return Online() ? 1 : 0; }
}  // namespace luau

namespace net {
using luau::g_ss;
static bool At(std::uintptr_t a, void* out, std::size_t n) {
    if (!a) return false;
    __try { memcpy(out, (const void*)a, n); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool Found() { return g_ss.online != 0; }
bool Online(std::uintptr_t s) { std::uint8_t b = 0; return s && g_ss.online && At(s + g_ss.online, &b, 1) && b; }
int Player(std::uintptr_t s) { std::int32_t p = 0; return Online(s) && At(s + g_ss.player, &p, 4) ? p : 0; }
bool IsHost(std::uintptr_t s) { return !Online(s) || Player(s) == 0; }
int Simulator(std::uintptr_t s, std::uint64_t i) {
    if (!Online(s)) return 0;
    std::uintptr_t v[2] = {}; std::int32_t who = -1;
    if (!g_ss.owners || !At(s + g_ss.owners, v, sizeof v) || v[1] < v[0] || i >= (v[1] - v[0]) / 4) return -1;
    return At(v[0] + i * 4, &who, 4) ? who : -1;
}
bool SimulatedHere(std::uintptr_t s, std::uint64_t i) { return !Online(s) || Simulator(s, i) == Player(s); }
int SimulatorOfMachine(std::uintptr_t s, std::uintptr_t m) {
    for (int i = 0, n = s && m ? ml::MachineCount(s) : 0; i < n; i++)
        if (ml::Machine(s, i) == m) return Simulator(s, (std::uint64_t)i);
    return -2;
}
std::uint32_t SpawnBesideRva() { return g_ss.spawnBeside; }
}  // namespace net

namespace luau {
void SetSite(std::uintptr_t site) {
    bool changed = site != g_site;
    if (!g_ready) { g_site = site; return; }
    if (changed) { g_wh = {}; g_held.clear(); g_siteAt = GetTickCount64(); }
    g_site = site;
    if (g_watchEvents.load(std::memory_order_relaxed)) {
        __try { EvPoll(site, changed); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    StoreFlush(changed); ApplyWeather(); if (site) ApplyHeldEdits();
}
int Shows(char (*out)[208], int max) {
    ULONGLONG now = GetTickCount64(); int n = 0;
    AcquireSRWLockExclusive(&g_showLock);
    for (auto it = g_shows.begin(); it != g_shows.end();) {
        if (it->until <= now) { it = g_shows.erase(it); continue; }
        if (n < max) snprintf(out[n++], 208, "%s", it->text.c_str());
        ++it;
    }
    ReleaseSRWLockExclusive(&g_showLock);
    return n;
}
int Gauges(GaugeOut* out, int max) {
    ULONGLONG now = GetTickCount64(); int n = 0;
    AcquireSRWLockExclusive(&g_showLock);
    for (auto it = g_gauges.begin(); it != g_gauges.end();) {
        if (it->until <= now) { it = g_gauges.erase(it); continue; }
        if (n < max) {
            double span = it->hi - it->lo, f = span != 0 ? (it->v - it->lo) / span : 0;
            out[n].frac = (float)(f < 0 ? 0 : f > 1 ? 1 : f);
            snprintf(out[n].label, sizeof out[n].label, "%s", it->label.c_str());
            snprintf(out[n].value, sizeof out[n].value, fabs(it->v) < 1e7 && it->v == floor(it->v) ? "%.0f" : "%.6g", it->v);
            n++;
        }
        ++it;
    }
    ReleaseSRWLockExclusive(&g_showLock);
    return n;
}
void Flush() { StoreFlush(true); }
int Markers(MarkerOut* out, int max, float w, float h) {
    ULONGLONG now = GetTickCount64(); int n = 0;
    AcquireSRWLockExclusive(&g_showLock);
    for (auto it = g_marks.begin(); it != g_marks.end();) { if (it->until <= now) it = g_marks.erase(it); else ++it; }
    bool any = !g_marks.empty();
    ReleaseSRWLockExclusive(&g_showLock);
    if (!any || !g_site || !CamFind(g_site)) return 0;
    double e[3]; float f[3], fov;
    __try { std::uintptr_t c = g_site + g_camOff; memcpy(e, (void*)c, 24); memcpy(f, (void*)(c + 0x20), 12); fov = *(float*)(c - 0x64); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    // right = forward x up, up = right x forward
    double rx = -f[2], rz = f[0], rl = sqrt(rx * rx + rz * rz); if (rl < 1e-6) return 0; rx /= rl; rz /= rl;
    double ux = -f[1] * rz, uy = f[2] * rx - f[0] * rz, uz = f[1] * rx;
    double t = tan(fov * 0.5 * 3.14159265358979 / 180.0), aspect = w / (h > 1 ? h : 1);
    AcquireSRWLockExclusive(&g_showLock);
    for (auto& m : g_marks) {
        if (n >= max) break;
        double dx = m.x - e[0], dy = m.y - e[1], dz = m.z - e[2];
        double z = dx * f[0] + dy * f[1] + dz * f[2];
        if (z < 0.3) continue;
        double sx = (dx * rx + dz * rz) / z / t / aspect, sy = (dx * ux + dy * uy + dz * uz) / z / t;
        if (fabs(sx) > 1.2 || fabs(sy) > 1.2) continue;
        out[n].x = (float)((sx + 1) * 0.5 * w); out[n].y = (float)((1 - sy) * 0.5 * h);
        out[n].dist = (float)sqrt(dx * dx + dy * dy + dz * dz);
        snprintf(out[n].text, sizeof out[n].text, "%s", m.text.c_str());
        n++;
    }
    ReleaseSRWLockExclusive(&g_showLock);
    return n;
}
int CompleteNow(std::uintptr_t site, const char* name) {
    int i = JobIndex(name);
    if (!g_claimFn || !site || i < 0) return -1;
    struct Claim { std::uint32_t task; std::uint8_t done, pad[3]; float amount; } c = { (std::uint32_t)i, 1, {}, 0 };
    struct { Claim* b; Claim* e; Claim* cap; } v = { &c, &c + 1, &c + 1 };
    __try { ((void (*)(std::uintptr_t, int, void*))(Base() + g_claimFn))(site, 0, &v); }
    __except (EXCEPTION_EXECUTE_HANDLER) { Log("luau: world.complete_job(\"%s\"): failed", name); return -1; }
    // a kind the game measures from the ground refuses a claim: its done record (tick, done) written as the claim
    // step writes it, when still empty
    std::uintptr_t rb = 0, re = 0; std::int32_t tick = 0;
    if (g_doneRecs && ReadSite(g_doneRecs, &rb, 8) && ReadSite(g_doneRecs + 8, &re, 8) && (re - rb) / 0x14 > (std::uintptr_t)i && ReadSite(g_sf.tick, &tick, 4)) {
        __try {
            std::uintptr_t r = rb + (std::uintptr_t)i * 0x14;
            if (*(std::int32_t*)r < 0) { *(std::int32_t*)r = tick; *(std::uint8_t*)(r + 4) = 1; *(std::uint64_t*)(r + 8) = 0; }
            Log("luau: world.complete_job(\"%s\"): task %d done at tick %d", name, i, *(std::int32_t*)r);
        } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
    }
    return 1;
}
int RemoveNow(std::uintptr_t site, const char* name) {
    if (!g_removeFn || !site) return -1;
    int n = ml::MachineCount(site);
    for (int i = 0; i < n; i++) {
        std::uintptr_t m = ml::Machine(site, i);
        char nm[64];
        if (!m || !g_api->MachineName(m, nm, sizeof nm) || strcmp(nm, name)) continue;
        __try { ((void (*)(std::uintptr_t, std::uint64_t))(Base() + g_removeFn))(site, (std::uint64_t)i); }
        __except (EXCEPTION_EXECUTE_HANDLER) { Log("luau: world.remove(\"%s\"): failed", name); return -1; }
        bool gone = FindByName(name) == 0;
        Log("luau: world.remove(\"%s\"): %s", name, gone ? "removed" : "the game kept it");
        return gone ? 1 : 0;
    }
    return 0;
}
bool TakeSpawn(char* item, int n, bool* station, float* move) {
    if (!g_spawnCsInit) return false;
    EnterCriticalSection(&g_spawnCs);
    bool any = !g_spawns.empty();
    if (any) {
        auto& f = g_spawns.front();
        snprintf(item, (size_t)n, "%s", f.item.c_str()); *station = f.station;
        move[0] = (float)f.move; move[1] = f.x; move[2] = f.z; move[3] = f.yaw;
        g_spawns.erase(g_spawns.begin());
    }
    LeaveCriticalSection(&g_spawnCs);
    return any;
}

void InitSession(std::uint8_t* game, void (*log)(const char*, ...), const MLApi* api) {
    if (log) Log = log;
    g_ib = game; g_api = api;
    Sections();
    FindSession();
}

bool Init(std::uint8_t* game, void (*log)(const char*, ...), const MLApi* api) {
    auto mathR = FindReg("abs", "acos");
    auto baseR = FindReg("assert", "error");
    auto strR = FindReg("byte", "char");
    if (!strR) strR = FindReg("len", "lower");
    auto tabR = FindReg("concat", "foreach");
    auto bufR = FindReg("create", "fromstring");
    auto vecR = FindReg("create", "magnitude");
    if (!mathR || !baseR || !tabR || !bufR || !vecR) {
        Log("luau: the game's Luau libraries were not found (math %d base %d table %d buffer %d vector %d): no Luau for mods",
            !!mathR, !!baseR, !!tabR, !!bufR, !!vecR);
        return false;
    }
    std::uint32_t abs_ = RegFn(mathR, "abs"), type_ = RegFn(baseR, "type"), tostr = RegFn(baseR, "tostring"),
        rawget_ = RegFn(baseR, "rawget"), rawset_ = RegFn(baseR, "rawset"), assert_ = RegFn(baseR, "assert"),
        tcreate = RegFn(tabR, "create"), frozen = RegFn(tabR, "isfrozen"), foreach_ = RegFn(tabR, "foreach"),
        btostr = RegFn(bufR, "tostring"), vcreate = RegFn(vecR, "create"), blen = RegFn(bufR, "len");
    std::uint32_t
        checknumber = CallN(abs_, 1), pushnumber = CallN(abs_, 2),
        checkany = CallN(type_, 1), type = CallN(type_, 2), typename_ = CallN(type_, 3), pushstring = CallN(type_, 4),
        tolstring = CallN(tostr, 2),
        checktype = CallN(rawget_, 1), settop = CallN(rawget_, 3), rawget = CallN(rawget_, 4),
        rawset = CallN(rawset_, 5),
        toboolean = CallN(assert_, 2), error = CallN(assert_, 4),
        checkinteger = CallN(tcreate, 1), createtable = CallN(tcreate, 3),
        pushboolean = CallN(frozen, 3),
        pushvalue = CallN(foreach_, 4), pushnil = CallN(foreach_, 3),
        pushlstring = CallN(btostr, 2),
        pushvector = CallN(vcreate, 4);
    (void)blen;
    // cross-checks: the same function seen from a second library function
    bool ok = checknumber == CallN(vcreate, 2) && checktype == CallN(frozen, 1) && type == CallN(tcreate, 2) &&
         checkany == CallN(rawget_, 2) && settop == CallN(rawset_, 4) && pushvalue == CallN(foreach_, 5);

    // the game's script set-up and its luaL_sandbox call
    std::uint32_t setup = FuncUsing("dig.handles", 0x200);
    auto calls = Calls(setup);
    std::uint32_t pushcclosurek = calls.size() > 5 ? calls[0].second : 0;
    std::uint32_t setfield = 0, getfield = 0, sandboxSite = 0, sandbox = 0;
    // in the set-up: pushcclosurek, pushstring, call (each library), then pushnil + setfield (os, io, ...), then
    // getfield ("table")
    for (std::size_t i = 0; i + 1 < calls.size(); i++)
        if (calls[i].second == pushnil && !setfield) setfield = calls[i + 1].second;
    for (std::size_t i = 4; i < calls.size(); i++) {
        std::uint32_t t = calls[i].second;
        if (setfield && !getfield && t != setfield && t != pushnil && t != pushcclosurek && t != pushstring &&
            t != settop && calls[i - 1].second == setfield) getfield = t;
    }
    // the set-up ends: luaL_sandbox(L); luaL_sandboxthread(lua_newthread(L)). luaL_sandbox starts with lua_pushnil.
    if (calls.size() >= 3 && CallN(calls[calls.size() - 3].second, 1) == pushnil) {
        sandboxSite = calls[calls.size() - 3].first; sandbox = calls[calls.size() - 3].second;
    }
    ok = ok && pushcclosurek && setfield && getfield && sandbox && calls.size() > 1 && calls[1].second == pushstring;
    Log("luau: math.abs +0x%X, set-up +0x%X, luaL_sandbox +0x%X called at +0x%X; API %s", abs_, setup, sandbox, sandboxSite,
        ok ? "found and checked" : "NOT consistent");
    Log("luau: pushnumber +0x%X checknumber +0x%X pushstring +0x%X setfield +0x%X getfield +0x%X createtable +0x%X "
        "settop +0x%X pushvalue +0x%X pushcclosurek +0x%X tolstring +0x%X pushvector +0x%X", pushnumber, checknumber,
        pushstring, setfield, getfield, createtable, settop, pushvalue, pushcclosurek, tolstring, pushvector);
    if (!ok) return false;

    g_lua.gettop = nullptr;
    // lua_gettop is tiny and inlined in most places; vector.create calls it first
    std::uint32_t gettop = CallN(vcreate, 1);
    g_lua.gettop = As<int (*)(void*)>(gettop);
    g_lua.settop = As<void (*)(void*, int)>(settop);
    g_lua.type = As<int (*)(void*, int)>(type);
    g_lua.typename_ = As<const char* (*)(void*, int)>(typename_);
    g_lua.pushvalue = As<void (*)(void*, int)>(pushvalue);
    g_lua.pushnil = As<void (*)(void*)>(pushnil);
    g_lua.pushnumber = As<void (*)(void*, double)>(pushnumber);
    g_lua.pushinteger = As<void (*)(void*, int)>(CallN(RegFn(strR, "len"), 2));
    g_lua.pushboolean = As<void (*)(void*, int)>(pushboolean);
    g_lua.pushstring = As<void (*)(void*, const char*)>(pushstring);
    g_lua.pushlstring = As<void (*)(void*, const char*, size_t)>(pushlstring);
    g_lua.pushvector = As<void (*)(void*, float, float, float)>(pushvector);
    g_lua.pushcclosurek = As<void (*)(void*, int (*)(void*), const char*, int, void*)>(pushcclosurek);
    g_lua.createtable = As<void (*)(void*, int, int)>(createtable);
    g_lua.getfield = As<void (*)(void*, int, const char*)>(getfield);
    g_lua.setfield = As<void (*)(void*, int, const char*)>(setfield);
    g_lua.rawget = As<void (*)(void*, int)>(rawget);
    g_lua.rawset = As<void (*)(void*, int)>(rawset);
    g_lua.toboolean = As<int (*)(void*, int)>(toboolean);
    g_lua.checknumber = As<double (*)(void*, int)>(checknumber);
    g_lua.checkinteger = As<int (*)(void*, int)>(checkinteger);
    g_lua.checklstring = As<const char* (*)(void*, int, size_t*)>(CallN(RegFn(strR, "len"), 1));
    g_lua.checktype = As<void (*)(void*, int, int)>(checktype);
    g_lua.checkany = As<void (*)(void*, int)>(checkany);
    g_lua.tolstring = As<const char* (*)(void*, int, size_t*)>(tolstring);
    g_lua.error = As<int (*)(void*, const char*, ...)>(error);
    for (void** p = (void**)&g_lua; p < (void**)(&g_lua + 1); p++)
        if (!*p) { Log("luau: one of the C API functions was not found (slot %d): no Luau for mods", (int)(p - (void**)&g_lua)); return false; }
    g_ready = true;
    FindSiteFields();
    FindTerrain();
    FindTerrainEdit();
    FindJobs();
    {   std::uint32_t l = LeaOfPrefix("mission: task %u, %s, done by player"), b = 0, e = 0;
        if (l && FuncOf(l, &b, &e)) {
            g_claimFn = b;
            for (std::uint32_t i = b; i + 20 < e; i++)
                if (g_ib[i] == 0x48 && g_ib[i + 1] == 0x2B && g_ib[i + 2] == 0x81 && !memcmp(g_ib + i + 9, "\xCD\xCC\xCC\xCC\xCC\xCC\xCC\xCC", 8)) {
                    memcpy(&g_doneRecs, g_ib + i + 3, 4); break;
                }
        }
        Log("luau: world.complete_job: game+0x%X, done records site+0x%X%s", g_claimFn, g_doneRecs, g_claimFn ? "" : " (not found: off)");
    }
    Log("luau: world.jobs: tasks at site+0x%X, state at site+0x%X%s", g_jobs.tasks, g_jobs.state, g_jobs.tasks ? "" : " (not found: world.jobs is empty)");
    {   // the game's machine removal: the function with "remove: %s%s at tick"
        std::uint32_t l = LeaOfPrefix("remove: %s%s at tick"), b = 0, e = 0;
        if (l && FuncOf(l, &b, &e)) g_removeFn = b;
        Log("luau: world.remove: game+0x%X%s", g_removeFn, g_removeFn ? "" : " (not found: world.remove is off)");
    }
    FindInfo();

    void* orig = nullptr;
    if (!api || !api->HookCall("mod_loader", sandboxSite, sandbox, (void*)&OnSandbox, &orig)) {
        Log("luau: the game's luaL_sandbox call could not be hooked: mods' scripts get no loader libraries");
        return true;                                       // the C API still works for code mods
    }
    g_sandbox = (SandboxFn)orig;
    return true;
}
}  // namespace luau
