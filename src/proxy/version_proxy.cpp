// Stage 1 static proxy DLL (version.dll):
// 1. Forwards all Windows system version.dll exports to C:\Windows\System32\version.dll.
// 2. Manages safe CoreLoader.dll auto-updating (WinHTTP + SHA-256 + .bak crash rollback).
// 3. Loads DirtTownLoader\CoreLoader.dll and forwards ModLoader* exports for MLBind() compatibility.

#include <windows.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

#ifndef DT_LOADER_VERSION
#define DT_LOADER_VERSION "4.1.0"
#endif
#ifndef DT_DEFAULT_UPDATE_REPO
#define DT_DEFAULT_UPDATE_REPO ""
#endif

// ------------------------------------------------------------------ System version.dll forwarding
static HMODULE g_realVersion = nullptr;
static std::once_flag g_forwardOnce;

#define VFN(name) static FARPROC p_##name = nullptr;
#define VERSION_FUNCS(X) \
    X(GetFileVersionInfoA) X(GetFileVersionInfoByHandle) X(GetFileVersionInfoExA) \
    X(GetFileVersionInfoExW) X(GetFileVersionInfoSizeA) X(GetFileVersionInfoSizeExA) \
    X(GetFileVersionInfoSizeExW) X(GetFileVersionInfoSizeW) X(GetFileVersionInfoW) \
    X(VerFindFileA) X(VerFindFileW) X(VerInstallFileA) X(VerInstallFileW) \
    X(VerLanguageNameA) X(VerLanguageNameW) X(VerQueryValueA) X(VerQueryValueW)

VERSION_FUNCS(VFN)

static void LoadRealVersion() {
    wchar_t sys[MAX_PATH];
    GetSystemDirectoryW(sys, MAX_PATH);
    std::wstring path = std::wstring(sys) + L"\\version.dll";
    g_realVersion = LoadLibraryW(path.c_str());
    if (!g_realVersion) return;
#define VGET(name) p_##name = GetProcAddress(g_realVersion, #name);
    VERSION_FUNCS(VGET)
}

#define FWD(ret, name, params, args) \
    extern "C" ret WINAPI proxy_##name params { \
        std::call_once(g_forwardOnce, LoadRealVersion); \
        return p_##name ? ((ret(WINAPI*)params)p_##name) args : (ret)0; \
    }

typedef const char* CSTR;
typedef const wchar_t* CWSTR;
FWD(BOOL, GetFileVersionInfoA, (CSTR a, DWORD b, DWORD c, LPVOID d), (a, b, c, d))
FWD(BOOL, GetFileVersionInfoW, (CWSTR a, DWORD b, DWORD c, LPVOID d), (a, b, c, d))
FWD(BOOL, GetFileVersionInfoByHandle, (DWORD a, HANDLE b, LPVOID c, DWORD d), (a, b, c, d))
FWD(BOOL, GetFileVersionInfoExA, (DWORD a, CSTR b, DWORD c, DWORD d, LPVOID e), (a, b, c, d, e))
FWD(BOOL, GetFileVersionInfoExW, (DWORD a, CWSTR b, DWORD c, DWORD d, LPVOID e), (a, b, c, d, e))
FWD(DWORD, GetFileVersionInfoSizeA, (CSTR a, LPDWORD b), (a, b))
FWD(DWORD, GetFileVersionInfoSizeW, (CWSTR a, LPDWORD b), (a, b))
FWD(DWORD, GetFileVersionInfoSizeExA, (DWORD a, CSTR b, LPDWORD c), (a, b, c))
FWD(DWORD, GetFileVersionInfoSizeExW, (DWORD a, CWSTR b, LPDWORD c), (a, b, c))
FWD(DWORD, VerFindFileA, (DWORD a, LPSTR b, LPSTR c, LPSTR d, LPSTR e, PUINT f, LPSTR g, PUINT h), (a, b, c, d, e, f, g, h))
FWD(DWORD, VerFindFileW, (DWORD a, LPWSTR b, LPWSTR c, LPWSTR d, LPWSTR e, PUINT f, LPWSTR g, PUINT h), (a, b, c, d, e, f, g, h))
FWD(DWORD, VerInstallFileA, (DWORD a, LPSTR b, LPSTR c, LPSTR d, LPSTR e, LPSTR f, LPSTR g, PUINT h), (a, b, c, d, e, f, g, h))
FWD(DWORD, VerInstallFileW, (DWORD a, LPWSTR b, LPWSTR c, LPWSTR d, LPWSTR e, LPWSTR f, LPWSTR g, PUINT h), (a, b, c, d, e, f, g, h))
FWD(DWORD, VerLanguageNameA, (DWORD a, LPSTR b, DWORD c), (a, b, c))
FWD(DWORD, VerLanguageNameW, (DWORD a, LPWSTR b, DWORD c), (a, b, c))
FWD(BOOL, VerQueryValueA, (LPCVOID a, CSTR b, LPVOID* c, PUINT d), (a, b, c, d))
FWD(BOOL, VerQueryValueW, (LPCVOID a, CWSTR b, LPVOID* c, PUINT d), (a, b, c, d))

// ------------------------------------------------------------------ CoreLoader forwarding
static HMODULE g_core = nullptr;
using CoreInitFn = int (*)(const wchar_t* gameDir, const char* proxyNote);
using ModLoaderApiFn = const void* (*)(int version);
using NoticeBottomFn = float (*)();
using VersionFn = const char* (*)();
using MachineDisplayFn = int (*)(const char* record, char* out, unsigned n);

static ModLoaderApiFn p_ModLoaderApi = nullptr;
static NoticeBottomFn p_NoticeBottom = nullptr;
static VersionFn p_Version = nullptr;
static MachineDisplayFn p_MachineDisplay = nullptr;

extern "C" const void* ModLoaderApi(int version) {
    return p_ModLoaderApi ? p_ModLoaderApi(version) : nullptr;
}
extern "C" float ModLoaderNoticeBottom() {
    return p_NoticeBottom ? p_NoticeBottom() : 0.0f;
}
extern "C" const char* ModLoaderVersion() {
    return p_Version ? p_Version() : DT_LOADER_VERSION;
}
extern "C" int ModLoaderMachineDisplay(const char* record, char* out, unsigned n) {
    return p_MachineDisplay ? p_MachineDisplay(record, out, n) : 0;
}

// ------------------------------------------------------------------ Helpers
namespace {

struct ProxyConfig {
    bool autoUpdate = true;
    bool offlineMode = false;
    std::string updateRepo = DT_DEFAULT_UPDATE_REPO;
    int connectTimeoutMs = 1500;
};

std::string Trim(std::string s) {
    auto ws = [](unsigned char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    while (!s.empty() && ws((unsigned char)s.front())) s.erase(s.begin());
    while (!s.empty() && ws((unsigned char)s.back())) s.pop_back();
    return s;
}

std::string Lower(std::string s) {
    for (char& c : s) c = (char)tolower((unsigned char)c);
    return s;
}

bool ParseBool(const std::string& v, bool def) {
    std::string l = Lower(Trim(v));
    if (l == "true" || l == "1" || l == "yes" || l == "on") return true;
    if (l == "false" || l == "0" || l == "no" || l == "off") return false;
    return def;
}

ProxyConfig LoadOrCreateConfig(const fs::path& loaderDir) {
    ProxyConfig cfg;
    fs::path cfgPath = loaderDir / "loader_config.ini";
    std::error_code ec;
    fs::create_directories(loaderDir, ec);

    if (!fs::exists(cfgPath, ec)) {
        std::ofstream out(cfgPath);
        if (out) {
            out << "# Dirt Town Resilient Mod Loader configuration\n";
            out << "# Set auto_update = false to disable all network update checks.\n";
            out << "auto_update = true\n\n";
            out << "# Optional GitHub repository (owner/repo) for CoreLoader.dll and hooks.json updates.\n";
            out << "update_repo = " << DT_DEFAULT_UPDATE_REPO << "\n\n";
            out << "# Set offline_mode = true to skip all network checks.\n";
            out << "offline_mode = false\n\n";
            out << "# Fast connection timeout in milliseconds so offline startup never hangs.\n";
            out << "connect_timeout_ms = 1500\n";
        }
        return cfg;
    }

    std::ifstream in(cfgPath);
    std::string line;
    while (std::getline(in, line)) {
        size_t hash = line.find('#');
        if (hash != std::string::npos) line.resize(hash);
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = Lower(Trim(line.substr(0, eq)));
        std::string v = Trim(line.substr(eq + 1));
        if (k == "auto_update") cfg.autoUpdate = ParseBool(v, cfg.autoUpdate);
        else if (k == "offline_mode") cfg.offlineMode = ParseBool(v, cfg.offlineMode);
        else if (k == "update_repo") cfg.updateRepo = v;
        else if (k == "connect_timeout_ms") {
            int t = atoi(v.c_str());
            if (t >= 300 && t <= 15000) cfg.connectTimeoutMs = t;
        }
    }
    return cfg;
}

std::string Sha256Bytes(const uint8_t* data, size_t len) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    DWORD objLen = 0, cb = 0;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return {};
    if (BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, (PUCHAR)&objLen, sizeof(objLen), &cb, 0) != 0) {
        BCryptCloseAlgorithmProvider(alg, 0);
        return {};
    }
    std::vector<uint8_t> obj(objLen);
    uint8_t digest[32] = {};
    bool ok = BCryptCreateHash(alg, &hash, obj.data(), objLen, nullptr, 0, 0) == 0 &&
              BCryptHashData(hash, (PUCHAR)data, (ULONG)len, 0) == 0 &&
              BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0;
    if (hash) BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(alg, 0);
    if (!ok) return {};
    char hex[65];
    for (int i = 0; i < 32; i++) sprintf_s(hex + i * 2, 3, "%02x", digest[i]);
    hex[64] = 0;
    return hex;
}

std::string Sha256File(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return {};
    std::vector<uint8_t> buf((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return Sha256Bytes(buf.data(), buf.size());
}

bool HttpGetUrl(const std::wstring& url, int timeoutMs, std::vector<uint8_t>& out, std::string& err) {
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {}, path[2048] = {};
    uc.lpszHostName = host; uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(url.c_str(), (DWORD)url.size(), 0, &uc)) { err = "invalid URL"; return false; }

    HINTERNET hSession = WinHttpOpen(L"DirtTownResilientLoader/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) { err = "WinHttpOpen failed"; return false; }
    int recvTimeout = (timeoutMs + 3500 > 5000) ? (timeoutMs + 3500) : 5000;
    WinHttpSetTimeouts(hSession, timeoutMs, timeoutMs, timeoutMs, recvTimeout);

    HINTERNET hConn = WinHttpConnect(hSession, host, uc.nPort, 0);
    if (!hConn) { WinHttpCloseHandle(hSession); err = "connect failed"; return false; }

    DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hReq = WinHttpOpenRequest(hConn, L"GET", path, nullptr, WINHTTP_NO_REFERER,
                                        WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!hReq) { WinHttpCloseHandle(hConn); WinHttpCloseHandle(hSession); err = "request failed"; return false; }

    WinHttpAddRequestHeaders(hReq, L"Accept: application/vnd.github+json\r\nUser-Agent: DirtTownResilientLoader",
                             (DWORD)-1, WINHTTP_ADDREQ_FLAG_ADD);

    bool ok = WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
              WinHttpReceiveResponse(hReq, nullptr);
    DWORD lastErr = ok ? 0 : GetLastError();
    DWORD status = 0, sz = sizeof(status);
    if (ok) WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &sz, nullptr);
    if (!ok || status != 200) {
        err = ok ? ("HTTP " + std::to_string(status))
                 : (lastErr == ERROR_WINHTTP_TIMEOUT ? "HTTP request timeout" : ("HTTP error " + std::to_string(lastErr)));
        WinHttpCloseHandle(hReq); WinHttpCloseHandle(hConn); WinHttpCloseHandle(hSession);
        return false;
    }

    out.clear();
    DWORD avail = 0;
    while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0) {
        if (out.size() + avail > 32 * 1024 * 1024) { err = "download too large"; out.clear(); break; }
        size_t cur = out.size();
        out.resize(cur + avail);
        DWORD got = 0;
        if (!WinHttpReadData(hReq, out.data() + cur, avail, &got)) { err = "read failed"; out.clear(); break; }
        out.resize(cur + got);
    }

    WinHttpCloseHandle(hReq);
    WinHttpCloseHandle(hConn);
    WinHttpCloseHandle(hSession);
    return !out.empty();
}

// Minimal JSON string field extractor (avoids pulling a JSON parser into the tiny proxy DLL).
std::string ExtractJsonField(const std::string& json, const std::string& key, size_t startPos = 0) {
    std::string pat = "\"" + key + "\"";
    size_t p = json.find(pat, startPos);
    if (p == std::string::npos) return {};
    p = json.find(':', p + pat.size());
    if (p == std::string::npos) return {};
    p = json.find('"', p + 1);
    if (p == std::string::npos) return {};
    size_t e = json.find('"', p + 1);
    if (e == std::string::npos) return {};
    return json.substr(p + 1, e - p - 1);
}

std::string FindAssetUrl(const std::string& json, const std::string& assetName) {
    size_t pos = 0;
    std::string needle = "\"name\":\"" + assetName + "\"";
    size_t p = json.find(needle);
    if (p == std::string::npos) {
        // GitHub API sometimes formats with space after colon
        std::string n2 = "\"name\": \"" + assetName + "\"";
        p = json.find(n2);
        if (p == std::string::npos) return {};
    }
    pos = p;
    return ExtractJsonField(json, "browser_download_url", pos);
}

std::string LookupSha256InSums(const std::string& sumsText, const std::string& fileName) {
    std::istringstream ss(sumsText);
    std::string line;
    while (std::getline(ss, line)) {
        line = Trim(line);
        if (line.size() < 66) continue;
        std::string hash = Lower(line.substr(0, 64));
        if (line.find(fileName, 64) != std::string::npos) return hash;
    }
    return {};
}

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n);
    return w;
}

std::string TryAutoUpdate(const fs::path& loaderDir, const ProxyConfig& cfg) {
    std::error_code ec;
    fs::path pending = loaderDir / ".init_pending";
    fs::path core = loaderDir / "CoreLoader.dll";
    fs::path bak = loaderDir / "CoreLoader.dll.bak";

    // Crash rollback guard: if previous init crashed before clearing .init_pending, restore .bak
    if (fs::exists(pending, ec)) {
        fs::remove(pending, ec);
        if (fs::exists(bak, ec)) {
            std::string badHash = Sha256File(core);
            fs::copy_file(bak, core, fs::copy_options::overwrite_existing, ec);
            if (!badHash.empty()) {
                std::ofstream b(loaderDir / ".bad_core_sha256");
                b << badHash;
            }
            return "rollback: restored CoreLoader.dll.bak after incomplete previous startup";
        }
    }

    if (!cfg.autoUpdate || cfg.offlineMode || cfg.updateRepo.empty() || cfg.updateRepo.find('/') == std::string::npos)
        return {};

    std::wstring apiUrl = L"https://api.github.com/repos/" + Utf8ToWide(cfg.updateRepo) + L"/releases/latest";
    std::vector<uint8_t> jsonBytes;
    std::string err;
    if (!HttpGetUrl(apiUrl, cfg.connectTimeoutMs, jsonBytes, err))
        return "auto-update skipped (" + err + ")";

    std::string json(jsonBytes.begin(), jsonBytes.end());
    std::string tag = ExtractJsonField(json, "tag_name");
    if (tag.empty()) return "auto-update: no tag in release response";

    std::string tagFile;
    {
        std::ifstream tf(loaderDir / ".installed_tag");
        std::getline(tf, tagFile);
        tagFile = Trim(tagFile);
    }
    if (tag == tagFile && fs::exists(core, ec))
        return "auto-update: up to date (" + tag + ")";

    std::string sumsUrl = FindAssetUrl(json, "sha256sums.txt");
    if (sumsUrl.empty()) return "auto-update skipped (release missing sha256sums.txt)";

    std::vector<uint8_t> sumsBytes;
    if (!HttpGetUrl(Utf8ToWide(sumsUrl), cfg.connectTimeoutMs, sumsBytes, err))
        return "auto-update skipped (sha256sums download: " + err + ")";
    std::string sumsText(sumsBytes.begin(), sumsBytes.end());

    std::string notes;
    // 1. Optional hooks.json update
    if (std::string hooksUrl = FindAssetUrl(json, "hooks.json"); !hooksUrl.empty()) {
        std::string expectedHash = LookupSha256InSums(sumsText, "hooks.json");
        std::vector<uint8_t> hBytes;
        if (!expectedHash.empty() && HttpGetUrl(Utf8ToWide(hooksUrl), cfg.connectTimeoutMs, hBytes, err)) {
            if (Sha256Bytes(hBytes.data(), hBytes.size()) == expectedHash) {
                std::ofstream out(loaderDir / "hooks.json", std::ios::binary);
                out.write((const char*)hBytes.data(), hBytes.size());
                notes += "hooks.json updated; ";
            }
        }
    }

    // 2. Optional CoreLoader.dll update (verified by SHA-256 and skip known-bad hash)
    if (std::string coreUrl = FindAssetUrl(json, "CoreLoader.dll"); !coreUrl.empty()) {
        std::string expectedHash = LookupSha256InSums(sumsText, "CoreLoader.dll");
        std::string curHash = fs::exists(core, ec) ? Sha256File(core) : "";
        std::string badHash;
        { std::ifstream bf(loaderDir / ".bad_core_sha256"); std::getline(bf, badHash); badHash = Trim(badHash); }

        if (!expectedHash.empty() && expectedHash != curHash && expectedHash != badHash) {
            std::vector<uint8_t> dllBytes;
            if (HttpGetUrl(Utf8ToWide(coreUrl), cfg.connectTimeoutMs, dllBytes, err)) {
                if (Sha256Bytes(dllBytes.data(), dllBytes.size()) == expectedHash) {
                    fs::path tmp = loaderDir / "CoreLoader.dll.tmp";
                    {
                        std::ofstream out(tmp, std::ios::binary);
                        out.write((const char*)dllBytes.data(), dllBytes.size());
                    }
                    if (fs::exists(core, ec)) fs::copy_file(core, bak, fs::copy_options::overwrite_existing, ec);
                    fs::rename(tmp, core, ec);
                    if (!ec) notes += "CoreLoader.dll updated to " + tag;
                } else {
                    notes += "CoreLoader.dll SHA-256 mismatch (rejected)";
                }
            }
        }
    }

    {
        std::ofstream tf(loaderDir / ".installed_tag");
        tf << tag;
    }
    return notes.empty() ? ("auto-update checked (" + tag + ")") : notes;
}

void StartupProxy() {
    wchar_t exePath[MAX_PATH] = {};
    if (!GetModuleFileNameW(nullptr, exePath, MAX_PATH)) return;
    fs::path gameDir = fs::path(exePath).parent_path();
    fs::path loaderDir = gameDir / "DirtTownLoader";

    ProxyConfig cfg = LoadOrCreateConfig(loaderDir);
    std::string note = TryAutoUpdate(loaderDir, cfg);

    fs::path corePath = loaderDir / "CoreLoader.dll";
    std::error_code ec;
    if (!fs::exists(corePath, ec) && fs::exists(gameDir / "CoreLoader.dll", ec))
        corePath = gameDir / "CoreLoader.dll";

    if (!fs::exists(corePath, ec)) {
        fs::create_directories(gameDir / "mods", ec);
        FILE* f = _wfopen((gameDir / "mods" / "modloader.log").c_str(), L"w");
        if (f) {
            fprintf(f, "Dirt Town Resilient Mod Loader %s\nERROR: CoreLoader.dll not found at %ls\n",
                    DT_LOADER_VERSION, corePath.c_str());
            fclose(f);
        }
        return;
    }

    // Mark init pending so if CoreLoader crashes during attach, next boot rolls back .bak
    {
        std::ofstream p(loaderDir / ".init_pending");
        p << "1";
    }

    g_core = LoadLibraryW(corePath.c_str());
    if (g_core) {
        p_ModLoaderApi = (ModLoaderApiFn)GetProcAddress(g_core, "ModLoaderApi");
        p_NoticeBottom = (NoticeBottomFn)GetProcAddress(g_core, "ModLoaderNoticeBottom");
        p_Version = (VersionFn)GetProcAddress(g_core, "ModLoaderVersion");
        p_MachineDisplay = (MachineDisplayFn)GetProcAddress(g_core, "ModLoaderMachineDisplay");
        auto init = (CoreInitFn)GetProcAddress(g_core, "CoreLoaderInit");
        if (init) init(gameDir.c_str(), note.c_str());
    }

    fs::remove(loaderDir / ".init_pending", ec);
}

// Run StartupProxy() at the game's PE entry point instead of inside DllMain so WinHTTP
// is never invoked under the Windows OS loader lock (where WinHttpSendRequest fails with ERROR_INVALID_STATE 5023).
static uint8_t* g_exeEntry = nullptr;
static uint8_t  g_exeSaved[14] = {};
static std::once_flag g_startupOnce;

static uintptr_t WINAPI OnExeEntry(void* a1, void* a2, void* a3, void* a4) {
    if (g_exeEntry) {
        DWORD old = 0;
        if (VirtualProtect(g_exeEntry, sizeof(g_exeSaved), PAGE_EXECUTE_READWRITE, &old)) {
            memcpy(g_exeEntry, g_exeSaved, sizeof(g_exeSaved));
            VirtualProtect(g_exeEntry, sizeof(g_exeSaved), old, &old);
            FlushInstructionCache(GetCurrentProcess(), g_exeEntry, sizeof(g_exeSaved));
        }
    }
    std::call_once(g_startupOnce, StartupProxy);
    using EntryFn = uintptr_t(WINAPI*)(void*, void*, void*, void*);
    return g_exeEntry ? ((EntryFn)g_exeEntry)(a1, a2, a3, a4) : 0;
}

static bool HookExeEntry() {
    auto* base = (uint8_t*)GetModuleHandleW(nullptr);
    if (!base) return false;
    auto* dos = (const IMAGE_DOS_HEADER*)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    auto* nt = (const IMAGE_NT_HEADERS64*)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || !nt->OptionalHeader.AddressOfEntryPoint) return false;

    uint8_t* entry = base + nt->OptionalHeader.AddressOfEntryPoint;
    DWORD old = 0;
    if (!VirtualProtect(entry, sizeof(g_exeSaved), PAGE_EXECUTE_READWRITE, &old)) return false;

    g_exeEntry = entry;
    memcpy(g_exeSaved, entry, sizeof(g_exeSaved));
    entry[0] = 0xFF;
    entry[1] = 0x25;
    *(uint32_t*)(entry + 2) = 0;
    uint64_t target = (uint64_t)&OnExeEntry;
    memcpy(entry + 6, &target, sizeof(target));
    VirtualProtect(entry, sizeof(g_exeSaved), old, &old);
    FlushInstructionCache(GetCurrentProcess(), entry, sizeof(g_exeSaved));
    return true;
}

}  // namespace

BOOL WINAPI DllMain(HINSTANCE h, DWORD why, LPVOID) {
    if (why != DLL_PROCESS_ATTACH) return TRUE;
    DisableThreadLibraryCalls(h);
    try {
        if (!HookExeEntry()) {
            std::call_once(g_startupOnce, StartupProxy);
        }
    } catch (...) {
    }
    return TRUE;
}
