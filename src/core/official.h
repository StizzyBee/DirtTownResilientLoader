#pragma once
#include "mod_dirs.h"

namespace official {
bool Sync(const std::filesystem::path& source, const std::filesystem::path& destination, mods::LogFn log);
void Retire(const std::filesystem::path& destination, mods::LogFn log);
}
