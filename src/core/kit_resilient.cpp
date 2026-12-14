// Resilient gameplay integration: resolves hooks & offsets dynamically via pe_resolver
// instead of hardcoded per-build address tables, with per-hook graceful degradation.
#include "kit.h"
#include "../resolver/pe_resolver.h"
#include "mod_dirs.h"
#include "kit_bring.h"
#include "ml_api.h"
#include "mod_config.h"
#include "kit_spawner.h"
#include "kit_notice.h"
#include "kit_light.h"
#include <windows.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace fs = std::filesystem;

extern "C" void KitItemSpyThunk();
extern "C" uint64_t g_kitItemOrig;
extern "C" uint64_t g_kitHudNext, g_kitLateNext, g_kitMouseNext;
extern "C" uint64_t g_kitLightSprings;
extern "C" void KitHudThunkR15();   extern "C" void KitHudLateThunkR15();
extern "C" void KitHudThunkRdi();   extern "C" void KitHudLateThunkRdi();
extern "C" void KitHudThunkR12();   extern "C" void KitHudLateThunkR12();
extern "C" void KitHudThunkRbx();   extern "C" void KitHudLateThunkRbx();
extern "C" void KitHudThunkRsi();   extern "C" void KitHudLateThunkRsi();
extern "C" void KitHudThunkR13();   extern "C" void KitHudLateThunkR13();
extern "C" void KitHudThunkR14();   extern "C" void KitHudLateThunkR14();
extern "C" void KitMouseThunkBl();
extern "C" void KitLightSprings();
extern "C" void KitLightTick(uintptr_t site) { ml::Tick(site); }

namespace kit {
namespace {

LogFn Log = nullptr;
uint8_t* g_ib = nullptr;

bool Call5Is(uint32_t at, uint32_t target) {
    if (!at || !target || !g_ib) return false;
    const uint8_t* p = g_ib + at;
    return p[0] == 0xE8 && (int64_t)(at + 5) + *(const int32_t*)(p + 1) == (int64_t)target;
}

bool BytesAre(uint32_t at, const char* hex) {
    if (!at || !hex || !g_ib) return false;
    size_t n = strlen(hex) / 2;
    for (size_t i = 0; i < n; i++) {
        unsigned v = 0;
        sscanf_s(hex + 2 * i, "%2x", &v);
        if (g_ib[at + i] != (uint8_t)v) return false;
    }
    return true;
}

int32_t Rel(const uint8_t* fromNext, const uint8_t* to) { return (int32_t)(to - fromNext); }

bool Near(const uint8_t* a, const uint8_t* b) {
    int64_t d = a - b;
    return d > -0x7FF00000LL && d < 0x7FF00000LL;
}

struct Writer {
    int n = 0;
    void Put(uint32_t at, const void* src, size_t len) {
        DWORD old = 0;
        VirtualProtect(g_ib + at, len, PAGE_EXECUTE_READWRITE, &old);
        memcpy(g_ib + at, src, len);
        VirtualProtect(g_ib + at, len, old, &old);
        ml::LoaderWrote(g_ib + at, len);
        FlushInstructionCache(GetCurrentProcess(), g_ib + at, len);
        n++;
    }
    void Call(uint32_t at, const uint8_t* to) {
        uint8_t b[5] = { 0xE8 };
        *(int32_t*)(b + 1) = Rel(g_ib + at + 5, to);
        Put(at, b, 5);
    }
    void Jmp(uint32_t at, const uint8_t* to, int nops) {
        uint8_t b[16] = { 0xE9 };
        *(int32_t*)(b + 1) = Rel(g_ib + at + 5, to);
        if (nops > 0) memset(b + 5, 0x90, (size_t)nops);
        Put(at, b, (size_t)(5 + nops));
    }
};

void AbsJmp(uint8_t* at, const void* to) {
    at[0] = 0xFF;
    at[1] = 0x25;
    memset(at + 2, 0, 4);
    uint64_t a = (uint64_t)to;
    memcpy(at + 6, &a, 8);
}

void SelectHudThunks(int siteReg, void*& hudThunk, void*& lateThunk) {
    switch (siteReg) {
        case 0: hudThunk = (void*)&KitHudThunkR15; lateThunk = (void*)&KitHudLateThunkR15; break;
        case 1: hudThunk = (void*)&KitHudThunkRdi; lateThunk = (void*)&KitHudLateThunkRdi; break;
        case 2: hudThunk = (void*)&KitHudThunkR12; lateThunk = (void*)&KitHudLateThunkR12; break;
        case 3: hudThunk = (void*)&KitHudThunkRbx; lateThunk = (void*)&KitHudLateThunkRbx; break;
        case 4: hudThunk = (void*)&KitHudThunkRsi; lateThunk = (void*)&KitHudLateThunkRsi; break;
        case 5: hudThunk = (void*)&KitHudThunkR13; lateThunk = (void*)&KitHudLateThunkR13; break;
        case 6: hudThunk = (void*)&KitHudThunkR14; lateThunk = (void*)&KitHudLateThunkR14; break;
        default: hudThunk = nullptr; lateThunk = nullptr; break;
    }
}

uint32_t ImageSize(const uint8_t* ib) {
    auto dos = (const IMAGE_DOS_HEADER*)ib;
    auto nt = (const IMAGE_NT_HEADERS64*)(ib + dos->e_lfanew);
    return nt->OptionalHeader.SizeOfImage;
}

bool PatchResolved(const resolver::ResolvedGame& g) {
    g_ib = (uint8_t*)GetModuleHandleW(nullptr);
    uint8_t* stubs = nullptr;
    for (uintptr_t a = ((uintptr_t)g_ib + 0x4000000) & ~(uintptr_t)0xFFFF; a < (uintptr_t)g_ib + 0x60000000; a += 0x10000) {
        if ((stubs = (uint8_t*)VirtualAlloc((void*)a, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE))) break;
    }
    if (!stubs || !Near(stubs, g_ib) || !Near(stubs + 0x1000, g_ib + 0x1000)) {
        Log("kit: failed to allocate near stub page");
        return false;
    }
    memset(stubs, 0xCC, 0x1000);
    Writer w;
    std::string got;

    // 1. tick
    if (ml::Wants(ML_TICK) || cfg::Features().luau) {
        if (Call5Is(g.light.springCalls[0], g.light.springs) && Call5Is(g.light.springCalls[1], g.light.springs)) {
            g_kitLightSprings = (uint64_t)(g_ib + g.light.springs);
            AbsJmp(stubs + 0x20, (void*)&KitLightSprings);
            w.Call(g.light.springCalls[0], stubs + 0x20);
            w.Call(g.light.springCalls[1], stubs + 0x20);
            ml::SetAvailable(ML_TICK, true);
            got += " tick";
        } else {
            Log("kit: tick unavailable (springs not matched)");
        }
    }

    // 2. draw_item
    if (ml::Wants(ML_DRAW_ITEM)) {
        if (g.light.drawItem &&
            BytesAre(g.light.drawItem, "4183f801744a4183f802741cc7828000000000000000c5f857c0c5fa118284000000c3") &&
            BytesAre(g.light.drawItem + 0x70, "c3")) {
            memcpy(stubs + 0x320, g_ib + g.light.drawItem, 0x71);
            g_kitItemOrig = (uint64_t)(stubs + 0x320);
            AbsJmp(stubs + 0x300, (void*)&KitItemSpyThunk);
            w.Jmp(g.light.drawItem, stubs + 0x300, 0);
            ml::SetAvailable(ML_DRAW_ITEM, true);
            got += " draw_item";
        } else {
            Log("kit: draw_item unavailable");
        }
    }

    // 3. frame + spawner + footer + cab_screen + camera (independent sub-hooks)
    const auto& opt = cfg::Features();
    const bool needsUI = ml::Wants(ML_TICK) || opt.spawner || opt.developer || opt.luau ||
                         ml::Wants(ML_FRAME) || ml::Wants(ML_CAMERA) || ml::Wants(ML_CAB_SCREEN);
    if (!needsUI) return w.n > 0;

    bool imguiOk = false;
    if (g.imgui.valid()) {
        kit::spawner::LightImGui li{
            g.imgui.gimgui, g.imgui.alloc_fn, g.imgui.free_fn,
            g.imgui.alloc_user, g.imgui.set_next_size, g.imgui.create_ctx
        };
        imguiOk = kit::spawner::InitLight(g_ib, li, Log);
    }

    if (imguiOk && (opt.spawner || opt.luau || opt.developer)) {
        bool delivery = kit::bring::InitResolvedLight(g_ib, g, Log);
        kit::spawner::LightSheet(opt.spawner && delivery);
    }

    void* hudThunk = nullptr;
    void* lateThunk = nullptr;
    SelectHudThunks(g.light.siteReg, hudThunk, lateThunk);

    if (imguiOk && hudThunk && lateThunk &&
        Call5Is(g.light.hudSite, g.light.hudFn) &&
        Call5Is(g.light.lateSite, g.light.lateFn) &&
        g.light.mouseSite && g.light.mouseLen >= 5) {
        g_kitHudNext = (uint64_t)(g_ib + g.light.hudFn);
        AbsJmp(stubs + 0x40, hudThunk);
        w.Call(g.light.hudSite, stubs + 0x40);

        g_kitLateNext = (uint64_t)(g_ib + g.light.lateFn);
        AbsJmp(stubs + 0x60, lateThunk);
        w.Call(g.light.lateSite, stubs + 0x60);

        uint8_t* back = stubs + 0x80;
        memcpy(back, g_ib + g.light.mouseSite, (size_t)g.light.mouseLen);
        AbsJmp(back + g.light.mouseLen, g_ib + g.light.mouseSite + g.light.mouseLen);
        g_kitMouseNext = (uint64_t)back;
        AbsJmp(stubs + 0xA0, (void*)&KitMouseThunkBl);
        w.Jmp(g.light.mouseSite, stubs + 0xA0, g.light.mouseLen - 5);

        ml::SetAvailable(ML_FRAME, true);
        got += " frame";
        if (kit::spawner::LightSheetOn()) got += " spawner";
    } else {
        Log("kit: frame hook unavailable (ImGui or main loop HUD sites not matched)");
    }

    if (ml::Wants(ML_CAB_SCREEN) || ml::Wants(ML_CAMERA)) {
        if (Call5Is(g.light.cabCall, g.light.cabDraw) &&
            Call5Is(g.light.camCall, g.light.camFn) &&
            BytesAre(g.light.cabChk1, "48894310") &&
            BytesAre(g.light.cabChk2, "48894308")) {
            kit::light::SetCab(g_ib + g.light.cabDraw, g_ib + g.light.camFn);
            AbsJmp(stubs + 0xC0, (void*)&KitCabScreenCall);
            AbsJmp(stubs + 0xE0, (void*)&KitCabCamCall);
            w.Call(g.light.cabCall, stubs + 0xC0);
            w.Call(g.light.camCall, stubs + 0xE0);
            ml::SetAvailable(ML_CAB_SCREEN, true);
            ml::SetAvailable(ML_CAMERA, true);
            got += " cab_screen camera";
        } else {
            Log("kit: cab_screen / camera unavailable");
        }
    }

    if (opt.developer && Call5Is(g.light.footCall, g.light.addText) && g.imgui.gimgui) {
        kit::notice::SetBuild(g.imgui.gimgui, g.light.addText);
        if (kit::notice::Init(g_ib, Log)) {
            AbsJmp(stubs + 0x100, (void*)&KitFooterText);
            w.Call(g.light.footCall, stubs + 0x100);
            got += " footer";
        }
    }

    Log("kit: resilient hooks active (%s), %d patch(es), source=%s",
        got.empty() ? "none" : got.c_str() + 1, w.n, g.source.c_str());
    return w.n > 0;
}

}  // namespace

bool PatchGame(LogFn log, const std::vector<std::string>& plugins) {
    (void)plugins;
    Log = log;
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    fs::path gameDir = fs::path(exe).parent_path();
    std::error_code ec;
    uint64_t exeSize = fs::file_size(exe, ec);
    const std::string& id = mods::GameId();

    uint8_t* ib = (uint8_t*)GetModuleHandleW(nullptr);
    uint32_t imgSz = ImageSize(ib);

    fs::path hooksJson = gameDir / "DirtTownLoader" / "hooks.json";
    fs::path cachePath = gameDir / "mods" / ".data" / "resolver_cache.ini";

    resolver::ResolvedGame g = resolver::Resolve(ib, imgSz, false, id, exeSize, hooksJson, cachePath, Log);

    if (g.site.coreValid()) {
        ml::SetPosSlot(g.site.posSlot > 0 ? g.site.posSlot : 28);
        ml::SetSite(true, g.site.machines, g.site.seat, g.site.player, g.site.walkers);
    } else {
        ml::SetSite(false, 0, 0, 0, 0);
        Log("kit: site core offsets unavailable (Controlled/PlayerPos disabled)");
    }

    if (!kit::bring::InitResolvedPosition(ib, g))
        Log("SDK: on-foot player position unavailable");

    ml::StartServices();

    const auto& opt = cfg::Features();
    if (opt.spawner || opt.developer || opt.luau || !EventMods().empty()) {
        if (PatchResolved(g)) ml::EngineOn();
    }
    return g.resolvedCount > 0;
}

}  // namespace kit

extern "C" int ModLoaderMachineDisplay(const char* record, char* out, unsigned n) {
    (void)record; (void)out; (void)n;
    return 0;
}
