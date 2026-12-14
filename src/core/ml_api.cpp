// sdk/modloader.h, the loader's side: what code mods get (see ml_api.h).
#include "ml_api.h"
#include "luau_bridge.h"
#include "net.h"
#include "inspector.h"
#include "mod_config.h"
#include "kit_bring.h"
#include "kit_notice.h"
#include "kit_spawner.h"
#include "mod_dirs.h"
#include <windows.h>
#include <tlhelp32.h>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <vector>

extern "C" std::uint8_t g_modMouse = 0;

namespace ml {
int g_posSlot = 22;                                       // a machine's position in its vtable (SetPosSlot)
namespace {
LogFn Log = [](const char*, ...) {};
std::uint8_t* g_game = nullptr;

const char* const kNames[ML_EVENT_COUNT] = { "", "tick", "frame", "draw_item", "trailer_item", "trailer_mask",
                                             "physics_step", "machine_panel", "cab_screen", "camera" };
bool g_wanted[ML_EVENT_COUNT] = {};
bool g_avail[ML_EVENT_COUNT] = {};

// subscribers: appended on the loading thread, read on the game's threads (the count goes up after the slot is set)
constexpr int kMax = 16;
struct Sub { void* fn; char mod[40]; std::atomic<int> faults; std::atomic<bool> off; HMODULE owner; bool dead; };
std::atomic<int> g_inflight{0};                          // callbacks running now (hot reload waits for 0)
std::set<HMODULE> g_hookOwners;                           // code mods that used HookCall (never unloaded)
HMODULE OwnerOf(const void* fn) {
    HMODULE m = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)fn, &m);
    return m;
}
Sub g_subs[ML_EVENT_COUNT][kMax];
std::atomic<int> g_nsubs[ML_EVENT_COUNT];
std::mutex g_subLock;

void Fault(Sub& s, int ev, DWORD code) {
    int n = ++s.faults;
    if (n <= 3) Log("%s: fault %08lX in its %s callback", s.mod, code, kNames[ev]);
    if (n == 3) {                                          // the whole mod stops, not one callback: half a mod does harm
        int k = 0;
        for (int e = 0; e < ML_EVENT_COUNT; e++) for (int i = 0, m = g_nsubs[e].load(); i < m; i++)
            if (!strcmp(g_subs[e][i].mod, s.mod) && !g_subs[e][i].off) { g_subs[e][i].off = true; k++; }
        Log("%s: faulted 3 times in its %s callback: the mod is turned off until the game restarts (%d callbacks)", s.mod, kNames[ev], k);
        char t[160]; snprintf(t, sizeof t, "%s stopped working and was turned off (mods\\modloader.log)", s.mod);
        Toast(t);
    }
}
template <class F> void Each(int ev, F call) {
    int n = g_nsubs[ev].load(std::memory_order_acquire);
    if (!n) return;
    g_inflight.fetch_add(1, std::memory_order_acq_rel);
    for (int i = 0; i < n; i++) {
        Sub& s = g_subs[ev][i];
        if (!s.off.load(std::memory_order_acquire)) call(s);
    }
    g_inflight.fetch_sub(1, std::memory_order_acq_rel);
}
// one guarded call per signature (no C++ objects with destructors in these frames)
void C1(Sub& s, int ev, std::uintptr_t a) {
    __try { ((void (*)(std::uintptr_t))s.fn)(a); } __except (EXCEPTION_EXECUTE_HANDLER) { Fault(s, ev, GetExceptionCode()); }
}
void C2(Sub& s, int ev, std::uintptr_t a, std::uint8_t* b) {
    __try { ((void (*)(std::uintptr_t, std::uint8_t*))s.fn)(a, b); } __except (EXCEPTION_EXECUTE_HANDLER) { Fault(s, ev, GetExceptionCode()); }
}
std::uint64_t CMask(Sub& s, int ev, std::uintptr_t t, std::uint32_t b, std::uint64_t m) {
    __try { return ((std::uint64_t (*)(std::uintptr_t, std::uint32_t, std::uint64_t))s.fn)(t, b, m); }
    __except (EXCEPTION_EXECUTE_HANDLER) { Fault(s, ev, GetExceptionCode()); }
    return m;
}
void CCab(Sub& s, int ev, std::uint8_t* o, void* a, void* b, int after) {
    __try { ((void (*)(std::uint8_t*, void*, void*, int))s.fn)(o, a, b, after); } __except (EXCEPTION_EXECUTE_HANDLER) { Fault(s, ev, GetExceptionCode()); }
}

// ---- keys and settings
std::map<std::string, bool> g_keyWas;                    // "mod|name" -> down at the last KeyPressed
std::mutex g_keyLock;
bool OurWindow() { DWORD pid = 0; GetWindowThreadProcessId(GetForegroundWindow(), &pid); return pid == GetCurrentProcessId(); }

void ApiLog(const char* mod, const char* fmt, ...) {
    char b[1024];
    va_list a; va_start(a, fmt); vsnprintf(b, sizeof b, fmt, a); va_end(a);
    Log("%s: %s", mod ? mod : "?", b);
}
int ApiSubscribe(const char* mod, int ev, void* fn) {
    if (ev <= 0 || ev >= ML_EVENT_COUNT || !fn) return 0;
    if (!g_avail[ev]) {
        Log("%s: asked for the %s event, which is not in (mod.toml events = [...] must name it, or the game's code there "
            "is not what this loader knows)", mod ? mod : "?", kNames[ev]);
        return 0;
    }
    std::lock_guard<std::mutex> lk(g_subLock);
    int n = g_nsubs[ev].load();
    for (int i = 0; i < n; i++) {                         // a slot a hot-reloaded build left: used again
        Sub& s = g_subs[ev][i];
        if (!s.dead) continue;
        s.fn = fn; snprintf(s.mod, sizeof s.mod, "%s", mod ? mod : "?"); s.faults = 0; s.owner = OwnerOf(fn); s.dead = false;
        s.off.store(false, std::memory_order_release);
        return 1;
    }
    if (n >= kMax) { Log("%s: no room for another %s callback (%d at most)", mod ? mod : "?", kNames[ev], kMax); return 0; }
    Sub& s = g_subs[ev][n];
    s.fn = fn; snprintf(s.mod, sizeof s.mod, "%s", mod ? mod : "?"); s.faults = 0; s.off = false; s.owner = OwnerOf(fn); s.dead = false;
    g_nsubs[ev].store(n + 1, std::memory_order_release);
    return 1;
}
int ApiKeyHeld(const char* mod, const char* name) { return OurWindow() && cfg::Held(cfg::Key(mod, name)) ? 1 : 0; }
int ApiKeyPressed(const char* mod, const char* name) {
    bool down = OurWindow() && cfg::Held(cfg::Key(mod, name));
    std::lock_guard<std::mutex> lk(g_keyLock);
    bool& was = g_keyWas[std::string(mod) + "|" + name];
    bool p = down && !was;
    was = down;
    return p ? 1 : 0;
}
int Copy(const std::string& s, char* out, int n) {
    if (!out || n <= 0) return (int)s.size();
    snprintf(out, (size_t)n, "%s", s.c_str());
    return (int)s.size();
}
int ApiKeyName(const char* mod, const char* name, char* out, int n) { return Copy(cfg::Name(cfg::Key(mod, name)), out, n); }
int ApiSetting(const char* mod, const char* name, char* out, int n) { return Copy(cfg::Get(mod, name), out, n); }
int ApiSetSetting(const char* mod, const char* name, const char* value) { return cfg::Set(mod, name, value ? value : "") ? 1 : 0; }

// ---- the paper HUD
struct CardBuf { ULONGLONG seen = 0; char title[48] = "", state[112] = "", key[3][16] = {}, what[3][56] = {}, hint[96] = ""; int keys = 0; };
CardBuf g_cards[4];
SRWLOCK g_cardLock = SRWLOCK_INIT;
char g_toast[128] = "";
unsigned g_toastId = 0, g_toastTaken = 0;
SRWLOCK g_toastLock = SRWLOCK_INIT;
std::map<std::string, bool> g_mouse;
std::mutex g_mouseLock;

void ApiCard(const MLCard* c) {
    if (!c || !c->title) return;
    AcquireSRWLockExclusive(&g_cardLock);
    ULONGLONG now = GetTickCount64();
    CardBuf* slot = nullptr;
    for (auto& b : g_cards) if (!strcmp(b.title, c->title)) slot = &b;            // the same card again: in place
    if (!slot) for (auto& b : g_cards) if (now - b.seen > 300) { slot = &b; break; }
    if (slot) {
        CardBuf& b = *slot;
        snprintf(b.title, sizeof b.title, "%s", c->title);
        snprintf(b.state, sizeof b.state, "%s", c->state ? c->state : "");
        snprintf(b.hint, sizeof b.hint, "%s", c->hint ? c->hint : "");
        b.keys = c->keys < 0 ? 0 : c->keys > 3 ? 3 : c->keys;
        for (int i = 0; i < b.keys; i++) {
            snprintf(b.key[i], sizeof b.key[i], "%s", c->key[i] ? c->key[i] : "");
            snprintf(b.what[i], sizeof b.what[i], "%s", c->what[i] ? c->what[i] : "");
        }
        b.seen = now;
    }
    ReleaseSRWLockExclusive(&g_cardLock);
}
void ApiToast(const char* t) {
    if (!t || !*t) return;
    AcquireSRWLockExclusive(&g_toastLock);
    snprintf(g_toast, sizeof g_toast, "%s", t);
    g_toastId++;
    ReleaseSRWLockExclusive(&g_toastLock);
}
void ApiFreeMouse(const char* mod, int on) {
    std::lock_guard<std::mutex> lk(g_mouseLock);
    g_mouse[mod ? mod : "?"] = on != 0;
    bool any = false;
    for (auto& [k, v] : g_mouse) any |= v;
    g_modMouse = any ? 1 : 0;
}
int ApiImGui(MLImGui* out) { return out && kit::spawner::ImGuiInfo(out) ? 1 : 0; }
float ApiNoticeBottom() { return ModLoaderNoticeBottom(); }

// ---- the site
template <class T> T At(std::uintptr_t a) { return *(const T*)a; }
// the site's figures for this build (ml::SetSite): the kit build's by default
struct SiteOffsets { bool known = true; bool light = false; std::uint32_t machines = 0x14EE0, seat = 0x152EC, player = 0x153B4, walkers = 0x14E10; };
SiteOffsets g_site;
std::uintptr_t MachineAt(std::uintptr_t s, std::int64_t n) {
    std::uintptr_t b = At<std::uintptr_t>(s + g_site.machines), e = At<std::uintptr_t>(s + g_site.machines + 8);
    if (n < 0 || !b || e < b || (e - b) / 8 > 4096 || (std::uint64_t)n >= (e - b) / 8) return 0;
    return At<std::uintptr_t>(b + (std::uint64_t)n * 8);
}
std::uintptr_t ControlledImpl(std::uintptr_t s) { return MachineAt(s, At<int>(s + g_site.seat)); }
std::uintptr_t ApiControlled(std::uintptr_t s) {
    if (!s || !g_site.known) return 0;
    __try { return ControlledImpl(s); } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
// the local player's figure on foot (its number in the machine list: the player's plus the first figure's)
std::uintptr_t WalkerImpl(std::uintptr_t s) { return MachineAt(s, (std::int64_t)At<std::int32_t>(s + g_site.player) + At<std::int64_t>(s + g_site.walkers)); }
std::uintptr_t ApiWalker(std::uintptr_t s) {
    __try { return WalkerImpl(s); } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
bool MachPos(std::uintptr_t m, double c3[3]) {             // any machine's position (vtable slot PosSlot(): 22, 23 on 5c25, 24 on 4b79, 28 on 3c34)
    alignas(32) double c[4] = {};
    __try { (*(void* (***)(double*, std::uintptr_t))m)[g_posSlot](c, m); } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    if (!std::isfinite(c[0]) || !std::isfinite(c[1]) || !std::isfinite(c[2])) return false;
    c3[0] = c[0]; c3[1] = c[1]; c3[2] = c[2];
    return true;
}
int ApiPlayerPos(std::uintptr_t s, double xyz[3]) {
    if (!s || !xyz) return 0;
    if (!g_site.known) return 0;
    // on foot the controlled machine can be the figure itself: its vtable position is not where it stands (0, 0, 0 on
    // 4b79), the game's own centre routine is
    std::uintptr_t m = ApiControlled(s), w = ApiWalker(s);
    if (m && m != w && MachPos(m, xyz)) return 1;
    if (g_site.light) return kit::bring::FigureCentre(w, xyz) ? 1 : 0;
    double x = 0, z = 0; std::uintptr_t d = 0;
    if (!kit::bring::Where(s, x, z, d)) return 0;
    xyz[0] = x; xyz[1] = 0; xyz[2] = z;
    return 1;
}
int MachineNameImpl(std::uintptr_t m, char* out, int n) {
    struct Str { const char* p; std::uint64_t n; };
    auto s = (const Str*)(m + 8);
    if (!s->p || s->n > 200) return 0;
    snprintf(out, (size_t)n, "%.*s", (int)s->n, s->p);
    return (int)s->n;
}
int ApiMachineName(std::uintptr_t m, char* out, int n) {
    if (!m || !out || n <= 0) return 0;
    out[0] = 0;
    __try { return MachineNameImpl(m, out, n); } __except (EXCEPTION_EXECUTE_HANDLER) { out[0] = 0; return 0; }
}

// for the inspector (inspector.cpp): the machine list, guarded
}  // namespace
int MachineCount(std::uintptr_t s) {
    if (!s || !g_site.known) return 0;
    __try {
        std::uintptr_t b = At<std::uintptr_t>(s + g_site.machines), e = At<std::uintptr_t>(s + g_site.machines + 8);
        if (!b || e < b || (e - b) / 8 > 4096) return 0;
        return (int)((e - b) / 8);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
std::uintptr_t Machine(std::uintptr_t s, int n) {
    if (!s || !g_site.known) return 0;
    __try { return MachineAt(s, n); } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
bool MachinePos(std::uintptr_t m, double xyz[3]) { return m && MachPos(m, xyz); }
std::uint32_t SiteMachinesOffset() { return g_site.machines; }
namespace {
// ---- HookCall (API version 2): a mod's own hook on one call or jmp of the game. The loader writes it, so it can
// check the bytes, keep off the code it changed itself and chain two mods on the same call.
struct Span { std::uint8_t* at; std::size_t len; };
std::vector<Span> g_loaderWrites;                        // the loader's own changes (kit.cpp, kit_board.cpp, loader.cpp)
struct Hooked { std::uint32_t site, original; std::uint8_t* now; int mods; };   // now: where the call goes now
std::vector<Hooked> g_hooked;
std::mutex g_hookLock;
std::uint8_t* g_stubs = nullptr;                          // 64 KB near the game: 16-byte jumps to the mods' functions
std::size_t g_stubUsed = 0;
constexpr std::size_t kStubArea = 0x10000;

std::uint32_t ImageSize() {
    auto nt = (IMAGE_NT_HEADERS*)(g_game + ((IMAGE_DOS_HEADER*)g_game)->e_lfanew);
    return nt->OptionalHeader.SizeOfImage;
}
bool InCode(std::uint32_t rva, std::uint32_t len) {
    auto nt = (IMAGE_NT_HEADERS*)(g_game + ((IMAGE_DOS_HEADER*)g_game)->e_lfanew);
    auto sec = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++, sec++)
        if ((sec->Characteristics & IMAGE_SCN_MEM_EXECUTE) && rva >= sec->VirtualAddress &&
            (std::uint64_t)rva + len <= (std::uint64_t)sec->VirtualAddress + sec->Misc.VirtualSize) return true;
    return false;
}
bool Near(const std::uint8_t* a, const std::uint8_t* b) { std::int64_t d = a - b; return d > -0x7FF00000LL && d < 0x7FF00000LL; }
std::uint8_t* NewStub(void* fn) {
    if (!g_stubs) {                                       // above the image first, then below it, in 64 KB steps
        std::uintptr_t lo = (std::uintptr_t)g_game, hi = lo + ImageSize();
        for (std::uintptr_t d = 0; d < 0x70000000 && !g_stubs; d += kStubArea) {
            std::uintptr_t up = ((hi + 0xFFFF) & ~(std::uintptr_t)0xFFFF) + d;
            g_stubs = (std::uint8_t*)VirtualAlloc((void*)up, kStubArea, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
            if (!g_stubs && lo > d + kStubArea)
                g_stubs = (std::uint8_t*)VirtualAlloc((void*)((lo & ~(std::uintptr_t)0xFFFF) - kStubArea - d), kStubArea,
                                                      MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
        }
        if (!g_stubs) return nullptr;
    }
    if (g_stubUsed + 16 > kStubArea) return nullptr;
    std::uint8_t* s = g_stubs + g_stubUsed;
    s[0] = 0xFF; s[1] = 0x25; *(std::uint32_t*)(s + 2) = 0; *(void**)(s + 6) = fn;   // jmp [rip+0]; dq fn
    s[14] = s[15] = 0xCC;
    FlushInstructionCache(GetCurrentProcess(), s, 16);
    g_stubUsed += 16;
    return s;
}
// the rel32 of the call at `at` -> `rel`, while the game runs: one locked 8- or 16-byte write when the four bytes
// sit inside one, else with the game's other threads held for the moment of the write
bool WriteRel(std::uint8_t* at, std::int32_t rel, const char*& how) {
    std::uintptr_t a = (std::uintptr_t)at + 1, q8 = a & ~(std::uintptr_t)7, q16 = a & ~(std::uintptr_t)15;
    std::uint8_t* from = (std::uint8_t*)(q16 < (std::uintptr_t)at ? q16 : (std::uintptr_t)at);
    DWORD old;
    if (!VirtualProtect(from, 32, PAGE_EXECUTE_READWRITE, &old)) return false;
    if (a + 4 <= q8 + 8) {
        volatile LONG64* p = (volatile LONG64*)q8;
        for (;;) {
            LONG64 o = *p, n = o;
            std::memcpy((std::uint8_t*)&n + (a - q8), &rel, 4);
            if (InterlockedCompareExchange64(p, n, o) == o) break;
        }
        how = "locked 8-byte write";
    } else if (a + 4 <= q16 + 16) {
        alignas(16) LONG64 cmp[2];
        for (;;) {
            cmp[0] = ((volatile LONG64*)q16)[0]; cmp[1] = ((volatile LONG64*)q16)[1];
            alignas(16) LONG64 n[2] = { cmp[0], cmp[1] };
            std::memcpy((std::uint8_t*)n + (a - q16), &rel, 4);
            if (InterlockedCompareExchange128((volatile LONG64*)q16, n[1], n[0], cmp)) break;
        }
        how = "locked 16-byte write";
    } else {
        std::vector<DWORD> ids;                           // gathered before any thread is held (no allocation after)
        DWORD me = GetCurrentThreadId(), pid = GetCurrentProcessId();
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snap != INVALID_HANDLE_VALUE) {
            THREADENTRY32 te{}; te.dwSize = sizeof te;
            for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te))
                if (te.th32OwnerProcessID == pid && te.th32ThreadID != me) ids.push_back(te.th32ThreadID);
            CloseHandle(snap);
        }
        std::vector<HANDLE> held;
        held.reserve(ids.size());
        for (DWORD id : ids)
            if (HANDLE h = OpenThread(THREAD_SUSPEND_RESUME, FALSE, id)) {
                if (SuspendThread(h) != (DWORD)-1) held.push_back(h); else CloseHandle(h);
            }
        std::memcpy((void*)a, &rel, 4);                  // a held thread stands at an instruction's start, never inside
        for (HANDLE h : held) { ResumeThread(h); CloseHandle(h); }
        how = "write with the other threads held";
    }
    VirtualProtect(from, 32, old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, 5);
    return true;
}
int ApiHookCall(const char* mod, std::uint32_t site, std::uint32_t expect, void* fn, void** orig) {
    const char* m = mod ? mod : "?";
    if (!fn || !orig) { Log("%s: HookCall at +0x%X: no function or no place for the original", m, site); return 0; }
    { std::lock_guard<std::mutex> lk(g_subLock); if (HMODULE o = OwnerOf(fn)) g_hookOwners.insert(o); }
    std::lock_guard<std::mutex> lk(g_hookLock);
    std::uint32_t size = ImageSize();
    if (!InCode(site, 5) || expect >= size) {
        Log("%s: HookCall at +0x%X -> +0x%X: not in the game's code (dirttown.exe is 0x%X bytes)", m, site, expect, size);
        return 0;
    }
    std::uint8_t* at = g_game + site;
    for (auto& w : g_loaderWrites)
        if (at < w.at + w.len && w.at < at + 5) {
            Log("%s: HookCall at +0x%X: the loader changed that code itself (an event or a machine feature): not hooked. "
                "Use the loader's event for it, or ask for one", m, site);
            return 0;
        }
    Hooked* h = nullptr;
    for (auto& x : g_hooked) if (x.site == site) h = &x;
    if (at[0] != 0xE8 && at[0] != 0xE9) {
        Log("%s: HookCall at +0x%X: no 5-byte call or jmp there (%02X %02X %02X %02X %02X): another build of the game?",
            m, site, at[0], at[1], at[2], at[3], at[4]);
        return 0;
    }
    std::uint8_t* cur = at + 5 + *(const std::int32_t*)(at + 1);
    if (h ? h->original != expect : cur != g_game + expect) {
        Log("%s: HookCall at +0x%X: it calls +0x%llX, not +0x%X: another build of the game? Not hooked", m, site,
            (unsigned long long)((h ? g_game + h->original : cur) - g_game), expect);
        return 0;
    }
    std::uint8_t* stub = NewStub(fn);
    if (!stub || !Near(stub, at + 5)) { Log("%s: HookCall at +0x%X: no room for the jump near the game", m, site); return 0; }
    *orig = h ? (void*)h->now : (void*)(g_game + expect);
    const char* how = "";
    if (!WriteRel(at, (std::int32_t)(stub - (at + 5)), how)) {
        Log("%s: HookCall at +0x%X: the game's code could not be written", m, site);
        return 0;
    }
    if (h) { h->now = stub; h->mods++; }
    else g_hooked.push_back({ site, expect, stub, 1 });
    int n = h ? h->mods : 1;
    Log("%s: hooked the %s at dirttown.exe+0x%X (to +0x%X)%s, %s", m, at[0] == 0xE8 ? "call" : "jmp", site, expect,
        n > 1 ? ", after the mods that hooked it before" : "", how);
    return 1;
}

MLApi g_api{};
}  // namespace

void Init(std::uint8_t* game, LogFn log) {
    if (log) Log = log;
    g_game = game;
    g_api.version = ML_API_VERSION;
    g_api.loader_version = ModLoaderVersion();
    g_api.game = game;
    g_api.Log = &ApiLog; g_api.Subscribe = &ApiSubscribe;
    g_api.KeyHeld = &ApiKeyHeld; g_api.KeyPressed = &ApiKeyPressed; g_api.KeyName = &ApiKeyName;
    g_api.Setting = &ApiSetting; g_api.SetSetting = &ApiSetSetting;
    g_api.Card = &ApiCard; g_api.Toast = &ApiToast; g_api.FreeMouse = &ApiFreeMouse; g_api.ImGui = &ApiImGui;
    g_api.NoticeBottom = &ApiNoticeBottom;
    g_api.Controlled = &ApiControlled; g_api.PlayerPos = &ApiPlayerPos; g_api.MachineName = &ApiMachineName;
    g_api.HookCall = &ApiHookCall;
    g_api.game_id = mods::GameId().c_str(); g_api.game_version = mods::GameNumber().c_str();
    g_api.steam_branch = mods::SteamBranch().c_str(); g_api.engine = 0;
    g_api.luau = nullptr; g_api.LuauFunction = &luau::LuauFunction;
    g_api.Session = &luau::Session;
    g_api.Simulator = &net::SimulatorOfMachine;
}

void StartServices() {
    // Session metadata is shared by the native API and vehicle delivery. Ordinary
    // native plugins do not need to register any libraries with the script VM.
    luau::InitSession(g_game, Log, &g_api);
    if (cfg::Features().luau && luau::Init(g_game, Log, &g_api)) g_api.luau = luau::Api();
    if (cfg::ModderMode()) inspector::Init(g_game, Log);
}
void EngineOn() { g_api.engine = 1; }
void SetPosSlot(int slot) { g_posSlot = slot; }
int PosSlot() { return g_posSlot; }
void SetSite(bool known, std::uint32_t machines, std::uint32_t seat, std::uint32_t player, std::uint32_t walkers) {
    g_site.known = known; g_site.light = known;
    g_site.machines = machines; g_site.seat = seat; g_site.player = player; g_site.walkers = walkers;
}

void LoaderWrote(const void* at, std::size_t len) {
    std::lock_guard<std::mutex> lk(g_hookLock);
    g_loaderWrites.push_back({ (std::uint8_t*)at, len });
}

void Declare(const std::string& mod, const std::vector<std::string>& events) {
    std::string ok;
    for (auto& e : events) {
        int i = 1;
        while (i < ML_EVENT_COUNT && e != kNames[i]) i++;
        if (i == ML_EVENT_COUNT) { Log("%s: mod.toml events: \"%s\" is no event this loader knows: skipped", mod.c_str(), e.c_str()); continue; }
        g_wanted[i] = true;
        ok += (ok.empty() ? "" : ", ") + e;
    }
    if (!ok.empty()) Log("%s: events %s", mod.c_str(), ok.c_str());
}
bool Wants(int ev) { return ev > 0 && ev < ML_EVENT_COUNT && g_wanted[ev]; }
void SetAvailable(int ev, bool on) { if (ev > 0 && ev < ML_EVENT_COUNT) g_avail[ev] = on; }

void Tick(std::uintptr_t site) {
    luau::SetSite(site);
    Each(ML_TICK, [&](Sub& s) { C1(s, ML_TICK, site); });
}
void Frame(std::uintptr_t site) { Each(ML_FRAME, [&](Sub& s) { C1(s, ML_FRAME, site); }); }
void DrawItem(std::uintptr_t obj, std::uint8_t* item) { Each(ML_DRAW_ITEM, [&](Sub& s) { C2(s, ML_DRAW_ITEM, obj, item); }); }
void TrailerItem(std::uintptr_t t, std::uint8_t* item) { Each(ML_TRAILER_ITEM, [&](Sub& s) { C2(s, ML_TRAILER_ITEM, t, item); }); }
std::uint64_t TrailerMask(std::uintptr_t t, std::uint32_t body, std::uint64_t mask) {
    Each(ML_TRAILER_MASK, [&](Sub& s) { mask = CMask(s, ML_TRAILER_MASK, t, body, mask); });
    return mask;
}
void PhysicsStep(std::uintptr_t phys) { Each(ML_PHYSICS_STEP, [&](Sub& s) { C1(s, ML_PHYSICS_STEP, phys); }); }
void MachinePanel(std::uintptr_t cap) { Each(ML_MACHINE_PANEL, [&](Sub& s) { C1(s, ML_MACHINE_PANEL, cap); }); }
void CabScreen(std::uint8_t* o, void* a, void* b, int after) { Each(ML_CAB_SCREEN, [&](Sub& s) { CCab(s, ML_CAB_SCREEN, o, a, b, after); }); }
void Camera(std::uintptr_t cam) { Each(ML_CAMERA, [&](Sub& s) { C1(s, ML_CAMERA, cam); }); }

int Cards(MLCard* out, int max) {
    static CardBuf copy[4];
    int n = 0;
    AcquireSRWLockShared(&g_cardLock);
    ULONGLONG now = GetTickCount64();
    for (auto& b : g_cards) if (b.seen && now - b.seen <= 300 && n < max && n < 4) copy[n++] = b;
    ReleaseSRWLockShared(&g_cardLock);
    for (int i = 0; i < n; i++) {
        CardBuf& b = copy[i];
        MLCard& c = out[i];
        c.title = b.title; c.state = b.state; c.hint = b.hint[0] ? b.hint : nullptr; c.keys = b.keys;
        for (int k = 0; k < 3; k++) { c.key[k] = b.key[k]; c.what[k] = b.what[k]; }
    }
    return n;
}
void Toast(const char* t) { ApiToast(t); }

bool DropModule(void* mv, std::string* why) {
    HMODULE m = (HMODULE)mv;
    {
        std::lock_guard<std::mutex> lk(g_subLock);
        if (g_hookOwners.count(m)) { if (why) *why = "it hooked the game's code with HookCall, which cannot be undone"; return false; }
        for (int ev = 1; ev < ML_EVENT_COUNT; ev++) {
            int n = g_nsubs[ev].load();
            for (int i = 0; i < n; i++) {
                Sub& s = g_subs[ev][i];
                if (s.owner == m && !s.dead) { s.off.store(true, std::memory_order_release); s.dead = true; }
            }
        }
    }
    for (int i = 0; i < 2000 && g_inflight.load(std::memory_order_acquire); i++) Sleep(1);   // let running callbacks end
    if (g_inflight.load()) { if (why) *why = "a callback did not finish within 2 s"; return false; }
    return true;
}
const char* TakeToast() {
    static char t[128];
    const char* r = nullptr;
    AcquireSRWLockExclusive(&g_toastLock);
    if (g_toastId != g_toastTaken) { g_toastTaken = g_toastId; snprintf(t, sizeof t, "%s", g_toast); r = t; }
    ReleaseSRWLockExclusive(&g_toastLock);
    return r;
}
}  // namespace ml

extern "C" const MLApi* ModLoaderApi(int version) {
    if (version < 1 || version > ML_API_VERSION) return nullptr;
    return &ml::g_api;
}
