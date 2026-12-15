// Settings players can edit by hand: <game>\mod_configs\<file>.ini, one "name = value" per line, # for notes.
// The loader writes every file declared (its own, and each mod's [[setting]] list from its mod.toml) with its
// defaults and notes when the file is missing, and adds entries a newer version declares to an older file. A saved
// edit is picked up within a second.
//
// Hotkeys: "F10", "Alt+I", "Up or O" (either key), "none" (off). See the notes the files start with.
#pragma once
#include <filesystem>
#include <string>
#include <vector>

namespace cfg {
using LogFn = void (*)(const char* fmt, ...);

struct Setting { std::string name, def, help; };
// before Init: a file and its settings (a mod's [[setting]] list; more entries for a file declared already join it)
void Declare(const char* file, const char* title, const std::vector<Setting>& entries);
// once, at start: writes the missing files (and missing entries) in <game>\mod_configs
void Init(const wchar_t* gameDir, LogFn log);
// writes name = value into the file (the line in place, or a new line at the end)
bool Set(const char* file, const char* name, const char* value);

enum : unsigned char { CTRL = 1, ALT = 2, SHIFT = 4 };
struct Hotkey {
    struct One { unsigned short vk; unsigned char mods; };
    int n = 0;                                            // 0 = off ("none")
    One k[4] = {};
};

// the hotkey `name` of mod_configs\<file>.ini (its default when the line is missing or not a key)
Hotkey Key(const char* file, const char* name);
// down now: the key and its Ctrl / Alt / Shift; a Ctrl or Alt the hotkey does not ask for must be up (so Alt+I is
// not I), Shift too unless shiftFree. tapped (optional): pressed since the last look, for taps shorter than a tick.
bool Held(const Hotkey& h, bool shiftFree = true, bool* tapped = nullptr);
// the key as a short chip: "PgUp", "Alt+I", "" when off; all = every key of it, "Up / O"
std::string Name(const Hotkey& h, bool all = false);
// a plain setting's text ("" when not set)
std::string Get(const char* file, const char* name);
// Frozen before discovery. Hotkeys and per-mod settings can still change live.
struct Options {
    bool spawner = false, luau = false, developer = false, allowUnpinnedMods = true, workshopMods = true;
    std::string testMod;
};
void ReadOptions(const std::filesystem::path& game);
const Options& Features();
bool ModderMode();
}
