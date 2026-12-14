// Loader manifest files, optional data edits and supported game events.
#pragma once
#include <filesystem>
#include <map>
#include <vector>
#include <string>

namespace kit {
using LogFn = void (*)(const char* fmt, ...);

struct Manifest {
    std::vector<std::string> games, dependencies;
    std::string minLoader;
};
std::string Inspect(const std::filesystem::path& dir, Manifest& manifest);

// Resolve both override layouts in dependency order, then compose edits.
void LoadMods(const std::filesystem::path& game, std::map<std::string, std::string>& over, LogFn log);

struct SpawnerReplacement { std::string display, mod; };
// A staging machine override can supply a label for its existing F10 row.
const SpawnerReplacement* FindSpawnerReplacement(const char* id);

// Start requested runtime services only on a recognized build.
const std::vector<std::string>& EventMods();
// The name a mod folder gives in its mod.toml, else the folder's own.
std::string ModName(const std::filesystem::path& dir);
// plugins: names of the mods with native code, for the message on an unknown build.
bool PatchGame(LogFn log, const std::vector<std::string>& plugins);
}
