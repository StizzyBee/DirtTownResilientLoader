// Where mods are: one list every part of the loader reads (mod_dirs.cpp).
//
//   mods\<name>\          a mod folder
//   mods\<name>.zip       the same, still zipped: unpacked once to mods\.unpacked\ (again only when the zip changes)
//   mods\_<name>\ or .zip, mods\.<name>   parked: not loaded (rename it back to turn it on)
//
// A mod.toml may say, before its first [table]:
//   enabled = false       not loaded
//   loader = "1.9"        the oldest loader it works with: an older loader skips it and says why, once
//   game = ["9b728dc85f75"]   the game builds it is made for (the id in the game's main menu, 7 or more of its
//                         digits); on any other build it is not loaded and the player is told, once. Leave it out
//                         when the mod only needs the loader (files, maps, machines, events): it then follows the loader
#pragma once
#include <filesystem>
#include <string>
#include <vector>

namespace mods {
using LogFn = void (*)(const char* fmt, ...);

// once, first thing at start: unpacks the zips, lists the mods
void Prepare(const std::filesystem::path& game, const char* loaderVersion, LogFn log);
// every mod folder that loads, in dependency order (a folder beats a zip of the same name)
const std::vector<std::filesystem::path>& Dirs();
// how many of those are mods a player installed: a mod.toml, an override or sites folder, or a code .dll in it
// (not the loader's own notes folder, not a folder of other files)
int Count();
// the loader's version, as Prepare was given it
const char* LoaderVersion();
// the folder of the mod named (its folder name), empty when it is not installed or turned off
std::filesystem::path Dir(const std::string& name);
// the same as a plain string with the backslash at the end ("" when not installed), for fopen
std::string DirA(const char* name);
// identifier of a discovered mod folder (optional top-level mod.toml `id`, otherwise its folder name)
std::string ModId(const std::filesystem::path& dir);
// Report skipped packages after early initialization.
bool NeedsReport();
// Only clean up profile copies after successful discovery.
bool ScanComplete();
void Report();
// the game that runs: its own build id ("9b728dc85f75", the 12 hex digits its main menu shows; "" when not found),
// its version ("0.1.0"), and from Steam the branch picked for it ("public", "staging"; "" not from Steam) and the
// Steam build id ("27184849"). Read by Prepare.
const std::string& GameId();

const std::string& GameNumber();
const std::string& SteamBranch();
const std::string& SteamBuild();
// the game has its own mods (%APPDATA%\Dirt Town\<account>\mods): a mod's official\<folder>\ copies of the format
// the game reads go there and the loader's version of that mod is not loaded. OfficialCopies: "folder (mod)" for each
bool GameHasMods();
// the mod format the game's own mods are read in (1 on d688/6567, 2 since 48a77946f76f; 0: no mods of its own)
int GameModFormat();
const std::vector<std::string>& OfficialCopies();
// SHA-256 of a file in hex, "" when it cannot be read
std::string Sha256File(const std::filesystem::path& p);
// "1.9.2" -> 10902
int VersionKey(const char* v);
// a message box (on its own thread) the player sees once per key: mods\modloader_notices.txt remembers the keys
void Notice(const std::string& key, const std::string& text);
}
