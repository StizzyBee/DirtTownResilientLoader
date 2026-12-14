// Dynamic PE analyzer & hook/offset resolver for Dirt Town (Windows x64).
// Eliminates per-build hardcoded address tables by anchoring on .rdata strings,
// .pdata function entries, call-graph relationships, and instruction decoding.
#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace resolver {

using LogFn = void (*)(const char* fmt, ...);

struct ImGuiAddrs {
    uint32_t gimgui = 0;
    uint32_t alloc_fn = 0;
    uint32_t free_fn = 0;
    uint32_t alloc_user = 0;
    uint32_t set_next_size = 0;
    uint32_t create_ctx = 0;
    bool valid() const {
        return gimgui && alloc_fn && free_fn && alloc_user && set_next_size && create_ctx;
    }
};

struct SiteOffsets {
    uint32_t machines = 0;
    uint32_t seat = 0;
    uint32_t player = 0;
    uint32_t walkers = 0;
    uint32_t control = 0;
    uint32_t avatars = 0;
    uint32_t tick = 0;
    uint32_t order = 0;
    uint32_t owned = 0;
    uint32_t reach = 0;
    uint32_t state = 0;
    uint32_t owner = 0;
    uint32_t heading = 0;
    int posSlot = 28;
    bool coreValid() const { return machines && seat && player && walkers; }
};

struct LightHooks {
    uint32_t springs = 0;
    uint32_t springCalls[2] = {};
    uint32_t drawItem = 0;
    uint32_t hudSite = 0, hudFn = 0;
    uint32_t lateSite = 0, lateFn = 0;
    // Register holding `site` in main loop: 0=r15, 1=rdi, 2=r12, 3=rbx, 4=rsi, 5=r13, 6=r14
    int siteReg = -1;
    uint32_t mouseSite = 0;
    int mouseLen = 0;
    uint32_t cabCall = 0, cabDraw = 0;
    uint32_t camCall = 0, camFn = 0;
    uint32_t cabChk1 = 0, cabChk2 = 0;
    uint32_t footCall = 0, footLea = 0, addText = 0;
};

struct BringHooks {
    uint32_t foot = 0, ring = 0, put = 0, spawn = 0, centre = 0, rot = 0, freeFn = 0;
    uint32_t station = 0, beside = 0, pickA = 0, pickB = 0, footmode = 0, placeat = 0, ground = 0;
    uint32_t findmine = 0, sendcheck = 0, sendback = 0, own = 0, setfind = 0, unlink = 0, strdtor = 0;
    uint32_t gameOrder = 0, catalog = 0, catStockAt = 0;
    uint32_t catStockCount = 0;
};

struct ResolvedGame {
    std::string gameId;
    uint64_t exeSize = 0;
    std::string source;  // "dynamic", "cache", or "hooks.json"

    LightHooks light;
    ImGuiAddrs imgui;
    SiteOffsets site;
    BringHooks bring;

    int resolvedCount = 0;
    int totalCount = 0;
    std::vector<std::string> failedItems;
};

// Resolve all Dirt Town hooks/offsets from a loaded PE image in memory (`base`)
// or a raw PE file buffer (`isFileBuffer = true`).
// Optional `hooksJsonPath` and `cachePath` are checked/updated if provided.
ResolvedGame Resolve(const uint8_t* image, size_t imageSize, bool isFileBuffer,
                     const std::string& gameId, uint64_t exeSize,
                     const std::filesystem::path& hooksJsonPath,
                     const std::filesystem::path& cachePath,
                     LogFn log);

}  // namespace resolver
