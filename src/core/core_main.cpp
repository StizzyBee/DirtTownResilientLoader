// Stage 2 CoreLoader.dll entry point and resilient file override hook.
#include <windows.h>
#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>
#include "kit.h"
#include "mod_config.h"
#include "mod_dirs.h"
#include "ml_api.h"
#include "luau_bridge.h"

namespace fs = std::filesystem;

#ifndef DT_LOADER_VERSION
#define DT_LOADER_VERSION "4.1.0"
#endif

static std::mutex g_mx;
static FILE* g_log = nullptr;
static void Log(const char* fmt, ...) {
    if (!g_log) return;
    va_list a;
    va_start(a, fmt);
    vfprintf(g_log, fmt, a);
    fputc('\n', g_log);
    fflush(g_log);
    va_end(a);
}

static fs::path g_game;
static std::map<std::string, std::string> g_over;
static std::set<std::string> g_seen;

static std::string U8(const fs::path& p) {
    auto u = p.generic_u8string();
    return std::string(u.begin(), u.end());
}
static std::string Lower(std::string s) {
    for (auto& c : s) {
        c = (char)tolower((unsigned char)c);
        if (c == '\\') c = '/';
    }
    return s;
}

static const char kVersionMark[] = "DT-MOD-LOADER-VERSION=" DT_LOADER_VERSION ";";

// ------------------------------------------------------------------ Site copying (compatible with DirtTownModLoader)
static const wchar_t* kSiteNote = L"modloader-installed.txt";
struct Copied { unsigned long long size; long long time; };

static long long FileTicks(const fs::path& p) {
    std::error_code e;
    return (long long)fs::last_write_time(p, e).time_since_epoch().count();
}
static bool Same(const fs::path& p, const Copied& c) {
    std::error_code e;
    return fs::is_regular_file(p, e) && fs::file_size(p, e) == c.size && FileTicks(p) == c.time;
}
static std::vector<fs::path> ProfileSites() {
    std::vector<fs::path> out;
    wchar_t* ad = nullptr; size_t n = 0;
    if (_wdupenv_s(&ad, &n, L"APPDATA") || !ad) return out;
    fs::path root = fs::path(ad) / L"Dirt Town";
    free(ad);
    std::error_code ec;
    for (auto& e : fs::directory_iterator(root, ec))
        if (e.is_directory() && fs::is_directory(e.path() / "sites", ec)) out.push_back(e.path() / "sites");
    return out;
}
static bool ReadNote(const fs::path& dir, fs::path& from, std::map<std::wstring, Copied>& files) {
    FILE* f = _wfopen((dir / kSiteNote).c_str(), L"rb");
    if (!f) return false;
    char line[2048]; bool first = true;
    while (fgets(line, sizeof line, f)) {
        std::string s(line);
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
        if (first) { from = fs::path(std::u8string(s.begin(), s.end())); first = false; continue; }
        size_t a = s.find('\t'), b = a == std::string::npos ? a : s.find('\t', a + 1);
        if (b == std::string::npos) continue;
        std::string nm = s.substr(0, a);
        if (nm.empty() || nm.find_first_of("/\\:") != std::string::npos || nm == "." || nm == "..") continue;
        files[fs::path(std::u8string(nm.begin(), nm.end())).wstring()] =
            { strtoull(s.c_str() + a + 1, nullptr, 10), strtoll(s.c_str() + b + 1, nullptr, 10) };
    }
    fclose(f);
    return !first;
}
static void WriteNote(const fs::path& dir, const fs::path& from, const std::map<std::wstring, Copied>& files) {
    std::error_code e;
    if (files.empty()) { fs::remove(dir / kSiteNote, e); return; }
    FILE* f = _wfopen((dir / kSiteNote).c_str(), L"wb");
    if (!f) return;
    fprintf(f, "%s\n", U8(from).c_str());
    for (auto& [nm, c] : files) fprintf(f, "%s\t%llu\t%lld\n", U8(fs::path(nm)).c_str(), c.size, c.time);
    fclose(f);
}
static void RemoveOrphanSites(const std::vector<fs::path>& profiles) {
    std::error_code ec;
    for (auto& prof : profiles)
        for (auto& site : fs::directory_iterator(prof, ec)) {
            if (!site.is_directory()) continue;
            fs::path from; std::map<std::wstring, Copied> files;
            if (!ReadNote(site.path(), from, files) || fs::is_directory(from, ec)) continue;
            std::map<std::wstring, Copied> left;
            for (auto& [nm, c] : files) {
                fs::path dst = site.path() / nm;
                if (Same(dst, c)) fs::remove(dst, ec);
                else if (fs::exists(dst, ec)) left[nm] = c;
            }
            WriteNote(site.path(), from, left);
            if (left.empty()) fs::remove(site.path(), ec);
        }
}
static bool CopySitesTo(const std::vector<fs::path>& profiles) {
    if (profiles.empty()) return false;
    if (mods::ScanComplete()) RemoveOrphanSites(profiles);
    std::error_code ec;
    for (auto& dir : mods::Dirs()) {
        fs::path root = dir / "sites";
        if (!fs::is_directory(root, ec)) continue;
        for (auto& src : fs::directory_iterator(root, ec)) {
            if (!src.is_directory()) continue;
            std::wstring nm = src.path().filename().wstring();
            if (!fs::is_regular_file(src.path() / (nm + L".toml"), ec)) continue;
            for (auto& prof : profiles) {
                fs::path dstDir = prof / nm;
                fs::path oldFrom; std::map<std::wstring, Copied> note;
                bool had = ReadNote(dstDir, oldFrom, note);
                bool mine = had && Lower(U8(oldFrom)) == Lower(U8(src.path()));
                if (fs::exists(dstDir, ec) && !had) continue;
                if (had && !mine) continue;
                fs::create_directories(dstDir, ec);
                std::set<std::wstring> now;
                for (auto& f : fs::directory_iterator(src.path(), ec)) {
                    if (!f.is_regular_file()) continue;
                    std::wstring fn = f.path().filename().wstring();
                    if (fn == kSiteNote) continue;
                    now.insert(fn);
                    fs::path dst = dstDir / fn;
                    bool okToWrite = !fs::exists(dst, ec) || (note.count(fn) && Same(dst, note[fn]));
                    if (!okToWrite) continue;
                    fs::copy_file(f.path(), dst, fs::copy_options::overwrite_existing, ec);
                    if (!ec) note[fn] = { fs::file_size(dst, ec), FileTicks(dst) };
                }
                for (auto it = note.begin(); it != note.end();) {
                    if (now.count(it->first)) { ++it; continue; }
                    fs::path dst = dstDir / it->first;
                    if (Same(dst, it->second)) { fs::remove(dst, ec); it = note.erase(it); }
                    else ++it;
                }
                WriteNote(dstDir, src.path(), note);
            }
        }
    }
    return true;
}
static DWORD WINAPI WaitForProfile(LPVOID) {
    for (int i = 0; i < 60; i++) {
        Sleep(5000);
        if (CopySitesTo(ProfileSites())) return 0;
    }
    return 0;
}
static void InstallSites() {
    bool any = false;
    std::error_code ec;
    for (auto& dir : mods::Dirs()) if (fs::is_directory(dir / "sites", ec)) { any = true; break; }
    auto profiles = ProfileSites();
    if (!profiles.empty()) CopySitesTo(profiles);
    else if (any) if (HANDLE t = CreateThread(nullptr, 0, WaitForProfile, nullptr, 0, nullptr)) CloseHandle(t);
}

// ------------------------------------------------------------------ Code mod loading & hot reload
struct Plugin { fs::path src, copy; long long stamp = 0; uintmax_t size = 0; HMODULE mod = nullptr; };
static std::vector<fs::path> g_dlls;
static std::vector<Plugin> g_plugins;
static fs::path g_hotDir;

static void Stamp(const fs::path& p, long long& tm, uintmax_t& sz) {
    std::error_code ec;
    tm = (long long)fs::last_write_time(p, ec).time_since_epoch().count();
    sz = fs::file_size(p, ec);
}
static HMODULE LoadCopy(Plugin& pl) {
    std::error_code ec;
    fs::create_directories(g_hotDir, ec);
    static int seq = 0;
    wchar_t tag[32];
    swprintf_s(tag, L"%d_", ++seq);
    pl.copy = g_hotDir / (std::wstring(tag) + pl.src.filename().wstring());
    if (!fs::copy_file(pl.src, pl.copy, fs::copy_options::overwrite_existing, ec)) return nullptr;
    return LoadLibraryW(pl.copy.c_str());
}
static void CollectPlugins() {
    std::error_code ec;
    for (auto& dir : mods::Dirs()) {
        std::vector<fs::path> in;
        for (auto& e : fs::directory_iterator(dir, ec)) {
            if (!e.is_regular_file()) continue;
            if (Lower(U8(e.path().extension())) != ".dll") continue;
            std::string nm = Lower(U8(e.path().filename()));
            if (nm == "version.dll" || nm == "coreloader.dll") continue;
            in.push_back(e.path());
        }
        std::sort(in.begin(), in.end());
        g_dlls.insert(g_dlls.end(), in.begin(), in.end());
    }
}
static DWORD WINAPI WatchPlugins(LPVOID) {
    std::error_code ec;
    for (;;) {
        Sleep(400);
        for (auto& pl : g_plugins) {
            if (!pl.mod) continue;
            long long tm = 0; uintmax_t sz = 0;
            Stamp(pl.src, tm, sz);
            if (!sz || (tm == pl.stamp && sz == pl.size)) continue;
            Sleep(150);
            Stamp(pl.src, tm, sz);
            if (!sz) continue;
            std::string why;
            if (!ml::DropModule(pl.mod, &why)) {
                Log("hot reload: %s stays loaded (%s)", U8(pl.src.filename()).c_str(), why.c_str());
                pl.stamp = tm; pl.size = sz; continue;
            }
            FreeLibrary(pl.mod);
            if (!pl.copy.empty()) fs::remove(pl.copy, ec);
            pl.mod = LoadCopy(pl);
            pl.stamp = tm; pl.size = sz;
            Log("hot reload: %s %s", U8(pl.src.filename()).c_str(), pl.mod ? "reloaded" : "failed to reload");
        }
    }
    return 0;
}
static DWORD WINAPI LoadPlugins(LPVOID) {
    mods::Report();
    if (g_dlls.empty()) return 0;
    const bool hot = cfg::ModderMode() && Lower(cfg::Get("mod_loader", "hot reload")) == "true";
    if (hot) {
        std::error_code ec;
        g_hotDir = g_game / "mods" / ".data" / "hot";
        fs::remove_all(g_hotDir, ec);
    }
    for (auto& p : g_dlls) {
        Plugin pl; pl.src = p;
        Stamp(p, pl.stamp, pl.size);
        HMODULE m = hot ? LoadCopy(pl) : LoadLibraryW(p.c_str());
        DWORD err = m ? 0 : GetLastError();
        std::lock_guard<std::mutex> lk(g_mx);
        if (m) Log("code mod loaded: %s", U8(p).c_str());
        else Log("code mod FAILED to load (error %lu): %s", err, U8(p).c_str());
        pl.mod = m;
        if (hot && m) g_plugins.push_back(pl);
    }
    if (hot && !g_plugins.empty()) if (HANDLE t = CreateThread(nullptr, 0, WatchPlugins, nullptr, 0, nullptr)) CloseHandle(t);
    return 0;
}

// ------------------------------------------------------------------ Resilient File Reader Override
static bool RelData(const std::string& p, std::string& rel) {
    std::string l = Lower(p);
    size_t i = l.rfind("/data/");
    if (i == std::string::npos) return false;
    rel = l.substr(i + 6);
    return !rel.empty();
}

struct GStr { const char* p; size_t n; union { char buf[16]; size_t cap; }; };
using ReadFn = uintptr_t(__fastcall*)(const GStr*, void*);
static ReadFn g_origRead = nullptr;

static uintptr_t __fastcall HkRead(const GStr* path, void* out) {
    std::string p;
    if (path && path->p && path->n < 4096) p.assign(path->p, path->n);
    std::string rel;
    if (!p.empty() && RelData(p, rel)) {
        if (cfg::ModderMode()) {
            std::lock_guard<std::mutex> lk(g_mx);
            if (g_seen.insert(rel).second) Log("read %s", rel.c_str());
        }
        auto it = g_over.find(rel);
        if (it != g_over.end()) {
            std::string alt = it->second;
            GStr s{};
            s.p = alt.data(); s.n = alt.size(); s.cap = alt.capacity();
            uintptr_t r = g_origRead(&s, out);
            if (r & 0xff) return r;
            Log("override %s failed, falling back to stock", rel.c_str());
        }
    }
    return g_origRead(path, out);
}

static uint8_t* FindReader() {
    auto base = (uint8_t*)GetModuleHandleW(nullptr);
    auto dos = (IMAGE_DOS_HEADER*)base;
    auto nt = (IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
    auto sec = IMAGE_FIRST_SECTION(nt);

    // Wildcard mask allows stack-frame size changes across builds while keeping the exact 19-byte prologue shape.
    static const int kPat[] = {
        0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x55,0x57,0x56,0x53,
        0x48,0x81,0xec,-1,-1,0x00,0x00,
        0x48,0x8d,0xbc,0x24,-1,-1,0x00,0x00,
        0x49,0x89,0xcc,0x48,0x8d,0x74,0x24,-1,0x48,0x89,0xd3
    };
    const size_t nPat = sizeof(kPat) / sizeof(kPat[0]);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++, sec++) {
        if (!(sec->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        uint8_t* s = base + sec->VirtualAddress;
        size_t n = sec->Misc.VirtualSize;
        for (size_t j = 0; j + nPat <= n; j++) {
            bool ok = true;
            for (size_t k = 0; k < nPat; k++) {
                if (kPat[k] >= 0 && s[j + k] != (uint8_t)kPat[k]) { ok = false; break; }
            }
            if (ok) return s + j;
        }
    }
    return nullptr;
}

static void WriteAbsJmp(uint8_t* at, const void* to) {
    at[0] = 0xFF; at[1] = 0x25; *(uint32_t*)(at + 2) = 0; *(const void**)(at + 6) = to;
}

static bool InstallReaderHook() {
    uint8_t* fn = FindReader();
    if (!fn) {
        Log("file reader signature not found: file overrides unavailable on this build");
        return false;
    }
    const size_t kStolen = 19;
    auto tramp = (uint8_t*)VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!tramp) return false;
    memcpy(tramp, fn, kStolen);
    WriteAbsJmp(tramp + kStolen, fn + kStolen);
    g_origRead = (ReadFn)tramp;
    DWORD old = 0;
    VirtualProtect(fn, kStolen, PAGE_EXECUTE_READWRITE, &old);
    WriteAbsJmp(fn, (void*)&HkRead);
    for (size_t i = 14; i < kStolen; i++) fn[i] = 0x90;
    VirtualProtect(fn, kStolen, old, &old);
    FlushInstructionCache(GetCurrentProcess(), fn, kStolen);
    ml::LoaderWrote(fn, kStolen);
    Log("file reader hooked at dirttown.exe+0x%llx", (unsigned long long)(fn - (uint8_t*)GetModuleHandleW(nullptr)));
    return true;
}

// ------------------------------------------------------------------ Crash handler
static LPTOP_LEVEL_EXCEPTION_FILTER g_prevFilter = nullptr;
static LONG WINAPI CrashNote(EXCEPTION_POINTERS* ep) {
    static volatile LONG once = 0;
    if (ep && ep->ExceptionRecord && InterlockedExchange(&once, 1) == 0 && g_log) {
        const EXCEPTION_RECORD* r = ep->ExceptionRecord;
        char mod[MAX_PATH] = "?"; uintptr_t off = (uintptr_t)r->ExceptionAddress;
        HMODULE hm = nullptr;
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               (LPCSTR)r->ExceptionAddress, &hm) && hm) {
            char full[MAX_PATH]; DWORD k = GetModuleFileNameA(hm, full, MAX_PATH);
            if (k && k < MAX_PATH) { const char* b = strrchr(full, '\\'); snprintf(mod, sizeof mod, "%s", b ? b + 1 : full); }
            off -= (uintptr_t)hm;
        }
        fprintf(g_log, "CRASH: exception 0x%08lX at %s+0x%llx (resilient loader %s)\n",
                (unsigned long)r->ExceptionCode, mod, (unsigned long long)off, DT_LOADER_VERSION);
        fflush(g_log);
    }
    return g_prevFilter ? g_prevFilter(ep) : EXCEPTION_CONTINUE_SEARCH;
}

extern "C" int CoreLoaderInit(const wchar_t* gameDir, const char* proxyNote) {
    try {
        g_game = gameDir ? fs::path(gameDir) : fs::path();
        if (g_game.empty()) {
            wchar_t exe[MAX_PATH] = {};
            GetModuleFileNameW(nullptr, exe, MAX_PATH);
            g_game = fs::path(exe).parent_path();
        }
        std::error_code ec;
        fs::create_directories(g_game / "mods", ec);
        g_log = _wfopen((g_game / "mods" / "modloader.log").c_str(), L"w");
        Log("Dirt Town Resilient Mod Loader %s | %s", DT_LOADER_VERSION, kVersionMark);
        if (proxyNote && *proxyNote) Log("bootstrap: %s", proxyNote);

        cfg::ReadOptions(g_game);
        mods::Prepare(g_game, DT_LOADER_VERSION, Log);
        kit::LoadMods(g_game, g_over, Log);
        cfg::Init(g_game.c_str(), Log);
        CollectPlugins();
        InstallSites();
        if (!g_over.empty()) InstallReaderHook();

        const auto& opt = cfg::Features();
        const bool runtime = !g_dlls.empty() || opt.spawner || opt.luau || opt.developer;
        Log("Plan: %zu override paths, %zu native plugins, spawner %s, extended Luau %s, developer tools %s, allow unpinned %s, workshop %s",
            g_over.size(), g_dlls.size(), opt.spawner ? "on" : "off", opt.luau ? "on" : "off",
            opt.developer ? "on" : "off", opt.allowUnpinnedMods ? "on" : "off", opt.workshopMods ? "on" : "off");

        ml::Init((uint8_t*)GetModuleHandleW(nullptr), Log);
        ml::SetSite(false, 0, 0, 0, 0);

        if (runtime) {
            g_prevFilter = SetUnhandledExceptionFilter(CrashNote);
            std::vector<std::string> plugins;
            for (auto& p : g_dlls) plugins.push_back(kit::ModName(p.parent_path()));
            if (!kit::PatchGame(Log, plugins) && !g_dlls.empty()) {
                Log("Warning: dynamic resolver found 0 runtime hook groups; some plugins may skip events.");
            }
        } else {
            Log("Files and official machines only. Gameplay integration inactive.");
        }

        if (!g_dlls.empty() || mods::NeedsReport()) {
            if (HANDLE t = CreateThread(nullptr, 0, LoadPlugins, nullptr, 0, nullptr)) CloseHandle(t);
            else Log("Could not start plugin worker");
        }
        return 1;
    } catch (const std::exception& e) {
        Log("CoreLoader startup stopped: %s", e.what());
    } catch (...) {
        Log("CoreLoader startup stopped unexpectedly");
    }
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD why, LPVOID) {
    if (why == DLL_PROCESS_ATTACH) DisableThreadLibraryCalls(h);
    return TRUE;
}
