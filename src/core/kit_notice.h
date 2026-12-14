// What the loader says on screen (kit_notice.cpp): a slip at the top when the game starts ("Mod Loader 1.9.0
// loaded - 12 mods"), the first of the notes at the top, and a line at the foot of the main menu beside the game's
// own "Dirt Town by ..." line. kit.cpp puts the call in.
#pragma once
#include <cstdint>

namespace kit::notice {
using LogFn = void (*)(const char*, ...);
// once at start; false when the main menu's foot line is not where it was (then nothing is drawn)
bool Init(std::uint8_t* ib, LogFn log);
void SetBuild(std::uint32_t gimgui, std::uint32_t addText);   // another build's ImGui and AddText (before Init)
}

// in place of the game's ImDrawList::AddText at the main menu's foot line (same arguments)
extern "C" void KitFooterText(void* dl, void* font, float size, const float* pos, std::uint32_t col, const char* b, const char* e,
                              float wrap, const float* clip);
// for other mods' notes (the trainer): the screen y in pixels where they start, below the loader's slip; 0 when
// the loader shows nothing at the top
extern "C" float ModLoaderNoticeBottom();
// "1.9.0"
extern "C" const char* ModLoaderVersion();
