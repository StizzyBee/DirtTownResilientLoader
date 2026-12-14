// Only manage flat, official machine packages. A failed transfer must never
// mark an incomplete folder current, or overwrite a player's manual install.
#include "official.h"
#include <fstream>
#include <map>
#include <stdexcept>
#include <windows.h>

namespace official {
namespace fs = std::filesystem;
namespace {
constexpr char signature[] = "made by the Dirt Town Mod Loader from ";
std::string read(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}
void checkDirectory(const fs::path& p) {
    const auto flags = GetFileAttributesW(p.c_str());
    if (flags == INVALID_FILE_ATTRIBUTES || !(flags & FILE_ATTRIBUTE_DIRECTORY) ||
        (flags & FILE_ATTRIBUTE_REPARSE_POINT)) throw std::runtime_error("expected a local directory");
}
using Listing = std::map<fs::path, std::string>;
Listing inventory(const fs::path& dir, bool source, mods::LogFn log = nullptr) {
    checkDirectory(dir);
    Listing files;
    for (auto& f : fs::directory_iterator(dir)) {
        auto name = f.path().filename();
        // Workshop publication metadata belongs to this profile, never to a wrapper.
        if (!_wcsicmp(name.c_str(), L"workshop.toml") || !_wcsicmp(name.c_str(), L".workshop.toml")) {
            if (source) throw std::runtime_error("remove Workshop metadata from the packaged copy");
            continue;
        }
        if (!_wcsicmp(name.c_str(), L".modloader")) {
            if (source) throw std::runtime_error("reserved marker in package");
            continue;
        }
        if (f.is_directory()) {                           // the game reads no subfolders: leave it out, keep the machine
            if (log) log("official: subfolder %ls in %ls is not used by the game, not copied", name.c_str(), dir.filename().c_str());
            continue;
        }
        if (!f.is_regular_file() || (GetFileAttributesW(f.path().c_str()) & FILE_ATTRIBUTE_REPARSE_POINT))
            throw std::runtime_error("expected plain files in machine folder");
        files[name] = mods::Sha256File(f.path());
        if (files[name].empty()) throw std::runtime_error("could not hash machine file");
    }
    if (!files.count(L"mod.toml")) throw std::runtime_error("missing mod.toml");
    return files;
}
fs::path workDir(const fs::path& dest) {
    auto root = dest.parent_path().parent_path() / ".dt-loader";
    checkDirectory(dest.parent_path());
    fs::create_directory(root);
    checkDirectory(root);
    return root;
}
bool managed(const fs::path& dir) {
    checkDirectory(dir);
    return !fs::exists(dir / "workshop.toml") && !fs::exists(dir / ".workshop.toml") &&
           read(dir / ".modloader").starts_with(signature);
}
}

// Keep retired copies outside the game's scan path. Never erase manual edits.
void Retire(const fs::path& dest, mods::LogFn log) {
    try {
        if (!managed(dest)) return;
        auto parked = workDir(dest) / dest.filename();
        parked += L".disabled." + std::to_wstring(GetTickCount64());
        fs::rename(dest, parked);
        log("official: disabled %ls, retained at %ls", dest.filename().c_str(), parked.c_str());
    } catch (const std::exception& e) { log("official: could not disable %ls (%s)", dest.c_str(), e.what()); }
}

bool Sync(const fs::path& src, const fs::path& dest, mods::LogFn log) {
    fs::path stage;
    bool created = false;
    try {
        const auto root = workDir(dest);
        auto old = root / dest.filename(); old += L".previous";
        // Recover an interrupted rename before considering another update.
        if (!fs::exists(dest) && fs::exists(old) && managed(old)) fs::rename(old, dest);
        bool replacing = fs::exists(dest);
        if (replacing && !managed(dest)) {
            log("official: %ls already installed manually, left untouched", dest.c_str());
            return true;
        }
        auto files = inventory(src, true, log);
        auto path = src.generic_u8string();
        std::string stamp = signature + std::string(path.begin(), path.end()) + "\n";
        for (auto& [name, hash] : files) {
            auto n = name.u8string();
            stamp += hash + " " + std::string(n.begin(), n.end()) + "\n";
        }
        if (replacing && read(dest / ".modloader") == stamp && inventory(dest, false) == files) {
            log("official: %ls is current", dest.filename().c_str());
            return true;
        }
        stage = root / dest.filename();
        stage += L".stage." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetTickCount64());
        if (!fs::create_directory(stage)) throw std::runtime_error("staging folder already exists");
        created = true;
        for (auto& [name, hash] : files) fs::copy_file(src / name, stage / name);
        if (inventory(stage, false) != files) throw std::runtime_error("verification failed");
        std::ofstream marker(stage / ".modloader", std::ios::binary);
        marker << stamp;
        marker.close();
        if (!marker || read(stage / ".modloader") != stamp) throw std::runtime_error("marker write failed");
        if (replacing) {
            if (fs::exists(old)) {
                if (!managed(old)) throw std::runtime_error("backup location is occupied");
                fs::remove_all(old);
            }
            fs::rename(dest, old);
        }
        try { fs::rename(stage, dest); }
        catch (...) {
            if (replacing) fs::rename(old, dest);
            throw;
        }
        created = false;
        log("official: verified and installed %ls", dest.c_str());
        return true;
    } catch (const std::exception& e) {
        log("official: failed to install %ls (%s)", dest.c_str(), e.what());
        if (created) { std::error_code ec; fs::remove_all(stage, ec); }
        return false;
    }
}
}
