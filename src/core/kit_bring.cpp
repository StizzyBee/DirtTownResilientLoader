// Vehicle placement shared by the optional spawner and extended Luau.
#include "mod_config.h"
#include "kit_bring.h"
#include "../resolver/pe_resolver.h"
#include "ml_api.h"
#include "net.h"
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>


namespace kbr {                     // (named: the offline test builds all the files as one)
using std::uintptr_t;
void NoLog(const char*, ...) {}
kit::bring::LogFn Log = NoLog;
uint8_t* g_flag = nullptr;          // read by the two stubs in 0xCB98E0
uint8_t g_noFlag = 0;               // a build without the kit's place-picker stubs (g_flag points here then)
bool g_ok = false;
bool g_lightBuild = false;      // d688fe6ae923 and later: the station's own order and catalog

using FootFn = bool (*)(uintptr_t site, uint64_t n, uint64_t zero, void* out);
using RingFn = bool (*)(uintptr_t site, void* foot, float x, float z, float yaw, float off, float r0, float rmax, float* ox, float* oz, int check);
using PutFn = bool (*)(uintptr_t site, uint64_t n, uint64_t player, const float* xzYaw, int record);
using SpawnFn = void* (*)(void* result, uintptr_t site, void* request);
using CentreFn = double* (*)(double* out, uintptr_t m);
using RotFn = float* (*)(float* out, uintptr_t m);
using FreeFn = void (*)(void* p, uint64_t size);
FootFn Foot; RingFn Ring; PutFn Put; SpawnFn Spawn; CentreFn Centre; RotFn Rot; FreeFn Free;

// the forward station nearest a place, and a free spot beside it (see RestationBody)
using StationFn = uintptr_t (*)(uintptr_t site, const double* pos, uintptr_t exclude);
using BesideFn = bool (*)(uintptr_t site, uintptr_t station, void* foot, float* x, float* z, float* yaw);
StationFn Station = nullptr; BesideFn Beside = nullptr;
constexpr float kPi = 3.14159265f;

template <class T> T At(uintptr_t a) { return *(const T*)a; }
struct GStr { const char* p; uint64_t n; };

// ---- where a game build keeps what this uses: the site's fields, the machine's heading, the routines (with the bytes
// each must start with). The comments in this file give the 9b728dc85f75 numbers; d688fe6ae923 (the game's own mods)
// was mapped with port_tools fnpair/offpair and checked by hand.
struct Build {
    const char* id;
    uint32_t mach, seat, player, walkers, tick, order, avatars, control, reach, owned, state, owner, heading;
    uint32_t foot, ring, put, spawn, centre, rot, free, station, beside, pickA, pickB, footmode, placeat, ground;
    uint32_t findmine, sendcheck, sendback, own, setfind, unlink, strdtor, room, ownSetAt, ownCountAt;
    uint32_t isMach, mineOk, notOther, rowof;             // the "why" test verb (0: not on this build)
    uint32_t gameOrder, catalog, catStockAt;              // the station's order and its catalog (0: the kit's F6 menu)
    const char *hFoot, *hRing, *hPut, *hSpawn, *hCentre, *hRot, *hFree, *hStation, *hBeside, *hFootMode, *hPlaceAt, *hGround;
    const char *hFindMine, *hSendCheck, *hSendBack, *hOwn, *hSetFind, *hUnlink, *hStrDtor, *hRoom, *hOwnSet, *hOwnCount;
    const char *hOrder, *hCatalog, *hCatStock;
};
const Build kD688 = { "d688fe6ae923",
    0x15290, 0x1567C, 0x15734, 0x151C0, 0x16EBC, 0x11770, 0x12498, 0x15680, 0x1373C, 0x11788, 0x159D0, 0x159E8, 0xEF0,
    0xC0C880, 0xC0E0D0, 0xC1E930, 0xF72420, 0x19D4260, 0x19D4380, 0x1B16DE0, 0xC0E340, 0xC0E860, 0xC1CC02, 0xC1CC37,
    0xBD9200, 0xE2F130, 0xBDC6B0,
    0xC158B0, 0xF64520, 0xF838F0, 0xC11CB0, 0x11F0C40, 0x1B08AF0, 0x1ACEA50, 0, 0, 0,
    0, 0xC138C0, 0xC09220, 0xC108F0,
    0xC73B10, 0x448060, 0x44815C,
    "4157415641554154555756534881ec38", "4154555756534881ecb0000000", "555756534881ece8000000",
    "4157415641554154555756534881ec28", "56534883ec58", "4883ec78", "e9dbffffff", "4154555756534883ec10",
    "5756534881ecb0000000", "4883ec384989ca83b98056010002", "4157415641554154555756534881ec68", "c5d857e4448b81982b0000",
    "4157415641554154555756534883ec68", "534883ec30488b8198520100", "555756534883ec484889d7",
    "4157415641554154555756534881ec48010000", "41554154555756534883ec28488b7110", "534c8b51104c8b49184989cb",
    "488b014883c1104839c8", nullptr, nullptr, nullptr,
    "555756534883ec684889cb4889d680b970170100", "4157415641554154555756534883ec580fb605", "41b8" };
// game 0.2.0 (6567e33bb70c, staging 2026-12-08): the site's fields moved +0x60..+0x640 from d688, the send-back
// was rewritten (same arguments and answers)
const Build k6567 = { "6567e33bb70c",
    0x158A0, 0x15C8C, 0x15D54, 0x157D0, 0x174FC, 0x117D0, 0x12888, 0x15C90, 0x13A30, 0x117E8, 0x15FF0, 0x16008, 0xEF0,
    0xC29140, 0xC2A990, 0xC3C690, 0xF92DF0, 0x1A00AE0, 0x1A00C00, 0x1B444E0, 0xC2AC00, 0xC2B120, 0xC39972, 0xC399A7,
    0xBF4E80, 0xE85FB0, 0xBF87D0,
    0xC32170, 0xF8E400, 0xFA4330, 0xC2E570, 0x12150B0, 0x1B363B0, 0x1AFC710, 0, 0, 0,
    0, 0xC30180, 0xC25B00, 0xC2D1B0,
    0xC91300, 0x459CE0, 0x459DDC,
    "4157415641554154555756534881ec38", "4154555756534881ecb0000000", "555756534881ece8000000",
    "4157415641554154555756534881ec28", "56534883ec58", "4883ec78", "e9dbffffff", "4154555756534883ec10",
    "5756534881ecb0000000", "4883ec384989ca83b9905c010002", "4157415641554154555756534881ec78020000", "c5d857e4448b81582c0000",
    "4157415641554154555756534881ec88000000", "534883ec30488b81a8580100", "5756534883ec40c5f8117424304889d7",
    "4157415641554154555756534881ec48010000", "41554154555756534883ec28488b7110", "534c8b51104c8b49184989cb",
    "488b014883c1104839c8", nullptr, nullptr, nullptr,
    "555756534883ec684889cb4889d680b9d0170100", "4157415641554154555756534883ec580fb605", "41b8" };
// game 0.2.0 (48a77946f76f, staging 2026-12-09): the site's fields moved -0x150..-0x220 from 6567, machine fields
// +0x200 (heading 0xEF0 -> 0x10F0); mapped with port_tools (fnpair/offpair), checked by chk_6567.py
const Build k48a7 = { "48a77946f76f",
    0x15750, 0x15B3C, 0x15BF4, 0x15680, 0x17384, 0x115B0, 0x12630, 0x15B40, 0x138E0, 0x115C8, 0x15E90, 0x15EA8, 0x10F0,
    0xC4BD40, 0xC4D590, 0xC5E170, 0xFB1180, 0x1A0EEC0, 0x1A0EFE0, 0x1B55120, 0xC4D800, 0xC4DD20, 0xC5C432, 0xC5C467,
    0xC17D40, 0xEA3810, 0xC1B690,
    0xC54D70, 0xFAC3A0, 0xFC1F70, 0xC51170, 0x122A170, 0x1B46EF0, 0x1B0CC70, 0, 0, 0,
    0, 0xC52D80, 0xC489A0, 0xC4FDB0,
    0xCB2DC0, 0x48BB10, 0x48BC0C,
    "4157415641554154555756534881ec38", "4154555756534881ecb0000000", "555756534881ece8000000",
    "4157415641554154555756534881ec28", "56534883ec58", "4883ec78", "e9dbffffff", "4154555756534883ec10",
    "5756534881ecb0000000", "4883ec384989ca83b9405b010002", "4157415641554154555756534881ec68020000", "c5d857e4448b81382c0000",
    "4157415641554154555756534883ec68c5f811", "534883ec30488b8158570100", "5756534883ec40c5f8117424304889d7",
    "4157415641554154555756534881ec48010000", "41554154555756534883ec28488b7110", "534c8b51104c8b49184989cb",
    "488b014883c1104839c8", nullptr, nullptr, nullptr,
    "555756534883ec684889cb4889d680b9b0150100", "4157415641554154555756534883ec580fb605", "41b8" };
// game 0.2.0 (5c25db8fe242, staging 2026-12-10): site fields +0x20 from 48a7, machine fields the same; mapped with
// port_tools (fnpair/offpair/port_5c25.py), checked by chk_6567.py
const Build k5c25 = { "5c25db8fe242",
    0x15770, 0x15B5C, 0x15C14, 0x156A0, 0x173A4, 0x115D0, 0x12650, 0x15B60, 0x13900, 0x115E8, 0x15EB0, 0x15EC8, 0x10F0,
    0xC86040, 0xC87890, 0xC99690, 0xFEB980, 0x1A4E500, 0x1A4E620, 0x1B95CE0, 0xC87B00, 0xC88020, 0xC96972, 0xC969A7,
    0xC51E00, 0xEDE190, 0xC55750,
    0xC8F0B0, 0xFE6BA0, 0xFFC6F0, 0xC8B470, 0x126C530, 0x1B86D70, 0x1B4CA70, 0, 0, 0,
    0, 0xC8D080, 0xC82B60, 0xC8A0B0,
    0xCED7D0, 0x4C2D50, 0x4C2E4C,
    "4157415641554154555756534881ec38", "4154555756534881ecb0000000", "555756534881ece8000000",
    "4157415641554154555756534881ec28", "56534883ec58", "4883ec78", "e9dbffffff", "4154555756534883ec10",
    "5756534881ecb0000000", "4883ec384989ca83b9605b010002", "4157415641554154555756534881ec68020000", "c5d857e4448b81582c0000",
    "4157415641554154555756534881ec88000000", "534883ec30488b8178570100", "5756534883ec40c5f8117424304889d7",
    "4157415641554154555756534881ec48010000", "41554154555756534883ec28488b7110", "534c8b51104c8b49184989cb",
    "488b014883c1104839c8", nullptr, nullptr, nullptr,
    "555756534883ec684889cb4889d680b9d0150100", "4157415641554154555756534883ec580fb605", "41b8" };
const Build k4b79 = { "4b79ec0bbdee",
    0x15790, 0x15B7C, 0x15C34, 0x156C0, 0x173C4, 0x115F0, 0x12670, 0x15B80, 0x13920, 0x11608, 0x15ED0, 0x15EE8, 0x1110,
    0xC91900, 0xC93150, 0xCA4F50, 0xFF8D00, 0x1A5F040, 0x1A5F160, 0x1BA5AE0, 0xC933C0, 0xC938E0, 0xCA2232, 0xCA2267,
    0xC5E0A0, 0xEEB450, 0xC619F0,
    0xC9A970, 0xFF3F20, 0x1009A70, 0xC96D30, 0x127AE30, 0x1B98730, 0x1B5E430, 0, 0, 0,
    0, 0xC98940, 0xC8E440, 0xC95970,
    0xCF90D0, 0x4D1850, 0x4D194C,
    "4157415641554154555756534881ec38", "4154555756534881ecb0000000", "555756534881ece8000000",
    "4157415641554154555756534881ec28", "56534883ec58", "4883ec78", "e9dbffffff", "4154555756534883ec10",
    "5756534881ecb0000000", "4883ec384989ca83b9805b010002", "4157415641554154555756534881ec68020000", "c5d857e4448b81582c0000",
    "4157415641554154555756534881ec88000000", "534883ec30488b8198570100", "5756534883ec40c5f8117424304889d7",
    "4157415641554154555756534881ec48010000", "41554154555756534883ec28488b7110", "534c8b51104c8b49184989cb",
    "488b014883c1104839c8", nullptr, nullptr, nullptr,
    "555756534883ec684889cb4889d680b9f0150100", "4157415641554154555756534883ec580fb605", "41b8" };
// Staging2 0.2.0, Steam build 27345207.
const Build k3c34 = { "3c3449b46d64",
    0x15110, 0x154EC, 0x155B4, 0x15040, 0x16D44, 0x10F70, 0x11FF0, 0x154F0, 0x132A0, 0x10F88, 0x15850, 0x15868, 0x1110,
    0xCED6C0, 0xCEEF10, 0xD00050, 0x1055A40, 0x1AC7640, 0x1AC7760, 0x1C0DBE0, 0xCEF180, 0xCEF6A0, 0xCFD332, 0xCFD367,
    0xCB9FA0, 0xF473B0, 0xCBD8F0,
    0xCF6770, 0x1050C60, 0x1066A70, 0xCF2B30, 0x12E1D30, 0x1C00330, 0x1BC6FB0, 0, 0, 0,
    0, 0xCF4740, 0xCEA580, 0xCF1770,
    0xD54FD0, 0x50BD60, 0x50BEE1,
    "4157415641554154555756534881ec38", "4154555756534881ecb0000000", "555756534881ece8000000",
    "4157415641554154555756534881ec28", "56534883ec58", "4883ec78", "e9dbffffff", "4154555756534883ec10",
    "5756534881ecb0000000", "4883ec384989ca83b9f054010002", "4157415641554154555756534881ec68020000", "c5d857e4448b81582c0000",
    "4157415641554154555756534881ec88000000", "534883ec30488b8118510100", "5756534883ec40c5f8117424304889d7",
    "4157415641554154555756534881ec48010000", "41554154555756534883ec28488b7110", "534c8b51104c8b49184989cb",
    "488b014883c1104839c8", nullptr, nullptr, nullptr,
    "555756534883ec684889cb4889d680b9700f0100", "4157415641554154555756534881ec58010000", "41b8" };
// Public 0.2.0, Steam build 27366926.
const Build k25c7 = { "25c710534b58",
    0x15110, 0x154EC, 0x155B4, 0x15040, 0x16D44, 0x10F70, 0x11FF0, 0x154F0, 0x132A0, 0x10F88, 0x15850, 0x15868, 0x1110,
    0xCED700, 0xCEEF50, 0xD00090, 0x1055A80, 0x1AC8200, 0x1AC8320, 0x1C0E7A0, 0xCEF1C0, 0xCEF6E0, 0xCFD372, 0xCFD3A7,
    0xCB9FE0, 0xF473F0, 0xCBD930,
    0xCF67B0, 0x1050CA0, 0x1066AB0, 0xCF2B70, 0x12E28B0, 0x1C00EF0, 0x1BC7B70, 0, 0, 0,
    0, 0xCF4780, 0xCEA5C0, 0xCF17B0,
    0xD55010, 0x50BD60, 0x50BEE1,
    "4157415641554154555756534881ec38", "4154555756534881ecb0000000", "555756534881ece8000000",
    "4157415641554154555756534881ec28", "56534883ec58", "4883ec78", "e9dbffffff", "4154555756534883ec10",
    "5756534881ecb0000000", "4883ec384989ca83b9f054010002", "4157415641554154555756534881ec68020000", "c5d857e4448b81582c0000",
    "4157415641554154555756534881ec88000000", "534883ec30488b8118510100", "5756534883ec40c5f8117424304889d7",
    "4157415641554154555756534881ec48010000", "41554154555756534883ec28488b7110", "534c8b51104c8b49184989cb",
    "488b014883c1104839c8", nullptr, nullptr, nullptr,
    "555756534883ec684889cb4889d680b9700f0100", "4157415641554154555756534881ec58010000", "41b8" };
const Build* const kLightBuilds[] = { &kD688, &k6567, &k48a7, &k5c25, &k4b79, &k3c34, &k25c7 };
const Build* B = &kD688;
uint8_t* g_ib = nullptr;
bool Is(uint32_t rva, const char* hex) {                  // the bytes at rva are hex (no rva or no hex: false)
    if (!rva || !hex || !g_ib) return false;
    for (size_t i = 0; hex[2 * i] && hex[2 * i + 1]; i++) {
        unsigned v = 0; sscanf_s(hex + 2 * i, "%2x", &v);
        if (g_ib[rva + i] != (uint8_t)v) return false;
    }
    return true;
}

uint64_t Count(uintptr_t s) { uintptr_t b = At<uintptr_t>(s + B->mach), e = At<uintptr_t>(s + B->mach + 8); return b && e > b ? (e - b) / 8 : 0; }
uintptr_t Mach(uintptr_t s, uint64_t n) { return n < Count(s) ? At<uintptr_t>(At<uintptr_t>(s + B->mach) + n * 8) : 0; }
std::string Name(uintptr_t m) {
    GStr g = At<GStr>(m + 8);
    return g.p && g.n < 256 ? std::string(g.p, (size_t)g.n) : std::string();
}
uint32_t Tick(uintptr_t s) { return At<uint32_t>(s + B->tick); }
// On foot as the game's bring sees it (0xCD1C10 refuses "step out of the seat first" otherwise): a figure in the
// avatar deque, and 0xC94740 (site) -> true, which is control mode +0x152F0 == 2 with the figure the one controlled.
// The figure stays in the deque while you sit in a machine, so the deque alone is not enough.
using FootModeFn = bool (*)(uintptr_t site);
FootModeFn FootMode = nullptr;
bool OnFoot(uintptr_t s) {
    uintptr_t d = At<uintptr_t>(s + B->avatars);
    if (!d || At<uintptr_t>(d + 0x10) == At<uintptr_t>(d + 0x30)) return false;
    return FootMode ? FootMode(s) : At<int32_t>(s + B->control) == 2;
}

struct Footprint {                  // what 0xCA7D40 fills in
    float e[4]; uint64_t pad; uint8_t* vb; uint8_t* ve; uint8_t* vc;
    ~Footprint() { if (vb) Free(vb, (uint64_t)(vc - vb)); }
    float Radius() const { return std::sqrt(std::max(e[0] * e[0], e[1] * e[1]) + std::max(e[2] * e[2], e[3] * e[3])); }
};
bool GetFoot(uintptr_t s, uint64_t n, Footprint& f) {
    memset(&f, 0, sizeof f);
    return Mach(s, n) && Foot(s, n, 0, &f);
}

// who things are brought to: the figure on foot, or the machine you sit in
struct Ref { uint64_t n = 0; uintptr_t m = 0; double x = 0, z = 0; float yaw = 0; bool seated = false; };
bool GetRef(uintptr_t s, Ref& r) {
    uint64_t cnt = Count(s);
    if (OnFoot(s)) {
        int64_t n = (int64_t)At<int32_t>(s + B->player) + At<int64_t>(s + B->walkers);
        uintptr_t m = n >= 0 && (uint64_t)n < cnt ? Mach(s, (uint64_t)n) : 0;
        if (!m) {                                         // the first figure on foot
            uintptr_t first = At<uintptr_t>(At<uintptr_t>(s + B->avatars) + 0x10);
            for (uint64_t i = 0; i < cnt && !m; i++) if (Mach(s, i) == first) { m = first; n = (int64_t)i; }
        }
        if (!m) return false;
        r.n = (uint64_t)n; r.m = m; r.seated = false; r.yaw = At<float>(m + B->heading);
    } else {
        int32_t seat = At<int32_t>(s + B->seat);
        if (seat < 0 || (uint64_t)seat >= cnt || !Mach(s, (uint64_t)seat)) return false;
        r.n = (uint64_t)seat; r.m = Mach(s, r.n); r.seated = true;
        alignas(16) float q[4];
        Rot(q, r.m);                                     // its forward (+z) in the world, as a heading (x = sin, z = cos)
        float fx = 2 * (q[0] * q[2] + q[3] * q[1]), fz = 1 - 2 * (q[0] * q[0] + q[1] * q[1]);
        r.yaw = (fx * fx + fz * fz > 1e-6f) ? std::atan2(fx, fz) : 0.0f;
    }
    alignas(32) double c[4];
    if (r.seated) (*(void* (***)(double*, uintptr_t))r.m)[ml::PosSlot()](c, r.m);   // a machine's position (vtable, ml::PosSlot)
    else Centre(c, r.m);                                                     // the figure's centre (0x19C9B60 is the figure's)
    r.x = c[0]; r.z = c[2];
    return std::isfinite(r.x) && std::isfinite(r.z) && std::isfinite(r.yaw);
}

// the nearest free, flat, dry spot around ref for machine n, then the game's put-down there
bool NotMine(uintptr_t s, uint64_t n);
bool PutNear(uintptr_t s, uint64_t n, const Ref& ref, float& ox, float& oz) {
    if (NotMine(s, n)) return false;
    Footprint f;
    if (!GetFoot(s, n, f)) return false;
    float r0 = f.Radius() + 1.5f;                          // as the game's own bring
    if (ref.seated) { Footprint v; if (GetFoot(s, ref.n, v)) r0 += v.Radius(); }
    float reach = At<float>(s + B->reach);
    if (!(reach >= 5.0f && reach <= 500.0f)) reach = 40.0f;
    float rmax = std::max(reach, r0 + 20.0f);
    float off = ref.seated ? kPi / 2 : 0.0f;               // seated: beside the machine, not in its way
    if (!Ring(s, &f, (float)ref.x, (float)ref.z, ref.yaw, off, r0, rmax, &ox, &oz, 1)) return false;
    float p[3] = { ox, oz, ref.yaw };
    return Put(s, n, 0, p, 1);
}

// in a session each machine is simulated by one game (its driver's, the host's when nobody drives it) and its state
// streams from there: a put-down on another game is undone by the next state, so only that game moves it
bool NotMine(uintptr_t s, uint64_t n) {
    if (net::SimulatedHere(s, n)) return false;
    static uint32_t toldAt = 0;
    if (Tick(s) - toldAt > 60 * 10) {
        toldAt = Tick(s);
        Log("kit: %s not moved: player %d's game simulates it in this session, only that game moves it",
            Name(Mach(s, n)).c_str(), net::Simulator(s, n));
    }
    return true;
}
// a guest's game does not write what the host's game owns (who owns which machine, the board's list): the host's
// game sets it and tells every player
bool GuestSkips(uintptr_t s, const char* what) {
    if (net::IsHost(s)) return false;
    static uint32_t toldAt = 0;
    if (Tick(s) - toldAt > 60 * 10) { toldAt = Tick(s); Log("kit: %s left to the host's game (this game is a guest)", what); }
    return true;
}
// the game's spawn beside the player (the shop's, 0xC35310 on 6567): (site, const string& row, string* why or null,
// bool) -> -1 refused, -2 asked of the host (a guest), else spawned and told to every player (the host). The game
// puts it beside you and makes it yours. In a session the kit's own spawn (the raw factory) would add a machine on
// this game alone, so the spawner uses this one there.
struct NStr { const char* p; uint64_t n; char buf[16]; };   // the game's std::string (libstdc++)
using NativeBesideFn = int (*)(uintptr_t site, const NStr* row, void* why, uint32_t flag);
int NativeBeside(uintptr_t s, const char* row, char* out, size_t n) {
    const uint32_t rva = net::SpawnBesideRva();
    if (!rva || !g_ib) { snprintf(out, n, "this game build has no spawn for sessions"); return -1; }
    NStr r{}; r.n = strlen(row);
    if (r.n < sizeof r.buf) { memcpy(r.buf, row, r.n + 1); r.p = r.buf; } else r.p = row;
    int k = ((NativeBesideFn)(g_ib + rva))(s, &r, nullptr, 0);
    Log("kit: %s spawned beside you by the game's own spawn: %d", row, k);
    if (k == -2) { snprintf(out, n, "asked the host for it"); return 1; }
    if (k < 0) { snprintf(out, n, "the game would not spawn it (step out of the seat, or the game's log says why)"); return -1; }
    snprintf(out, n, "brought beside you");
    return 1;
}

// a delivery made while seated: the machine comes to the station, then here
SRWLOCK g_lock = SRWLOCK_INIT;
struct Pending { bool on = false; bool seated = true; std::string row; uint64_t seat = 0; uint32_t until = 0; std::vector<uintptr_t> before; };
Pending g_pend;
uint32_t g_flagUntil = 0;

bool Known(const std::vector<uintptr_t>& v, uintptr_t m) { return std::find(v.begin(), v.end(), m) != v.end(); }
bool IsRow(const std::string& nm, const std::string& row) {   // row, or row_<number> (a second one of it)
    if (nm.compare(0, row.size(), row) != 0) return false;
    if (nm.size() == row.size()) return true;
    if (nm[row.size()] != '_' || nm.size() == row.size() + 1) return false;
    for (size_t i = row.size() + 1; i < nm.size(); i++) if (nm[i] < '0' || nm[i] > '9') return false;
    return true;
}

void TickBody(uintptr_t s) {
    bool underWay = At<uint8_t>(s + B->order) != 0;
    if (*g_flag && (!underWay || (int32_t)(Tick(s) - g_flagUntil) > 0)) *g_flag = 0;
    AcquireSRWLockExclusive(&g_lock);
    Pending p = g_pend;
    ReleaseSRWLockExclusive(&g_lock);
    if (!p.on) return;
    uint64_t found = UINT64_MAX;
    for (uint64_t i = 0, c = Count(s); i < c; i++) {
        uintptr_t m = Mach(s, i);
        if (!m || Known(p.before, m)) continue;
        std::string nm = Name(m);
        if (nm.compare(0, 10, "delivered_") == 0) nm.erase(0, 10);   // the game's station names some deliveries so
        if (IsRow(nm, p.row)) { found = i; break; }
    }
    bool done = true;
    if (found != UINT64_MAX) {
        Ref ref; float ox = 0, oz = 0;
        bool ok = GetRef(s, ref) && ref.seated == p.seated && PutNear(s, found, ref, ox, oz);
        if (ok) Log("kit: %s put down %s at (%.1f, %.1f)", Name(Mach(s, found)).c_str(), p.seated ? ("beside " + Name(ref.m)).c_str() : "next to you", ox, oz);
        else Log("kit: %s stays at the station: no free spot %s", Name(Mach(s, found)).c_str(),
                 p.seated ? "beside your machine (or you got out)" : "next to you (or you got in a machine)");
    } else if (!underWay || (int32_t)(Tick(s) - p.until) > 0) {
        Log("kit: %s did not come (the order was refused or ended); nothing to put beside your machine", p.row.c_str());
    } else done = false;
    if (done) { AcquireSRWLockExclusive(&g_lock); g_pend.on = false; ReleaseSRWLockExclusive(&g_lock); }
}

uint32_t BeforeOrderBody(uintptr_t s, const char* row, uint32_t flags) {
    if ((flags >> 16) & 0xFF) return flags;                // "Spawn at station": the game's way
    const bool foot = OnFoot(s);
    if (foot && g_flag != &g_noFlag) {                     // the game's bring, without the station and delivery area
        *g_flag = 1; g_flagUntil = Tick(s) + 60 * 30;
        return flags;
    }
    // seated, or on foot on a build without the kit's bring flag (staging): to the station, then next to you
    Ref ref;
    if (!GetRef(s, ref)) return flags;                     // the game says why
    Pending p;
    p.on = true; p.seated = !foot; p.row = row; p.seat = ref.n; p.until = Tick(s) + 60 * 30;
    for (uint64_t i = 0, c = Count(s); i < c; i++) if (uintptr_t m = Mach(s, i)) p.before.push_back(m);
    AcquireSRWLockExclusive(&g_lock); g_pend = std::move(p); ReleaseSRWLockExclusive(&g_lock);
    if (foot) Log("kit: %s ordered on foot: it comes to the station, then next to you", row);
    else Log("kit: %s ordered from the seat of %s: it comes to the station, then beside you", row, Name(ref.m).c_str());
    return foot ? flags : flags | 0x10000u;               // seated: to the station (the game brings only to one on foot)
}

void SpawnRaw(void* res, uintptr_t s, void* req) { Spawn(res, s, req); }

// a trailer of a mod from the F6 menu: its stock class (cls) named <row>_<tick>, put down next to you or beside
// your machine. The trailer factory hook picks the mod's spec by that name.

// ---- a command file for setting up scenes (tests, screenshots): <game>\mods\kit_cmd.txt, read on the game thread
// about twice a second while in a site, then renamed to kit_cmd.done. One command a line:
//   dump                              every machine: number, name, position
//   put <name> <x> <z> <heading>      the game's put-down (ground height, attachments follow)
//   place <name> <x> <y> <z> <yaw>    the game's PlaceMachineAt 0xEB5C90 (exact height; yaw as that function takes it, deg)
//   spawn <kind> <name> <x> <z>       a machine of a stock kind named <name> (a trailer named lowboy_N gets the mod's spec)
//                                     A mod trailer goes by its stock class: "spawn bale_trailer lowboy_1". A trailer
//                                     row's own name as the kind goes as its stock class too (KitSpawnFix, kit.cpp).
//   ground <x> <z>                    the ground height there
//   peek <name> <hex offset> [n]      n bytes (up to 64) of the machine object, for tests
//   antitip [on|off|log|set db0 db1 kp amax fade0 fade1|loadk <k>|heavyk <k>|kick <name> <rad/s>]   the roll help
//                                     (kit_stable.cpp; loadk: how much the load counts, heavyk: the bed's load mass)
//   antitip fill <name> <material> <m3> [floor top]   the game's bed fill (a trailer's floor and top: its spec's)
//   antitip where <name>              position, lean, pitch and m3 aboard
using PlaceAtFn = void (*)(uintptr_t site, uint64_t n, const double* pos, float yaw, void* opt);
using GroundFn = float (*)(uintptr_t site, float x, float z);
PlaceAtFn PlaceAt; GroundFn Ground;
bool g_cmdOk = false;
uint32_t g_cmdNext = 0;
std::string g_cmdPath;

uint64_t ByName(uintptr_t s, const char* nm) {
    for (uint64_t i = 0, c = Count(s); i < c; i++) if (uintptr_t m = Mach(s, i); m && Name(m) == nm) return i;
    return UINT64_MAX;
}
bool SafeName(uintptr_t m, char* out, size_t n) {
    __try { GStr g = At<GStr>(m + 8); if (!g.p || g.n >= n) return false; memcpy(out, g.p, (size_t)g.n); out[g.n] = 0; return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// any machine's position: its vtable slot 22 (0xB0; 23 on 5c25, 24 on 4b79, 28 on 3c34, ml::PosSlot), as the trainer reads it (0x19C9B60 is the figure's own centre)
using PosFn = void* (*)(double* out, uintptr_t m);
bool SafeCentre(uintptr_t m, double* c) {
    __try { (*(PosFn**)m)[ml::PosSlot()](c, m); return std::isfinite(c[0]) && std::isfinite(c[2]); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void OwnersLog(uintptr_t s, uint64_t i, const char* row);
// the game's per-machine checks of 0xCCDF30: 0xCC20F0 (site, i) a machine; 0xCC9E10 (site, i) -> its row (string*);
// 0xCCD4C0 (site, player, i) must be true; 0xCC2960 (site, player, i) must be false
void WhyOne(uintptr_t s, uint64_t i, int player, char* row, int* a, int* b, int* d) {
    using P2 = bool (*)(uintptr_t, uint64_t);
    using P3 = bool (*)(uintptr_t, int, uint64_t);
    using Str = const GStr* (*)(uintptr_t, uint64_t);
    uint8_t* ib = g_ib;
    if (B->isMach) __try { *a = ((P2)(ib + B->isMach))(s, i); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    if (B->rowof) __try {
        const GStr* g = ((Str)(ib + B->rowof))(s, i);
        if (g && g->n < 63) { memcpy(row, g->p, g->n); row[g->n] = 0; }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    if (B->mineOk) __try { *b = ((P3)(ib + B->mineOk))(s, player, i); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    if (B->notOther) __try { *d = ((P3)(ib + B->notOther))(s, player, i); } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
void RunCmd(uintptr_t s, const char* line) {
    char op[16] = "", a[64] = "", b[64] = "";
    float x = 0, y = 0, z = 0, w = 0;
    if (sscanf_s(line, "%15s", op, (unsigned)sizeof op) != 1 || op[0] == '#') return;
    if (!strcmp(op, "owners")) { OwnersLog(s, UINT64_MAX, nullptr); return; }
    if (!strcmp(op, "why")) {                            // the game's checks in its "which is yours" (0xCCDF30), per machine
        const int player = At<int>(s + B->player);
        int* seat = At<int*>(s + B->player + 4);
        for (uint64_t i = 0, c = Count(s); i < c; i++) {
            uintptr_t m = Mach(s, i); if (!m) continue;
            int a = -1, b = -1, d = -1; char r[64] = "?";
            WhyOne(s, i, player, r, &a, &b, &d);
            Log("cmd: why %3llu %-22s row '%s' machine %d ccd4c0 %d cc2960 %d seat %d", (unsigned long long)i, Name(m).c_str(),
                r, a, b, d, seat ? seat[i] : -9);
        }
        return;
    }
    if (!strcmp(op, "dump")) {
        Log("cmd: dump, tick %u, seat %d, %llu machines", Tick(s), At<int32_t>(s + B->seat), (unsigned long long)Count(s));
        for (uint64_t i = 0, c = Count(s); i < c; i++) {
            uintptr_t m = Mach(s, i); if (!m) continue;
            std::string nm; char nb[64] = "?";
            if (SafeName(m, nb, sizeof nb)) nm = nb;
            alignas(32) double ctr[4] = {};
            bool okc = SafeCentre(m, ctr);
            Log("cmd:   %3llu %-24s %s(%.2f, %.2f, %.2f)", (unsigned long long)i, nb, okc ? "" : "?", ctr[0], ctr[1], ctr[2]);
        }
    } else if (!strcmp(op, "put") && sscanf_s(line, "%*s %63s %f %f %f", a, (unsigned)sizeof a, &x, &z, &w) == 4) {
        uint64_t n = ByName(s, a);
        if (n == UINT64_MAX) { Log("cmd: put: no machine %s", a); return; }
        float p[3] = { x, z, w * kPi / 180.0f };
        bool ok = Put(s, n, 0, p, 1);
        Log("cmd: put %s at (%.2f, %.2f) heading %.1f: %s", a, x, z, w, ok ? "done" : "refused");
    } else if (!strcmp(op, "place") && sscanf_s(line, "%*s %63s %f %f %f %f", a, (unsigned)sizeof a, &x, &y, &z, &w) == 5) {
        uint64_t n = ByName(s, a);
        if (n == UINT64_MAX) { Log("cmd: place: no machine %s", a); return; }
        alignas(32) double pos[4] = { x, y, z, z };
        PlaceAt(s, n, pos, w * kPi / 180.0f, nullptr);
        Log("cmd: placed %s at (%.2f, %.2f, %.2f) yaw %.1f", a, x, y, z, w);
    } else if (!strcmp(op, "spawn") && sscanf_s(line, "%*s %63s %63s %f %f", a, (unsigned)sizeof a, b, (unsigned)sizeof b, &x, &z) == 4) {
        size_t al = strlen(a), bl = strlen(b);
        if (al > 15 || bl > 15) { Log("cmd: spawn: names up to 15 letters"); return; }
        alignas(16) uint8_t req[0x100] = {};
        alignas(16) uint8_t res[0x200] = {};
        *(uint8_t**)(req + 0x08) = req + 0x18; *(uint64_t*)(req + 0x10) = al; memcpy(req + 0x18, a, al + 1);
        *(float*)(req + 0x28) = x; *(float*)(req + 0x2C) = z;
        *(uint8_t**)(req + 0x38) = req + 0x48; *(uint64_t*)(req + 0x40) = bl; memcpy(req + 0x48, b, bl + 1);
        req[0x70] = 2;
        SpawnRaw(res, s, req);
        Log("cmd: spawn %s named %s at (%.2f, %.2f): %s", a, b, x, z, ByName(s, b) != UINT64_MAX ? "there" : "refused");
    } else if (!strcmp(op, "peek") && sscanf_s(line, "%*s %63s %63s", a, (unsigned)sizeof a, b, (unsigned)sizeof b) == 2) {
        uint64_t n = ByName(s, a);
        if (n == UINT64_MAX) { Log("cmd: peek: no machine %s", a); return; }
        unsigned off = 0, len = 16;
        if (sscanf_s(b, "%x", &off) != 1) return;
        sscanf_s(line, "%*s %*s %*s %u", &len);
        if (len > 64) len = 64;
        uintptr_t m = Mach(s, n);
        char hex[64 * 3 + 1] = ""; float f = 0;
        for (unsigned i = 0; i < len; i++) snprintf(hex + i * 3, 4, "%02x ", At<uint8_t>(m + off + i));
        memcpy(&f, (const void*)(m + off), 4);
        Log("cmd: peek %s (%p) +0x%X: %s(float %.3f)", a, (void*)m, off, hex, f);
    } else if (!strcmp(op, "ground") && sscanf_s(line, "%*s %f %f", &x, &z) == 2) {
        Log("cmd: ground at (%.2f, %.2f) is %.3f", x, z, Ground(s, x, z));
    } else Log("cmd: not understood: %s", line);
}
void RunCmdSafe(uintptr_t s, const char* l) {
    __try { RunCmd(s, l); } __except (EXCEPTION_EXECUTE_HANDLER) { Log("cmd: failed: %s", l); }
}
void CmdTick(uintptr_t s) {
    if (!cfg::ModderMode() || !g_cmdOk) return;
    if ((int32_t)(g_cmdNext - Tick(s)) > 30) g_cmdNext = Tick(s);    // a new site: its tick count starts again
    if ((int32_t)(Tick(s) - g_cmdNext) < 0) return;
    g_cmdNext = Tick(s) + 30;
    FILE* f = nullptr;
    if (fopen_s(&f, g_cmdPath.c_str(), "rb") || !f) return;
    std::vector<std::string> lines; char buf[256];
    while (fgets(buf, sizeof buf, f)) { buf[strcspn(buf, "\r\n")] = 0; if (buf[0]) lines.push_back(buf); }
    fclose(f);
    std::string done = g_cmdPath.substr(0, g_cmdPath.size() - 3) + "done";
    DeleteFileA(done.c_str()); MoveFileA(g_cmdPath.c_str(), done.c_str());
    for (auto& l : lines) RunCmdSafe(s, l.c_str());
}

// ---- why an order brought nothing, for the spawner (it says so instead of "on its way")
// The spawn's room check 0x101A8F0 (site, const string& kind) -> "this site has no room for another bucket" (bed,
// hopper) or null: a site holds 16 buckets and beds (loaders, excavators, trucks, tippers, trailers, hoppers).
using RoomFn = const char* (*)(uintptr_t site, const GStr* kind);
RoomFn Room = nullptr;
const char* RoomSafe(uintptr_t s, const char* cls) {
    if (!Room || !cls || !*cls) return nullptr;
    GStr g{ cls, strlen(cls) };
    __try { return Room(s, &g); } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
// one of yours of this row out on the site: delivered_row first (a bought attachment), then row or row_N
uint64_t FindOwned(uintptr_t s, const char* row) {
    std::string r = row, d = std::string("delivered_") + row;
    uint64_t c = Count(s), hit = UINT64_MAX;
    for (uint64_t i = 0; i < c; i++) {
        uintptr_t m = Mach(s, i); if (!m) continue;
        std::string nm = Name(m);
        if (nm == d) return i;
        if (hit == UINT64_MAX && IsRow(nm, r)) hit = i;
    }
    return hit;
}
// a pointer to target among obj's first 0x2000 bytes
bool HasPtr(uintptr_t obj, uintptr_t target) {
    __try { for (size_t o = 0; o < 0x2000; o += 8) if (At<uintptr_t>(obj + o) == target) return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
    return false;
}
// an attachment on a machine (a bucket on a loader, a box on a hook truck): the two point at each other
bool OnAMachine(uintptr_t s, uintptr_t m) {
    for (uint64_t i = 0, c = Count(s); i < c; i++) {
        uintptr_t x = Mach(s, i);
        if (x && x != m && HasPtr(x, m) && HasPtr(m, x)) return true;
    }
    return false;
}
// An order that brought nothing. kind 0 a machine, 1 an attachment (the game keeps one of each of yours: when yours
// is out on the site, bring that one to you), 2 a trailer or loose box (any number).
// d688fe6ae923: rows the station lists that the game itself never spawns ("this machine cannot be spawned" in its log)
bool GameNeverSpawns(const char* row) {
    static const char* const k[] = { "bandvagn", "trailer", "bucket", "plow", "forks", "jib" };
    if (!g_lightBuild || !row) return false;
    for (const char* r : k) if (!strcmp(row, r)) return true;
    return false;
}
void NothingBody(uintptr_t s, const char* row, const char* cls, int kind, char* out, size_t n) {
    if (GameNeverSpawns(row)) { snprintf(out, n, "the game cannot spawn this one on this build (only buy or find it)"); return; }
    if (RoomSafe(s, cls)) { snprintf(out, n, "no room, the site has its 16 buckets and beds"); return; }
    // seated: the game sends nothing to you in a machine ("step out of the seat first", only in its log)
    if (!OnFoot(s) && (kind == 2 || FindOwned(s, row) == UINT64_MAX)) { Ref r; if (GetRef(s, r) && r.seated) { snprintf(out, n, "get out of the machine first (the game only brings it to you on foot)"); return; } }
    if (kind == 2) return;
    uint64_t i = FindOwned(s, row);
    if (i == UINT64_MAX && OnFoot(s) && ByName(s, row) != UINT64_MAX) {
        // the game hands over the site's own one of the row instead of sending another ("found: ... quietly")
        snprintf(out, n, "the site's own one is here already: the game sends no second one");
        return;
    }
    if (i == UINT64_MAX) {
        // seated, the order goes through the forward station; a site without one needs you on foot
        alignas(32) double at[4] = {};
        Ref r;
        if (!OnFoot(s) && Station && GetRef(s, r)) { at[0] = r.x; at[2] = r.z; if (!Station(s, at, 0)) snprintf(out, n, "get out of the machine first (this site has no forward station)"); }
        return;
    }
    uintptr_t m = Mach(s, i);
    Ref ref;
    if (!GetRef(s, ref)) { snprintf(out, n, "yours is on the site already"); return; }
    alignas(32) double ctr[4] = {};
    double dist = SafeCentre(m, ctr) ? std::hypot(ctr[0] - ref.x, ctr[2] - ref.z) : -1;
    char away[32] = "";
    if (dist >= 0) snprintf(away, sizeof away, ", %.0f m away", dist);
    if (ref.seated && ref.n == i) { snprintf(out, n, "you are in it"); return; }
    if (kind == 1 && OnAMachine(s, m)) { snprintf(out, n, "yours is on a machine already%s", away); return; }
    float ox = 0, oz = 0;
    if (PutNear(s, i, ref, ox, oz)) {
        snprintf(out, n, "yours was on the site: brought to you");
        Log("kit: %s was on the site already (%.0f m away): put down %s at (%.1f, %.1f)", Name(m).c_str(), dist,
            ref.seated ? "beside your machine" : "next to you", ox, oz);
    } else snprintf(out, n, "yours is on the site%s (no free spot near you)", away);
}
// "At the station" when yours of the row is already out on the site: the game keeps one of each of yours and sends no
// second, so yours is put down beside the forward station the way the game delivers there: 0xCC78A0 (site, const
// double pos[4], exclude) -> the forward station nearest pos (any distance; null: the site has none), 0xCC7DC0 (site,
// station, footprint, float* x, float* z, float* yaw) -> a free spot beside it (as the bring's place picker 0xCD8260
// calls them), then the game's put-down (what it carries goes with it). 1 moved, 0 none of yours out there (or no
// room: the spawner says why as usual), -1 it stays (out: why). Not one you sit in, nor an attachment on a machine.
int RestationBody(uintptr_t s, const char* row, const char* cls, int kind, char* out, size_t n) {
    Ref ref;
    const bool haveRef = GetRef(s, ref);
    if (Station && haveRef) {                             // no station: the game's order sent nothing for that
        alignas(32) double at[4] = { ref.x, 0, ref.z, 0 };
        if (!Station(s, at, 0)) { snprintf(out, n, "this site has no forward station (use Bring to me)"); return -1; }
    }
    if (kind == 2 || RoomSafe(s, cls)) return 0;
    uint64_t i = FindOwned(s, row);
    if (i == UINT64_MAX) return 0;
    uintptr_t m = Mach(s, i);
    if (haveRef && ref.seated && ref.n == i) { snprintf(out, n, "you are in it"); return -1; }
    if (kind == 1 && OnAMachine(s, m)) { snprintf(out, n, "yours is on a machine already"); return -1; }
    if (!Station || !Beside) { snprintf(out, n, "yours is on the site already"); return -1; }
    alignas(32) double pos[4] = {};                       // the station nearest you (else nearest the machine)
    if (haveRef) { pos[0] = ref.x; pos[2] = ref.z; }
    else if (!SafeCentre(m, pos)) { snprintf(out, n, "yours is on the site already"); return -1; }
    uintptr_t st = Station(s, pos, 0);
    if (!st) { snprintf(out, n, "this site has no forward station"); return -1; }
    Footprint f;
    float x = 0, z = 0, yaw = 0;
    if (!GetFoot(s, i, f) || !Beside(s, st, &f, &x, &z, &yaw)) { snprintf(out, n, "yours is on the site (no free spot at the station)"); return -1; }
    float p[3] = { x, z, yaw };
    if (NotMine(s, i)) { snprintf(out, n, "someone else's game moves it now (who drives it, or the host)"); return -1; }
    if (!Put(s, i, 0, p, 1)) { snprintf(out, n, "yours is on the site (the game would not move it)"); return -1; }
    Log("kit: %s was out on the site: put down at the forward station (%.1f, %.1f)", Name(m).c_str(), x, z);
    return 1;
}
// ---- the game's send-back (the forward station board's "Send back"): 0x1040270 (site, const string& row, string* why)
// -> the machine's number, -1 not sent, -2 asked of the host. Its lookup of the row (0xCCDF30) knows the mods' rows
// (kit CAT_CMP). Asked first, so the spawner can say why: which of yours (0xCCDF30 (site, player, row) -> machine or -1)
// and the game's refusal (0x10294F0 (site, player, machine) -> "it is not yours on the site", ... or null).
using FindMineFn = int (*)(uintptr_t site, int player, const GStr* row);
using SendCheckFn = const char* (*)(uintptr_t site, int player, int machine);
using SendBackFn = int (*)(uintptr_t site, const GStr* row, void* why);
FindMineFn FindMine = nullptr; SendCheckFn SendCheck = nullptr; SendBackFn SendBackGame = nullptr;
bool IsOwned(uintptr_t s, const char* row);
bool Claim(uintptr_t s, uint64_t i);
void OwnersLog(uintptr_t s, uint64_t i, const char* row);
bool SendBackBody(uintptr_t s, const char* row, char* out, size_t n) {
    GStr g{ row, strlen(row) };
    int player = At<int>(s + B->player);
    int i = FindMine(s, player, &g);
    if (i < 0 && IsOwned(s, row)) {                      // yours, spawned without the game's owner bytes: claim it
        uint64_t k = FindOwned(s, row);
        if (k != UINT64_MAX) { Claim(s, k); i = FindMine(s, player, &g); }
        if (i < 0) OwnersLog(s, k, row);
    }
    if (i < 0) { snprintf(out, n, "none of yours is on the site"); return false; }
    Ref ref;
    if (GetRef(s, ref) && ref.seated && ref.n == (uint64_t)i) { snprintf(out, n, "get out of it first"); return false; }
    if (const char* why = SendCheck(s, player, i)) { snprintf(out, n, "not sent back: %s", why); return false; }
    std::string nm = Name(Mach(s, (uint64_t)i));
    int r = SendBackGame(s, &g, nullptr);
    if (r == -2) { snprintf(out, n, "asked the host to send it back"); return true; }
    if (r < 0) { snprintf(out, n, "the game would not send it back"); return false; }
    snprintf(out, n, "sent back to your depot");
    Log("kit: %s (%s) sent back", nm.c_str(), row);
    return true;
}

// ---- another one of a row, as many as you like ("Bring to me" again when yours is already beside you). The game keeps
// one of each of yours, so the next is spawned the way the kit spawns its trailers: the row's class named <row>_<N> (the
// first free N; the name fits the request's 15 letters), the mods' files picked by that name as for one loaded from a
// save, then put down next to you (or beside your machine) and made yours. 1 spawned (made = its name), 0 not asked for
// (none of yours out, or yours is not near you: bring that one first), -1 not spawned (out: why).
constexpr double kNearYou = 30.0;
int SpawnBeside(uintptr_t s, const char* row, const char* cls, const Ref& ref, bool rowName, char* made, size_t mn, char* out, size_t n, bool claim = true);
int AnotherBody(uintptr_t s, const char* row, const char* cls, char* made, size_t mn, char* out, size_t n) {
    uint64_t i = FindOwned(s, row);
    if (i == UINT64_MAX) return 0;
    Ref ref;
    if (!GetRef(s, ref)) return 0;
    alignas(32) double c[4] = {};
    const bool inIt = ref.seated && ref.n == i;
    if (!inIt && (!SafeCentre(Mach(s, i), c) || std::hypot(c[0] - ref.x, c[2] - ref.z) > kNearYou)) return 0;
    return SpawnBeside(s, row, cls, ref, false, made, mn, out, n);
}
// a new one of the row spawned the way the kit spawns its trailers (the row's class, the mods' files picked by its
// name as for one loaded from a save), put down next to you or beside your machine and made yours. Named the row itself
// when rowName and that is free, else <row>_<N> (the first free N; the request takes 15 letters). 1 (made = its name),
// -1 (out: why)
int SpawnBeside(uintptr_t s, const char* row, const char* cls, const Ref& ref, bool rowName, char* made, size_t mn, char* out, size_t n, bool claim) {
    if (net::Online(s)) { *made = 0; return NativeBeside(s, row, out, n); }
    size_t clen = cls ? strlen(cls) : 0;
    if (!clen || clen > 15) { snprintf(out, n, "yours is here already"); return -1; }
    if (RoomSafe(s, cls)) { snprintf(out, n, "no room, the site has its 16 buckets and beds"); return -1; }
    char name[16] = "";
    if (rowName && strlen(row) <= 15 && ByName(s, row) == UINT64_MAX) snprintf(name, sizeof name, "%s", row);
    for (int k = 2; k < 100 && !*name; k++) {
        char t[64];
        int len = snprintf(t, sizeof t, "%s_%d", row, k);
        if (len < 0 || len > 15) break;
        if (ByName(s, t) == UINT64_MAX) memcpy(name, t, (size_t)len + 1);
    }
    if (!*name) { snprintf(out, n, "no name left for another one (the game takes 15 letters)"); return -1; }
    const size_t len = strlen(name);
    float side = 6.0f;
    if (ref.seated) { Footprint v; if (GetFoot(s, ref.n, v)) side += v.Radius(); }
    float rx = std::cos(ref.yaw), rz = -std::sin(ref.yaw);
    alignas(16) uint8_t req[0x100] = {};
    alignas(16) uint8_t res[0x200] = {};
    *(uint8_t**)(req + 0x08) = req + 0x18; *(uint64_t*)(req + 0x10) = clen; memcpy(req + 0x18, cls, clen + 1);
    *(float*)(req + 0x28) = (float)ref.x + rx * side;
    *(float*)(req + 0x2C) = (float)ref.z + rz * side;
    *(uint8_t**)(req + 0x38) = req + 0x48; *(uint64_t*)(req + 0x40) = len; memcpy(req + 0x48, name, len + 1);
    req[0x70] = 2;
    Spawn(res, s, req);                                  // the limit as mod_loader.ini has it
    uint64_t k = ByName(s, name);
    if (k == UINT64_MAX) { snprintf(out, n, "the game would not spawn it (the game's log says why)"); Log("kit: %s (a %s) not spawned: the game refused it", name, cls); return -1; }
    float ox = 0, oz = 0;
    if (PutNear(s, k, ref, ox, oz)) Log("kit: %s spawned as %s, put down %s at (%.1f, %.1f)", row, name, ref.seated ? "beside your machine" : "next to you", ox, oz);
    else Log("kit: %s spawned as %s, stays where it appeared (no free spot near you)", row, name);
    if (claim) Claim(s, k);
    snprintf(made, mn, "%s", name);
    return 1;
}
// "Bring to me" while you sit in a machine. The game refuses its own order then ("step out of the seat first", the one
// to the station too), so the kit brings it: yours of the row out on the site is put down beside your machine, else a
// new one is spawned there and made yours, as the game's order would. 1 done (out: what happened, made: a new one's
// name), 0 you are on foot (the game's order), -1 not done (out: why)
int SeatedBody(uintptr_t s, const char* row, const char* cls, int kind, char* made, size_t mn, char* out, size_t n) {
    if (OnFoot(s)) return 0;
    Ref ref;
    if (!GetRef(s, ref) || !ref.seated) return 0;
    // a trailer: any number of them, so always a new one (the game's order would send a new one too)
    uint64_t i = kind == 2 ? UINT64_MAX : FindOwned(s, row);
    if (i != UINT64_MAX) {
        uintptr_t m = Mach(s, i);
        if (ref.n == i) { snprintf(out, n, "you are in it"); return -1; }
        if (kind == 1 && OnAMachine(s, m)) { snprintf(out, n, "yours is on a machine already"); return -1; }
        float ox = 0, oz = 0;
        if (net::Online(s) && !net::SimulatedHere(s, i)) { snprintf(out, n, "yours is out on the site (in a session the host's game moves it: send it back first)"); return -1; }
        if (!PutNear(s, i, ref, ox, oz)) { snprintf(out, n, "yours is on the site (no free spot beside your machine)"); return -1; }
        Log("kit: %s was on the site: put down beside %s at (%.1f, %.1f)", Name(m).c_str(), Name(ref.m).c_str(), ox, oz);
        snprintf(out, n, "yours was on the site \xC2\xB7 beside you now");
        return 1;
    }
    const int r = SpawnBeside(s, row, cls, ref, true, made, mn, out, n);
    if (r > 0) snprintf(out, n, "brought beside you");
    return r;
}
// ---- yours: the site's owned set, a std::set<std::string> of catalog rows at site+0x11348 (header +0x11350, count
// +0x11370): what the forward station's board lists under YOURS (bring out, send back) and the site's save keeps.
// 0xCCB230 (site, const string& row, bool announce, int player) makes a row yours (a catalog row the game ships; quiet
// with announce 0, player -1); 0x12E3EA0 (set, ptr, len) finds a row (-> the header when not there). The game takes a
// row out of the set as at 0x12FECC3: 0x1B35EF0 (node, header) unlinks the node, 0x1AF9CD0 destroys its name (+0x20),
// 0x1B43BE0 frees the node (0x40 bytes), the count goes down.
using OwnFn = void (*)(uintptr_t site, const GStr* row, bool announce, int player);
using SetFindFn = uintptr_t (*)(uintptr_t set, const char* p, uint64_t n);
using UnlinkFn = uintptr_t (*)(uintptr_t node, uintptr_t header);
using StrDtorFn = void (*)(uintptr_t str);
OwnFn OwnGame = nullptr; SetFindFn SetFind = nullptr; UnlinkFn Unlink = nullptr; StrDtorFn StrDtor = nullptr;
bool IsOwned(uintptr_t s, const char* row) { return SetFind(s + B->owned, row, strlen(row)) != s + B->owned + 8; }
bool OwnBody(uintptr_t s, const char* row) {
    if (IsOwned(s, row)) return true;
    if (GuestSkips(s, "making a row yours")) return false;
    GStr g{ row, strlen(row) };
    OwnGame(s, &g, false, -1);
    bool ok = IsOwned(s, row);
    Log(ok ? "kit: %s is yours now (the forward station's board lists it)" : "kit: %s could not be made yours (the game does not ship it)", row);
    return ok;
}
bool Unown(uintptr_t s, const char* row) {
    if (GuestSkips(s, "taking a row off the board")) return false;
    const uintptr_t head = s + B->owned + 8, node = SetFind(s + B->owned, row, strlen(row));
    if (node == head || !node) return false;
    uintptr_t z = Unlink(node, head);
    StrDtor(z + 0x20);
    Free((void*)z, 0x40);
    *(uint64_t*)(s + B->owned + 0x28) -= 1;
    return true;
}
// A machine the game counts as yours on the site: per machine index, state [site+0x15650][i] == 2 and owner
// [site+0x15668][i] == player + 1 (0xCCA5D0, which finds yours of a row past the stock 40; the spawn 0x102DDD0 sets
// the state from its order, 0x1029EF0 the owner). The kit's spawns of mods' rows come without them, so the game's
// send-back (and the board) did not see them as yours: Claim sets both (in bounds of the two byte vectors).
bool Claim(uintptr_t s, uint64_t i) {
    if (GuestSkips(s, "claiming a machine")) return false;
    const int player = At<int>(s + B->player);
    uint8_t *st = At<uint8_t*>(s + B->state), *ste = At<uint8_t*>(s + B->state + 8);
    uint8_t *ow = At<uint8_t*>(s + B->owner), *owe = At<uint8_t*>(s + B->owner + 8);
    if (!st || !ow || ste < st || owe < ow || i >= (uint64_t)(ste - st) || i >= (uint64_t)(owe - ow) || player < 0 || player > 250) {
        Log("kit: machine %llu (%s) not claimed: state bytes %lld, owner bytes %lld, player %d", (unsigned long long)i,
            Name(Mach(s, i)).c_str(), st ? (long long)(ste - st) : -1, ow ? (long long)(owe - ow) : -1, player);
        return false;
    }
    if (st[i] != 2 || ow[i] != (uint8_t)(player + 1)) {
        Log("kit: %s made yours on the site (state %u -> 2, owner %u -> %d)", Name(Mach(s, i)).c_str(), st[i], ow[i], player + 1);
        st[i] = 2; ow[i] = (uint8_t)(player + 1);
    }
    // what the game hung on it at spawn (a hook truck's body, <name>_tipper, seated in its hook) is yours with it: the
    // save keeps a machine with no owner only while it rides on one ("its player gone: set it down first")
    uintptr_t m = Mach(s, i);
    const std::string nm = Name(m);
    for (uint64_t j = 0, c = Count(s); m && !nm.empty() && j < c; j++) {
        uintptr_t x = Mach(s, j);
        if (!x || j == i || j >= (uint64_t)(ste - st) || j >= (uint64_t)(owe - ow)) continue;
        if (st[j] == 2 && ow[j] == (uint8_t)(player + 1)) continue;
        const std::string o = Name(x);
        if (o.size() <= nm.size() + 1 || o.compare(0, nm.size(), nm) != 0 || o[nm.size()] != '_') continue;
        if (o[nm.size() + 1] >= '0' && o[nm.size() + 1] <= '9') continue;         // dozer_2: a machine of its own
        if (!HasPtr(x, m) || !HasPtr(m, x)) continue;                          // dozer_large: not on it
        Log("kit: %s (on %s) made yours with it", o.c_str(), nm.c_str());
        st[j] = 2; ow[j] = (uint8_t)(player + 1);
    }
    return true;
}
// every 10 s: what rides on a machine of yours (a hook truck's body) is yours too, also in saves from before this
uint32_t g_sweepAt = 0;
void SweepBody(uintptr_t s) {
    const uint32_t t = Tick(s);
    if ((uint32_t)(t - g_sweepAt) < 600) return;          // (a site loaded at an earlier tick sweeps at once)
    g_sweepAt = t;
    if (!net::IsHost(s)) return;                          // the host's game keeps who owns what
    const int player = At<int>(s + B->player);
    uint8_t *st = At<uint8_t*>(s + B->state), *ste = At<uint8_t*>(s + B->state + 8);
    uint8_t *ow = At<uint8_t*>(s + B->owner), *owe = At<uint8_t*>(s + B->owner + 8);
    if (!st || !ow || ste < st || owe < ow || player < 0 || player > 250) return;
    const uint64_t c = std::min<uint64_t>(Count(s), (uint64_t)std::min(ste - st, owe - ow));
    for (uint64_t i = 0; i < c; i++) if (st[i] == 2 && ow[i] == (uint8_t)(player + 1) && Mach(s, i)) Claim(s, i);
}
// what the game's ownership bytes say, for a send-back that found none of yours (and the "owners" test verb)
void OwnersLog(uintptr_t s, uint64_t k, const char* row) {
    const int player = At<int>(s + B->player);
    uint8_t *st = At<uint8_t*>(s + B->state), *ste = At<uint8_t*>(s + B->state + 8);
    uint8_t *ow = At<uint8_t*>(s + B->owner), *owe = At<uint8_t*>(s + B->owner + 8);
    long long ns = st ? (long long)(ste - st) : -1, no = ow ? (long long)(owe - ow) : -1;
    Log("kit: owners for %s: player %d, %llu machines, state bytes %lld, owner bytes %lld, machine %lld", row ? row : "-",
        player, (unsigned long long)Count(s), ns, no, k == UINT64_MAX ? -1LL : (long long)k);
    for (uint64_t i = 0, c = Count(s); i < c; i++) {
        uintptr_t m = Mach(s, i); if (!m) continue;
        Log("kit:   %3llu %-24s state %d owner %d", (unsigned long long)i, Name(m).c_str(),
            (long long)i < ns ? st[i] : -1, (long long)i < no ? ow[i] : -1);
    }
}
// the spawner's Remove: yours of this row on the site goes back (the game's send-back), then the row is no longer
// yours (off the board; the site's next save keeps it so). One spawned before it was yours is made yours first, so
// the game sends it back.
// a machine Remove sent off the site: the game takes yours away at once, but the site's own (the ones a site starts
// with) it puts back at once as a new machine of the same name (d688: "remove: compactor, the site's own, away", and
// the board still lists it on the site). So it is looked for by name, not by pointer: there right after the send-back,
// or back within a few seconds, means it stays (a passing note says so)
struct RemoveCheck { bool on = false; std::string name, row; uint32_t until = 0; };
RemoveCheck g_rm;
bool OnSite(uintptr_t s, const std::string& name) { return !name.empty() && ByName(s, name.c_str()) != UINT64_MAX; }
bool RemoveBody(uintptr_t s, const char* row, char* out, size_t n) {
    GStr g{ row, strlen(row) };
    const int player = At<int>(s + B->player);
    const bool was = IsOwned(s, row);
    bool tmp = false, still = false;
    int i = FindMine(s, player, &g);
    if (i < 0) {                                         // one spawned before the spawner made them yours
        uint64_t k = FindOwned(s, row);
        if (k != UINT64_MAX) {
            if (!was) tmp = OwnBody(s, row);
            Claim(s, k);
            i = FindMine(s, player, &g);
        }
    }
    auto undo = [&] { if (tmp) Unown(s, row); };
    if (i >= 0) {
        Ref ref;
        if (GetRef(s, ref) && ref.seated && ref.n == (uint64_t)i) { undo(); snprintf(out, n, "get out of it first"); return false; }
        if (const char* why = SendCheck(s, player, i)) { undo(); snprintf(out, n, "not removed: %s", why); return false; }
        uintptr_t mp = Mach(s, (uint64_t)i);
        std::string nm = Name(mp);
        int r = SendBackGame(s, &g, nullptr);
        if (r == -2) { snprintf(out, n, "asked the host to send it back (only the host can remove machines)"); return false; }
        if (r < 0) { undo(); snprintf(out, n, "the game would not take it off the site"); return false; }
        Log("kit: %s (%s) sent back to be removed", nm.c_str(), row);
        still = OnSite(s, nm);
        if (still) Log("kit: %s stayed on the site after Remove: the game keeps the site's own machines (only no longer yours)", nm.c_str());
        else { g_rm.on = true; g_rm.name = nm; g_rm.row = row; g_rm.until = Tick(s) + 60 * 3; }   // back in a moment?
    }
    bool gone = Unown(s, row);
    if (i < 0 && !gone) { snprintf(out, n, "none on the site and not yours"); return false; }
    snprintf(out, n, i < 0 ? "no longer yours (off the board)" :
                     still ? "no longer yours, but it stays: the game keeps the machines a site starts with" :
                             "removed: off the site and no longer yours");
    Log("kit: %s is no longer yours (removed with the spawner)", row);
    return true;
}
// the display name of a catalog row ("compactor" -> "Single drum roller")
std::string DisplayOf(const std::string& row) {
    const uint8_t* rows = nullptr; uint32_t stock = 0;
    uint32_t c = kit::bring::Catalog(&rows, &stock);
    for (uint32_t k = 0; rows && k < c; k++) {
        const char* nm = *(const char* const*)(rows + k * 0x20);
        const char* d = *(const char* const*)(rows + k * 0x20 + 8);
        if (nm && d && row == nm) return d;
    }
    return row;
}
void RemoveCheckBody(uintptr_t s) {
    if (!g_rm.on) return;
    if (!OnSite(s, g_rm.name)) {
        if ((int32_t)(Tick(s) - g_rm.until) > 0) { Log("kit: %s is off the site", g_rm.name.c_str()); g_rm.on = false; }
        return;
    }
    g_rm.on = false;                                      // back on the site: the game put the site's own back
    std::string d = DisplayOf(g_rm.row);
    char t[160];
    snprintf(t, sizeof t, "%s stays: the game keeps the machines a site starts with (it is no longer yours)", d.c_str());
    ml::Toast(t);
    Log("kit: %s stayed on the site after Remove: the game keeps the site's own machines (only no longer yours)", g_rm.row.c_str());
}
}  // namespace kbr

bool kit::bring::SendBack(std::uintptr_t site, const char* row, char* out, std::size_t n) {
    snprintf(out, n, "send back is not available in this game build");
    if (!kbr::g_ok || !site || !row || !kbr::SendBackGame) return false;
    __try { return kbr::SendBackBody(site, row, out, n); } __except (EXCEPTION_EXECUTE_HANDLER) { snprintf(out, n, "send back failed"); return false; }
}

int kit::bring::Restation(std::uintptr_t site, const char* row, const char* cls, int kind, char* out, std::size_t n) {
    if (!kbr::g_ok || !site || !row || !kbr::SendBackGame) return 0;
    __try { return kbr::RestationBody(site, row, cls, kind, out, n); } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
int kit::bring::Another(std::uintptr_t site, const char* row, const char* cls, char* made, std::size_t mn, char* out, std::size_t n) {
    if (!kbr::g_ok || !site || !row) return 0;
    __try { return kbr::AnotherBody(site, row, cls, made, mn, out, n); } __except (EXCEPTION_EXECUTE_HANDLER) { snprintf(out, n, "spawning another one failed"); return -1; }
}
int kit::bring::Seated(std::uintptr_t site, const char* row, const char* cls, int kind, char* made, std::size_t mn, char* out, std::size_t n) {
    if (!kbr::g_ok || !site || !row) return 0;
    __try { return kbr::SeatedBody(site, row, cls, kind, made, mn, out, n); } __except (EXCEPTION_EXECUTE_HANDLER) { snprintf(out, n, "bringing it failed"); return -1; }
}
bool kit::bring::Own(std::uintptr_t site, const char* row) {
    if (!kbr::g_ok || !site || !row || !kbr::OwnGame) return false;
    __try { return kbr::OwnBody(site, row); } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void kit::bring::Claim(std::uintptr_t site, std::uint64_t from, std::uint64_t to) {
    if (!kbr::g_ok || !site) return;
    __try { for (std::uint64_t i = from; i < to; i++) kbr::Claim(site, i); } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
bool kit::bring::ClaimRow(std::uintptr_t site, const char* row) {
    if (!kbr::g_ok || !site || !row) return false;
    __try { std::uint64_t k = kbr::FindOwned(site, row); return k != UINT64_MAX && kbr::Claim(site, k); } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool kit::bring::Disown(std::uintptr_t site, const char* row) {
    if (!kbr::g_ok || !site || !row || !kbr::SetFind) return false;
    __try { return kbr::Unown(site, row); } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool kit::bring::Owned(std::uintptr_t site, const char* row) {
    if (!kbr::g_ok || !site || !row || !kbr::SetFind) return false;
    __try { return kbr::IsOwned(site, row); } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool kit::bring::Remove(std::uintptr_t site, const char* row, char* out, std::size_t n) {
    snprintf(out, n, "remove is not available in this game build");
    if (!kbr::g_ok || !site || !row || !kbr::SendBackGame || !kbr::OwnGame) return false;
    __try { return kbr::RemoveBody(site, row, out, n); } __except (EXCEPTION_EXECUTE_HANDLER) { snprintf(out, n, "remove failed"); return false; }
}
std::uint64_t kit::bring::Machines(std::uintptr_t site) {
    if (!kbr::g_ok || !site) return UINT64_MAX;
    __try { return kbr::Count(site); } __except (EXCEPTION_EXECUTE_HANDLER) { return UINT64_MAX; }
}
namespace kbr {
bool NamesBody(uintptr_t s, char* out, size_t n) {
    size_t at = 0; out[0] = 0;
    for (uint64_t i = 0, c = Count(s); i < c; i++) {
        uintptr_t m = Mach(s, i); char nb[64];
        if (!m || !SafeName(m, nb, sizeof nb)) continue;
        int w = snprintf(out + at, n - at, "%s\n", nb);
        if (w < 0 || (size_t)w >= n - at) return false;
        at += (size_t)w;
    }
    return true;
}
}
bool kit::bring::Names(std::uintptr_t site, char* out, std::size_t n) {
    if (!kbr::g_ok || !site || !out || n < 2) return false;
    __try { return kbr::NamesBody(site, out, n); } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool kit::bring::OnFoot(std::uintptr_t site) {
    if (!kbr::g_ok || !site) return false;
    __try { return kbr::OnFoot(site); } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void kit::bring::Nothing(std::uintptr_t site, const char* row, const char* cls, int kind, char* out, std::size_t n) {
    snprintf(out, n, "the game did not send it (its note at the top says why)");
    if (!kbr::g_ok || !site || !row) return;
    __try { kbr::NothingBody(site, row, cls, kind, out, n); } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

extern "C" uint32_t KitBeforeOrder(std::uintptr_t site, const char* row, uint32_t flags) {
    if (!kbr::g_ok || !site || !row) return flags;
    __try { return kbr::BeforeOrderBody(site, row, flags); } __except (EXCEPTION_EXECUTE_HANDLER) { return flags; }
}


namespace kbr {
// the station's order (the kit's F6 menu calls it the same way): (site, request) with the row's name at +0x00 (pointer,
// length), a second string at +0x20 (empty), +0x40 1 = bring, +0x42 1 = to the station; on its way here and now
using GameOrderFn = void (*)(uintptr_t site, void* req);
using CatalogFn = void* (*)(void* out);                  // -> { rows, count }: the station's catalog (stock rows, then the mods')
GameOrderFn GameOrder = nullptr; CatalogFn CatalogGame = nullptr;
uint32_t g_catStock = 0;
bool InitWith(uint8_t* ib, uint8_t* flag, kit::bring::LogFn log, const Build& b) {
    Log = log ? log : NoLog;
    g_ib = ib; B = &b;
    g_flag = flag ? flag : &g_noFlag;
    Foot = (FootFn)(ib + b.foot); Ring = (RingFn)(ib + b.ring); Put = (PutFn)(ib + b.put);
    Spawn = (SpawnFn)(ib + b.spawn); Centre = Is(b.centre, b.hCentre) ? (CentreFn)(ib + b.centre) : nullptr; Rot = (RotFn)(ib + b.rot);
    Free = (FreeFn)(ib + b.free);
    auto opt = [](uint32_t rva, const char* hex) { return !rva || Is(rva, hex); };   // a check this build does not have
    if (Is(b.findmine, b.hFindMine) && Is(b.sendback, b.hSendBack) && Is(b.sendcheck, b.hSendCheck)) {
        FindMine = (FindMineFn)(ib + b.findmine); SendCheck = (SendCheckFn)(ib + b.sendcheck);
        SendBackGame = (SendBackFn)(ib + b.sendback);
    } else Log("kit: the game's send-back is not what was expected: the spawner cannot send machines back");
    if (Is(b.own, b.hOwn) && Is(b.setfind, b.hSetFind) && Is(b.unlink, b.hUnlink) && Is(b.strdtor, b.hStrDtor) &&
        opt(b.ownSetAt, b.hOwnSet) && opt(b.ownCountAt, b.hOwnCount)) {   // the set at site+owned, its count at +0x28
        OwnGame = (OwnFn)(ib + b.own); SetFind = (SetFindFn)(ib + b.setfind);
        Unlink = (UnlinkFn)(ib + b.unlink); StrDtor = (StrDtorFn)(ib + b.strdtor);
    } else
        Log("kit: the game's owned list is not what was expected: the spawner cannot make machines yours or remove them");
    Room = Is(b.room, b.hRoom) ? (RoomFn)(ib + b.room) : nullptr;
    // the routines must be what this was written against
    bool ok = Is(b.foot, b.hFoot) && Is(b.ring, b.hRing) && Is(b.put, b.hPut) && Is(b.spawn, b.hSpawn) &&
              Is(b.centre, b.hCentre) && Is(b.rot, b.hRot) && Is(b.free, b.hFree);
    g_ok = ok;
    FootMode = Is(b.footmode, b.hFootMode) ? (FootModeFn)(ib + b.footmode) : nullptr;
    if (!FootMode) Log("kit: the game's on-foot test is not what was expected: the control mode is read instead");
    if (ok && Is(b.station, b.hStation) && Is(b.beside, b.hBeside) && Is(b.pickA, "e8") && Is(b.pickB, "e8")) {
        Station = (StationFn)(ib + b.station); Beside = (BesideFn)(ib + b.beside);
    } else Log("kit: the game's forward-station place picker is not what was expected: \"At the station\" leaves yours where it is");
    PlaceAt = (PlaceAtFn)(ib + b.placeat); Ground = (GroundFn)(ib + b.ground);
    g_cmdOk = ok && Is(b.placeat, b.hPlaceAt) && Is(b.ground, b.hGround);
    GameOrder = Is(b.gameOrder, b.hOrder) ? (GameOrderFn)(ib + b.gameOrder) : nullptr;
    // the catalog: built once by the game (its stock rows, then one per mod item); the stock rows' size is the
    // mov r8d, <bytes> at catStockAt
    if (Is(b.catalog, b.hCatalog) && Is(b.catStockAt, b.hCatStock)) {
        CatalogGame = (CatalogFn)(ib + b.catalog);
        g_catStock = *(const uint32_t*)(ib + b.catStockAt + 2) / 0x20;
    }
    {
        char exe[MAX_PATH] = ""; GetModuleFileNameA(nullptr, exe, MAX_PATH);
        std::string d = exe; d = d.substr(0, d.find_last_of("\\/") + 1);
        g_cmdPath = d + "mods\\kit_cmd.txt";
    }
    return ok;
}
}  // namespace kbr

// PlayerPos is part of the SDK even when the player leaves F10 off.
bool kit::bring::InitPosition(std::uint8_t* ib, const char* id) {
    kbr::g_ib = ib;
    for (auto* b : kbr::kLightBuilds) {
        if (strcmp(id, b->id)) continue;
        if (!kbr::Is(b->centre, b->hCentre)) return false;
        kbr::Centre = (kbr::CentreFn)(ib + b->centre);
        return true;
    }
    return false;
}
bool kit::bring::InitLight(std::uint8_t* ib, const char* id, LogFn log) {
    const kbr::Build* bd = nullptr;
    for (const kbr::Build* x : kbr::kLightBuilds) if (id && !strcmp(id, x->id)) bd = x;
    if (!bd) return false;
    bool ok = kbr::InitWith(ib, nullptr, log, *bd);
    kbr::g_lightBuild = ok;
    kbr::Log("kit: the spawner's bring, send back and remove on game %s: %s (order %s, catalog %s with %u stock rows, send back %s, owned list %s)",
             id, ok ? "on" : "OFF", kbr::GameOrder ? "yes" : "no", kbr::CatalogGame ? "yes" : "no", kbr::g_catStock,
             kbr::SendBackGame ? "yes" : "no", kbr::OwnGame ? "yes" : "no");
    return ok && kbr::GameOrder && kbr::CatalogGame;
}

bool kit::bring::InitResolvedPosition(std::uint8_t* ib, const resolver::ResolvedGame& g) {
    if (!ib || !g.bring.centre) return false;
    kbr::g_ib = ib;
    kbr::Centre = (kbr::CentreFn)(ib + g.bring.centre);
    return true;
}

bool kit::bring::InitResolvedLight(std::uint8_t* ib, const resolver::ResolvedGame& g, LogFn log) {
    if (!ib) return false;
    // Populate a dynamic Build struct from resolved offsets/RVAs
    static kbr::Build dyn{};
    dyn.id = g.gameId.c_str();
    dyn.mach = g.site.machines;
    dyn.seat = g.site.seat;
    dyn.player = g.site.player;
    dyn.walkers = g.site.walkers;
    dyn.tick = g.site.tick;
    dyn.order = g.site.order;
    dyn.avatars = g.site.avatars;
    dyn.control = g.site.control;
    dyn.reach = g.site.reach;
    dyn.owned = g.site.owned;
    dyn.state = g.site.state;
    dyn.owner = g.site.owner;
    dyn.heading = g.site.heading;
    dyn.foot = g.bring.foot; dyn.ring = g.bring.ring; dyn.put = g.bring.put; dyn.spawn = g.bring.spawn;
    dyn.centre = g.bring.centre; dyn.rot = g.bring.rot; dyn.free = g.bring.freeFn;
    dyn.station = g.bring.station; dyn.beside = g.bring.beside;
    dyn.pickA = g.bring.pickA; dyn.pickB = g.bring.pickB;
    dyn.footmode = g.bring.footmode; dyn.placeat = g.bring.placeat; dyn.ground = g.bring.ground;
    dyn.findmine = g.bring.findmine; dyn.sendcheck = g.bring.sendcheck; dyn.sendback = g.bring.sendback;
    dyn.own = g.bring.own; dyn.setfind = g.bring.setfind; dyn.unlink = g.bring.unlink; dyn.strdtor = g.bring.strdtor;
    dyn.gameOrder = g.bring.gameOrder; dyn.catalog = g.bring.catalog; dyn.catStockAt = g.bring.catStockAt;

    kbr::Log = log ? log : kbr::NoLog;
    kbr::g_ib = ib;
    kbr::B = &dyn;
    kbr::g_flag = &kbr::g_noFlag;
    kbr::Foot = dyn.foot ? (kbr::FootFn)(ib + dyn.foot) : nullptr;
    kbr::Ring = dyn.ring ? (kbr::RingFn)(ib + dyn.ring) : nullptr;
    kbr::Put = dyn.put ? (kbr::PutFn)(ib + dyn.put) : nullptr;
    kbr::Spawn = dyn.spawn ? (kbr::SpawnFn)(ib + dyn.spawn) : nullptr;
    kbr::Centre = dyn.centre ? (kbr::CentreFn)(ib + dyn.centre) : nullptr;
    kbr::Rot = dyn.rot ? (kbr::RotFn)(ib + dyn.rot) : nullptr;
    kbr::Free = dyn.free ? (kbr::FreeFn)(ib + dyn.free) : nullptr;
    kbr::FootMode = dyn.footmode ? (kbr::FootModeFn)(ib + dyn.footmode) : nullptr;
    kbr::Station = dyn.station ? (kbr::StationFn)(ib + dyn.station) : nullptr;
    kbr::Beside = dyn.beside ? (kbr::BesideFn)(ib + dyn.beside) : nullptr;
    kbr::PlaceAt = dyn.placeat ? (kbr::PlaceAtFn)(ib + dyn.placeat) : nullptr;
    kbr::Ground = dyn.ground ? (kbr::GroundFn)(ib + dyn.ground) : nullptr;
    kbr::FindMine = dyn.findmine ? (kbr::FindMineFn)(ib + dyn.findmine) : nullptr;
    kbr::SendCheck = dyn.sendcheck ? (kbr::SendCheckFn)(ib + dyn.sendcheck) : nullptr;
    kbr::SendBackGame = dyn.sendback ? (kbr::SendBackFn)(ib + dyn.sendback) : nullptr;
    kbr::OwnGame = dyn.own ? (kbr::OwnFn)(ib + dyn.own) : nullptr;
    kbr::SetFind = dyn.setfind ? (kbr::SetFindFn)(ib + dyn.setfind) : nullptr;
    kbr::Unlink = dyn.unlink ? (kbr::UnlinkFn)(ib + dyn.unlink) : nullptr;
    kbr::StrDtor = dyn.strdtor ? (kbr::StrDtorFn)(ib + dyn.strdtor) : nullptr;
    kbr::GameOrder = dyn.gameOrder ? (kbr::GameOrderFn)(ib + dyn.gameOrder) : nullptr;
    kbr::CatalogGame = dyn.catalog ? (kbr::CatalogFn)(ib + dyn.catalog) : nullptr;
    kbr::g_catStock = g.bring.catStockCount;

    bool ok = kbr::Foot && kbr::Ring && kbr::Put && kbr::Spawn && kbr::Centre && kbr::Rot && kbr::Free;
    kbr::g_ok = ok;
    kbr::g_cmdOk = ok && kbr::PlaceAt && kbr::Ground;
    kbr::g_lightBuild = ok;
    {
        char exe[MAX_PATH] = ""; GetModuleFileNameA(nullptr, exe, MAX_PATH);
        std::string d = exe; d = d.substr(0, d.find_last_of("\\/") + 1);
        kbr::g_cmdPath = d + "mods\\kit_cmd.txt";
    }
    kbr::Log("kit: resilient spawner/bring on build %s: core=%s order=%s catalog=%s (%u stock)",
             g.gameId.c_str(), ok ? "on" : "partial", kbr::GameOrder ? "yes" : "no",
             kbr::CatalogGame ? "yes" : "no", kbr::g_catStock);
    return kbr::GameOrder && kbr::CatalogGame;
}
bool kit::bring::Order(std::uintptr_t site, const char* row, std::uint32_t flags) {
    if (!kbr::GameOrder || !site || !row) return false;
    __try {
        flags = KitBeforeOrder(site, row, flags);         // seated / on foot: as the kit's F6 menu did
        alignas(16) std::uint8_t req[0x50] = {};
        *(const char**)(req + 0x00) = row; *(std::uint64_t*)(req + 0x08) = strlen(row);
        *(std::uint8_t**)(req + 0x20) = req + 0x30;       // the empty second string
        *(std::uint32_t*)(req + 0x40) = flags;
        kbr::GameOrder(site, req);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { kbr::Log("kit: the order of %s failed", row); return false; }
}
std::uint32_t kit::bring::Catalog(const std::uint8_t** rows, std::uint32_t* stock) {
    *rows = nullptr; *stock = 0;
    if (!kbr::CatalogGame) return 0;
    __try {
        struct { const std::uint8_t* p; std::uint64_t n; } span = {};
        kbr::CatalogGame(&span);
        if (!span.p || span.n > 4096) return 0;
        *rows = span.p; *stock = kbr::g_catStock;
        return (std::uint32_t)span.n;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
bool kit::bring::FigureCentre(std::uintptr_t figure, double xyz[3]) {
    if (!figure || !kbr::Centre) return false;
    alignas(32) double c[4] = {};
    __try { kbr::Centre(c, figure); } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    if (!std::isfinite(c[0]) || !std::isfinite(c[1]) || !std::isfinite(c[2])) return false;
    xyz[0] = c[0]; xyz[1] = c[1]; xyz[2] = c[2];
    return true;
}
bool kit::bring::Where(std::uintptr_t site, double& x, double& z, std::uintptr_t& driven) {
    if (!kbr::g_ok || !site) return false;
    __try {
        kbr::Ref r;
        if (!kbr::GetRef(site, r)) return false;
        x = r.x; z = r.z; driven = r.seated ? r.m : 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void kit::bring::Tick(std::uintptr_t site) {
    if (!kbr::g_ok || !site) return;
    __try { kbr::TickBody(site); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    __try { kbr::CmdTick(site); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    __try { kbr::SweepBody(site); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    __try { kbr::RemoveCheckBody(site); } __except (EXCEPTION_EXECUTE_HANDLER) { kbr::g_rm.on = false; }
}

// a script's world.move: the machine named `name` put down at (x, z) facing yaw (degrees), through the game's own
// put-down (ground height; what it carries comes along). 1 moved, 0 no such machine, -1 the game would not.
static int MoveToBody(std::uintptr_t site, const char* name, float x, float z, float yawDeg) {
        for (std::uint64_t i = 0, n = kbr::Count(site); i < n; i++) {
            if (kbr::Name(kbr::Mach(site, i)) != name) continue;
            if (kbr::NotMine(site, i)) return -1;
            float p[3] = { x, z, yawDeg * 0.017453292f };
            bool ok = kbr::Put(site, i, 0, p, 1);
            kbr::Log("kit: %s moved by a script to (%.1f, %.1f)%s", name, x, z, ok ? "" : ": the game would not");
            return ok ? 1 : -1;
        }
    return 0;
}
int kit::bring::MoveTo(std::uintptr_t site, const char* name, float x, float z, float yawDeg) {
    if (!kbr::g_ok || !site || !kbr::Put) return -1;
    __try { return MoveToBody(site, name, x, z, yawDeg); } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

extern "C" void KitBringFrame(std::uintptr_t site) {
    kit::bring::Tick(site);
}
