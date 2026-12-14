// The game's draw-item, cab screen and camera calls, hooked on light builds (kit.cpp PatchLight) for code mods.
#pragma once
#include <cstdint>

namespace kit::light {
void SetCab(void* drawFn, void* camFn);   // the game's cab screen draw and camera update, called through
}

extern "C" void KitItemSpy(std::uintptr_t obj, std::uint8_t* item);
extern "C" std::uint64_t KitCabScreenCall(std::uint8_t* obj, void* a, void* b);
extern "C" std::uint64_t KitCabCamCall(std::uint64_t a, std::uint64_t b, std::uint64_t c, std::uint64_t cam,
                                       std::uint64_t e, std::uint64_t f, std::uint64_t g);
