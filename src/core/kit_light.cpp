// The game's draw-item, cab screen and camera calls, for code mods (sdk/modloader.h draw_item, cab_screen, camera).
// kit.cpp PatchLight points the game's calls here (kit_thunks.asm KitItemSpyThunk for draw-item); each passes the
// call on to the mods, then to the game's own routine.
#include "kit_light.h"
#include "ml_api.h"

namespace {
using CabDrawFn = std::uint64_t (*)(std::uint8_t*, void*, void*);
using CamFn = std::uint64_t (*)(std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t);
CabDrawFn g_cabDraw = nullptr;
CamFn g_cam = nullptr;
}
void kit::light::SetCab(void* drawFn, void* camFn) { g_cabDraw = (CabDrawFn)drawFn; g_cam = (CamFn)camFn; }

// the draw-item routine's entry (KitItemSpyThunk): the mods' draw_item
extern "C" void KitItemSpy(std::uintptr_t obj, std::uint8_t* item) {
    if (!obj || !item) return;
    ml::DrawItem(obj, item);
}
// the render lambda's call of the cab screen draw and the main loop's call of the camera update
extern "C" std::uint64_t KitCabScreenCall(std::uint8_t* obj, void* a, void* b) {
    ml::CabScreen(obj, a, b, 0);
    std::uint64_t r = g_cabDraw(obj, a, b);
    ml::CabScreen(obj, a, b, 1);
    return r;
}
extern "C" std::uint64_t KitCabCamCall(std::uint64_t a, std::uint64_t b, std::uint64_t c, std::uint64_t cam,
                                       std::uint64_t e, std::uint64_t f, std::uint64_t g) {
    ml::Camera((std::uintptr_t)cam);
    return g_cam(a, b, c, cam, e, f, g);
}
