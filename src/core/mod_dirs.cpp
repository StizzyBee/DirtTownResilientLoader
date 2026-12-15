// Where mods are (mod_dirs.h): mod folders and zipped mods in <game>\mods, as one list.
//
// A zip is unpacked once to mods\.unpacked\<zip name>\ and used from there like a folder; mods\.unpacked\<zip>.stamp
// remembers the zip's size and time, so it is unpacked again only when the zip changes, and its folder goes when
// the zip goes. Which folders inside a zip are mods: each folder that holds a mod.toml, an override\, sites\ or
// official\ folder, or a .dll (not a version.dll), and is not inside another one. So all of these work:
//   MyTruck.zip: mod.toml, machines\...                      (the mod itself, named after the zip)
//   MyTruck.zip: my_truck\mod.toml, ...                      (one folder: named after it)
//   MyTruck.zip: version.dll, mods\my_truck\mod.toml, ...    (a zip made to unpack into the game folder)
// A folder mods\<name> beats a zip with a mod of the same name (the player unpacked it and kept the zip).
#include "mod_dirs.h"
#include "kit.h"
#include "mod_config.h"
#include "official.h"
#include "inflate.h"
#include <windows.h>
#include <bcrypt.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <set>

namespace fs = std::filesystem;

namespace mods {
namespace {
void NoLog(const char*, ...) {}
LogFn Log = NoLog;
fs::path g_game, g_cache;
std::vector<fs::path> g_dirs;
int g_mine = 0;
std::string g_mineText;
struct Late { std::string name; int need; std::string text; };
std::vector<Late> g_late;                                 // mods that need a newer loader
std::vector<std::string> g_foreign;                       // made for other loaders: "name: why"
std::vector<std::string> g_broken;                        // zips that could not be used: "name: why"
std::vector<std::string> g_wrongGame;                     // made for other game versions: "name (made for ...)"
std::vector<std::string> g_misplaced;                     // game-format mods put in mods\: the game does not look there
std::string g_gameFolder;                                 // the game's own mods folder, for that message
std::string g_gameId, g_gameNum, g_branch, g_build;

std::string U8(const fs::path& p) { auto u = p.generic_u8string(); return std::string(u.begin(), u.end()); }
std::string Lower(std::string s) { for (auto& c : s) { c = (char)tolower((unsigned char)c); if (c == '\\') c = '/'; } return s; }
std::wstring Wide(const std::string& s, UINT cp = CP_UTF8) {
    int n = MultiByteToWideChar(cp, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n > 0 ? n : 0, L'\0');
    if (n > 0) MultiByteToWideChar(cp, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}
int g_handed = 0;                                          // mods whose machines the game loads itself (official\)
bool Parked(const fs::path& p) { auto n = p.filename().wstring(); return n.empty() || n[0] == L'.' || n[0] == L'_'; }
bool Ends(const std::string& s, const char* e) { size_t n = strlen(e); return s.size() >= n && !s.compare(s.size() - n, n, e); }

// a key of a mod.toml before its first [table]: its value without quotes
bool TopKey(const fs::path& toml, const char* key, std::string& val) {
    FILE* f = _wfopen(toml.c_str(), L"rb");
    if (!f) return false;
    char line[1024]; bool found = false; size_t kl = strlen(key), no = 0;
    while (!found && fgets(line, sizeof line, f)) {
        char* s = line;
        if (no++ == 0 && (uint8_t)s[0] == 0xEF && (uint8_t)s[1] == 0xBB && (uint8_t)s[2] == 0xBF) s += 3;
        while (*s == ' ' || *s == '\t') s++;
        if (*s == '[') break;
        if (strncmp(s, key, kl)) continue;
        char* q = s + kl;
        while (*q == ' ' || *q == '\t') q++;
        if (*q++ != '=') continue;
        while (*q == ' ' || *q == '\t') q++;
        std::string v;
        if (*q == '"' || *q == '\'') { char e = *q++; while (*q && *q != e && *q != '\n') v += *q++; }
        else while (*q && !isspace((unsigned char)*q) && *q != '#') v += *q++;
        val = v; found = true;
    }
    fclose(f);
    return found;
}

// ------------------------------------------------------------------ zip (PKWARE APPNOTE: stored and Deflate, zip64)
uint16_t R16(const uint8_t* p) { return uint16_t(p[0] | p[1] << 8); }
uint32_t R32(const uint8_t* p) { return uint32_t(p[0] | p[1] << 8 | p[2] << 16) | uint32_t(p[3]) << 24; }
uint64_t R64(const uint8_t* p) { return uint64_t(R32(p)) | uint64_t(R32(p + 4)) << 32; }

uint32_t Crc32(const std::string& d) {
    static uint32_t t[256]; static bool made = false;
    if (!made) {
        for (uint32_t i = 0; i < 256; i++) { uint32_t c = i; for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1; t[i] = c; }
        made = true;
    }
    uint32_t c = 0xFFFFFFFFu;
    for (unsigned char b : d) c = t[(c ^ b) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

struct ZEntry { std::string name; uint16_t flags = 0, method = 0, time = 0, date = 0; uint32_t crc = 0; uint64_t csize = 0, usize = 0, local = 0; };

struct Zip {
    FILE* f = nullptr;
    std::vector<ZEntry> e;
    std::string err;
    ~Zip() { if (f) fclose(f); }
    bool Open(const fs::path& p) {
        f = _wfopen(p.c_str(), L"rb");
        if (!f) { err = "it cannot be opened"; return false; }
        _fseeki64(f, 0, SEEK_END);
        long long size = _ftelli64(f);
        if (size < 22) { err = "it is not a zip"; return false; }
        long long tail = std::min<long long>(size, 65557);
        std::vector<uint8_t> b((size_t)tail);
        if (_fseeki64(f, size - tail, SEEK_SET) || fread(b.data(), 1, b.size(), f) != b.size()) { err = "it cannot be read"; return false; }
        long long eocd = -1;
        for (long long i = tail - 22; i >= 0; i--) if (R32(&b[(size_t)i]) == 0x06054b50) { eocd = i; break; }
        if (eocd < 0) { err = "it is not a zip (or it is cut short)"; return false; }
        const uint8_t* ed = &b[(size_t)eocd];
        uint64_t count = R16(ed + 10), cdSize = R32(ed + 12), cdOff = R32(ed + 16);
        if (count == 0xFFFF || cdSize == 0xFFFFFFFF || cdOff == 0xFFFFFFFF) {          // zip64
            uint8_t r[56];
            if (eocd < 20 || R32(ed - 20) != 0x07064b50) { err = "a zip64 without its locator"; return false; }
            if (_fseeki64(f, (long long)R64(ed - 20 + 8), SEEK_SET) || fread(r, 1, 56, f) != 56 || R32(r) != 0x06064b50) { err = "a broken zip64 record"; return false; }
            count = R64(r + 32); cdSize = R64(r + 40); cdOff = R64(r + 48);
        }
        if (cdOff + cdSize > (uint64_t)size || cdSize > (256ull << 20)) { err = "its list of files is broken"; return false; }
        std::vector<uint8_t> cd((size_t)cdSize);
        if (cdSize && (_fseeki64(f, (long long)cdOff, SEEK_SET) || fread(cd.data(), 1, cd.size(), f) != cd.size())) { err = "it cannot be read"; return false; }
        size_t q = 0;
        for (uint64_t i = 0; i < count; i++) {
            if (q + 46 > cd.size() || R32(&cd[q]) != 0x02014b50) { err = "its list of files is broken"; return false; }
            ZEntry z;
            z.flags = R16(&cd[q + 8]); z.method = R16(&cd[q + 10]); z.time = R16(&cd[q + 12]); z.date = R16(&cd[q + 14]);
            z.crc = R32(&cd[q + 16]); z.csize = R32(&cd[q + 20]); z.usize = R32(&cd[q + 24]); z.local = R32(&cd[q + 42]);
            size_t nl = R16(&cd[q + 28]), xl = R16(&cd[q + 30]), cl = R16(&cd[q + 32]);
            if (q + 46 + nl + xl + cl > cd.size()) { err = "its list of files is broken"; return false; }
            z.name.assign((const char*)&cd[q + 46], nl);
            for (size_t x = q + 46 + nl, xe = x + xl; x + 4 <= xe;) {                   // zip64 sizes
                size_t id = R16(&cd[x]), sz = R16(&cd[x + 2]), d = x + 4, k = d;
                if (d + sz > xe) break;
                if (id == 1) {
                    if (z.usize == 0xFFFFFFFF && k + 8 <= d + sz) { z.usize = R64(&cd[k]); k += 8; }
                    if (z.csize == 0xFFFFFFFF && k + 8 <= d + sz) { z.csize = R64(&cd[k]); k += 8; }
                    if (z.local == 0xFFFFFFFF && k + 8 <= d + sz) { z.local = R64(&cd[k]); k += 8; }
                }
                x = d + sz;
            }
            for (auto& c : z.name) if (c == '\\') c = '/';
            e.push_back(std::move(z));
            q += 46 + nl + xl + cl;
        }
        return true;
    }
    bool Read(const ZEntry& z, std::string& out, std::string& why) {
        if (z.flags & 1) { why = "it is password protected"; return false; }
        if (z.method != 0 && z.method != 8) { why = "it is packed with method " + std::to_string(z.method) + " (zip it again as a normal zip)"; return false; }
        if (z.usize > (1ull << 31) || z.csize > (1ull << 31)) { why = "it is too big"; return false; }
        uint8_t h[30];
        if (_fseeki64(f, (long long)z.local, SEEK_SET) || fread(h, 1, 30, f) != 30 || R32(h) != 0x04034b50) { why = "its header is broken"; return false; }
        if (_fseeki64(f, (long long)z.local + 30 + R16(h + 26) + R16(h + 28), SEEK_SET)) { why = "it cannot be read"; return false; }
        std::vector<uint8_t> b((size_t)z.csize);
        if (!b.empty() && fread(b.data(), 1, b.size(), f) != b.size()) { why = "it is cut short"; return false; }
        if (z.method == 0) out.assign((const char*)b.data(), b.size());
        else {
            dtz::Inflate in; in.in = b.data(); in.n = b.size(); in.out.reserve((size_t)z.usize);
            if (!in.Run()) { why = "it does not unpack"; return false; }
            out = std::move(in.out);
        }
        if (out.size() != z.usize || Crc32(out) != z.crc) { why = "it is damaged (size or checksum)"; return false; }
        return true;
    }
};

// a path inside a zip that stays inside the folder it is unpacked to
bool SafeName(const std::string& n) {
    if (n.empty() || n[0] == '/' || n.find(':') != std::string::npos) return false;
    for (unsigned char c : n) if (c < 0x20) return false;
    for (size_t a = 0; a < n.size();) {
        size_t b = n.find('/', a); if (b == std::string::npos) b = n.size();
        std::string part = n.substr(a, b - a);
        if (part == "." || part == ".." || (part.empty() && b != n.size())) return false;
        a = b + 1;
    }
    return true;
}

// the folders of a zip that are mods ("" = the zip itself), lower case, with their '/'
std::vector<std::string> Roots(const std::vector<ZEntry>& es) {
    std::set<std::string> c;
    for (auto& z : es) {
        std::string l = Lower(z.name);
        if (!SafeName(l)) continue;
        size_t sl = l.rfind('/');
        std::string dir = sl == std::string::npos ? "" : l.substr(0, sl + 1), file = l.substr(dir.size());
        if (file == "mod.toml" || (Ends(file, ".dll") && file != "version.dll")) c.insert(dir);
        for (const char* sub : { "override/", "sites/", "official/" }) {
            size_t at = l.find(sub);
            while (at != std::string::npos && at && l[at - 1] != '/') at = l.find(sub, at + 1);
            if (at != std::string::npos) c.insert(l.substr(0, at));
        }
    }
    std::vector<std::string> out;
    for (auto& r : c) {
        bool inner = false;
        for (auto& o : c) if (o.size() < r.size() && !r.compare(0, o.size(), o)) { inner = true; break; }
        if (!inner) out.push_back(r);
    }
    return out;
}

fs::path ZipPath(const std::string& name, bool utf8) {
    return fs::path(Wide(name, utf8 ? CP_UTF8 : 437));     // names without the UTF-8 flag are DOS code page 437
}

void SetTime(const fs::path& p, uint16_t time, uint16_t date) {
    SYSTEMTIME st{};
    st.wYear = WORD(1980 + (date >> 9)); st.wMonth = WORD((date >> 5) & 15); st.wDay = WORD(date & 31);
    st.wHour = WORD(time >> 11); st.wMinute = WORD((time >> 5) & 63); st.wSecond = WORD((time & 31) * 2);
    FILETIME lt, ft;
    if (!SystemTimeToFileTime(&st, &lt) || !LocalFileTimeToFileTime(&lt, &ft)) return;
    HANDLE h = CreateFileW(p.c_str(), FILE_WRITE_ATTRIBUTES, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    SetFileTime(h, nullptr, nullptr, &ft);
    CloseHandle(h);
}

std::string Stamp(const fs::path& zip) {
    std::error_code ec;
    return std::to_string(fs::file_size(zip, ec)) + " " + std::to_string((long long)fs::last_write_time(zip, ec).time_since_epoch().count()) + " 1";
}

// the zip's mods as folders in the cache (unpacked now when it changed): original-case root paths
bool Unpack(const fs::path& zip, std::vector<fs::path>& roots, const std::wstring& cacheStem = L"") {
    std::error_code ec;
    std::wstring stem = cacheStem.empty() ? zip.stem().wstring() : cacheStem;
    fs::path dir = g_cache / stem, stampFile = g_cache / (stem + L".stamp");
    const std::string stamp = Stamp(zip), zn = U8(zip.filename());
    // unchanged since it was unpacked: the stamp lists its roots
    if (FILE* f = _wfopen(stampFile.c_str(), L"rb")) {
        char line[2048]; std::vector<fs::path> r; bool same = false, first = true;
        while (fgets(line, sizeof line, f)) {
            std::string s = line;
            while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
            if (first) { same = s == stamp; first = false; continue; }
            if (!s.empty() && s[0] == '/') r.push_back(dir / ZipPath(s.substr(1), true));
        }
        fclose(f);
        if (same && fs::is_directory(dir, ec)) { roots = r; return true; }
    }
    fs::remove_all(dir, ec);
    fs::remove(stampFile, ec);

    Zip z;
    if (!z.Open(zip)) { Log("mods: %s not used: %s", zn.c_str(), z.err.c_str()); g_broken.push_back(zn + ": " + z.err); return false; }
    std::vector<std::string> lr = Roots(z.e);
    if (lr.empty()) {
        Log("mods: %s holds no mod this loader reads (no mod.toml, override\\, sites\\ or .dll in it)", zn.c_str());
        g_foreign.push_back(zn + ": no mod this loader reads in it (made for another loader?)");
        return false;
    }
    fs::path part = g_cache / (stem + L".unpacking~");
    fs::remove_all(part, ec);
    fs::create_directories(part, ec);
    std::map<std::string, std::string> cased;              // lower root -> as written in the zip
    int n = 0, bad = 0;
    for (auto& e : z.e) {
        std::string l = Lower(e.name);
        const std::string* root = nullptr;
        for (auto& r : lr) if (!l.compare(0, r.size(), r)) { root = &r; break; }
        if (!root) continue;                                // outside every mod (a version.dll, a readme)
        if (!cased.count(*root)) cased[*root] = e.name.substr(0, root->size());
        if (!SafeName(l)) { Log("mods: %s: %s skipped (a path that leaves its folder)", zn.c_str(), e.name.c_str()); bad++; continue; }
        if (Ends(l, "/")) continue;                         // a folder
        std::string data, why;
        if (!z.Read(e, data, why)) { Log("mods: %s: %s not unpacked: %s", zn.c_str(), e.name.c_str(), why.c_str()); bad++; continue; }
        fs::path out = part / ZipPath(e.name, e.flags & 0x800);
        fs::create_directories(out.parent_path(), ec);
        FILE* f = _wfopen(out.c_str(), L"wb");
        if (!f) { Log("mods: %s: %s cannot be written to %s", zn.c_str(), e.name.c_str(), U8(out).c_str()); bad++; continue; }
        bool ok = data.empty() || fwrite(data.data(), 1, data.size(), f) == data.size();
        fclose(f);
        if (!ok) { Log("mods: %s: %s not written (disk full?)", zn.c_str(), e.name.c_str()); bad++; continue; }
        SetTime(out, e.time, e.date);
        n++;
    }
    if (bad) { fs::remove_all(part, ec); Log("mods: %s not used: %d file(s) in it could not be unpacked (see above)", zn.c_str(), bad); g_broken.push_back(zn + ": " + std::to_string(bad) + " file(s) in it could not be unpacked"); return false; }
    fs::rename(part, dir, ec);
    if (ec) { Log("mods: %s: the unpacked copy could not be moved into place (%s)", zn.c_str(), ec.message().c_str()); fs::remove_all(part, ec); return false; }
    std::string list;
    if (FILE* f = _wfopen(stampFile.c_str(), L"wb")) {
        fprintf(f, "%s\n", stamp.c_str());
        for (auto& r : lr) {
            fprintf(f, "/%s\n", U8(ZipPath(cased[r], true)).c_str());
            roots.push_back(dir / ZipPath(cased[r], true));
        }
        fclose(f);
    }
    Log("mods: %s unpacked to %s (%d files)", zn.c_str(), U8(dir).c_str(), n);
    return true;
}

// ------------------------------------------------------------------ notices
std::mutex g_nmx;
std::vector<std::string> g_queue;
bool g_showing = false;
DWORD WINAPI ShowNotices(LPVOID) {
    for (;;) {
        std::string t;
        {
            std::lock_guard<std::mutex> lk(g_nmx);
            if (g_queue.empty()) { g_showing = false; return 0; }
            t = g_queue.front(); g_queue.erase(g_queue.begin());
        }
        MessageBoxW(nullptr, Wide(t).c_str(), L"Dirt Town Mod Loader", MB_OK | MB_ICONWARNING | MB_TOPMOST | MB_SETFOREGROUND);
    }
}
}  // namespace

int VersionKey(const char* v) {
    int a = 0, b = 0, c = 0; sscanf(v, "%d.%d.%d", &a, &b, &c);
    return a * 10000 + b * 100 + c;
}

void Notice(const std::string& key0, const std::string& text) {
    std::string key = key0;
    for (auto& c : key) if (c == '\n' || c == '\r') c = ' ';
    std::lock_guard<std::mutex> lk(g_nmx);
    fs::path mark = g_game / "mods" / "modloader_notices.txt";
    if (FILE* f = _wfopen(mark.c_str(), L"rb")) {
        char line[4096]; bool seen = false;
        while (!seen && fgets(line, sizeof line, f)) {
            std::string s = line;
            while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
            seen = s == key;
        }
        fclose(f);
        if (seen) { Log("notice shown before (%s): not again", key.c_str()); return; }
    }
    if (FILE* f = _wfopen(mark.c_str(), L"ab")) { fprintf(f, "%s\n", key.c_str()); fclose(f); }
    Log("notice for the player: %s", text.c_str());
    g_queue.push_back(text + "\n\nThis message shows once (mods\\modloader.log has the details).");
    if (!g_showing) {
        if (HANDLE h = CreateThread(nullptr, 0, ShowNotices, nullptr, 0, nullptr)) { CloseHandle(h); g_showing = true; }
    }
}

// ------------------------------------------------------------------ which game this is
namespace {
bool Hex(const char* s, size_t n) {
    for (size_t i = 0; i < n; i++) if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'))) return false;
    return true;
}
bool Dotted(const char* s, size_t n) {                    // "0.1.0"
    int dots = 0;
    for (size_t i = 0; i < n; i++) { if (s[i] == '.') dots++; else if (s[i] < '0' || s[i] > '9') return false; }
    return n >= 3 && dots >= 1 && s[0] != '.' && s[n - 1] != '.';
}
// The game names its own build in its read-only data: a 12-digit hex id (its source's commit, "9b728dc85f75") next
// to its version ("0.1.0"), in several places (the menu's corner, --version, the crash report). The id is the
// 12-hex string that is there most often, and the version is the dotted number right beside one of them.
void ReadGameId() {
    auto base = (const uint8_t*)GetModuleHandleW(nullptr);
    auto nt = (const IMAGE_NT_HEADERS*)(base + ((const IMAGE_DOS_HEADER*)base)->e_lfanew);
    auto sec = IMAGE_FIRST_SECTION(nt);
    std::map<std::string, int> seen;
    std::map<std::string, std::string> beside;
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++, sec++) {
        if ((sec->Characteristics & (IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_WRITE)) || !(sec->Characteristics & IMAGE_SCN_CNT_INITIALIZED_DATA)) continue;
        const char* s = (const char*)base + sec->VirtualAddress;
        size_t n = sec->Misc.VirtualSize;
        if (sec->SizeOfRawData < n) n = sec->SizeOfRawData;
        for (size_t j = 1; j + 13 < n; j++) {
            if (s[j - 1] != 0 || s[j + 12] != 0 || !Hex(s + j, 12)) continue;
            std::string id(s + j, 12);
            seen[id]++;
            size_t a = j + 13, e = a;                     // the string after it, then the one before it
            while (e < n && s[e] && e - a < 16) e++;
            if (e < n && !s[e] && Dotted(s + a, e - a)) beside[id] = std::string(s + a, e - a);
            if (j >= 2) {
                size_t b = j - 2;
                while (b > 0 && s[b - 1] && j - 1 - b < 16) b--;
                if (Dotted(s + b, j - 1 - b) && !beside.count(id)) beside[id] = std::string(s + b, j - 1 - b);
            }
        }
    }
    int best = 1;
    for (auto& [id, c] : seen) if (c > best || (c == best && !g_gameId.empty() && beside.count(id) && !beside.count(g_gameId))) { best = c; g_gameId = id; }
    if (!g_gameId.empty() && beside.count(g_gameId)) g_gameNum = beside[g_gameId];
}
// steamapps\appmanifest_<app>.acf two folders up from the game: the branch the player picked (UserConfig BetaKey;
// no key = public) and the Steam build id installed
void ReadSteam(const fs::path& game) {
    fs::path acf = game.parent_path().parent_path() / "appmanifest_5275590.acf";
    FILE* f = _wfopen(acf.c_str(), L"rb");
    if (!f) return;
    std::string t; char b[4096]; size_t r;
    while ((r = fread(b, 1, sizeof b, f)) > 0) t.append(b, r);
    fclose(f);
    auto val = [&](size_t from, size_t to, const char* key) -> std::string {
        std::string k = std::string("\"") + key + "\"";
        size_t i = t.find(k, from);
        if (i == std::string::npos || i >= to) return "";
        size_t a = t.find('"', i + k.size()); if (a == std::string::npos) return "";
        size_t e = t.find('"', a + 1); if (e == std::string::npos) return "";
        return t.substr(a + 1, e - a - 1);
    };
    g_build = val(0, t.size(), "buildid");
    for (const char* blk : { "UserConfig", "MountedConfig" }) {
        size_t i = t.find(std::string("\"") + blk + "\"");
        if (i == std::string::npos) continue;
        size_t e = t.find('}', i);
        g_branch = val(i, e == std::string::npos ? t.size() : e, "BetaKey");
        if (g_branch.empty()) g_branch = "public";
        break;
    }
}
bool GameFits(const std::vector<std::string>& list) {
    if (list.empty()) return true;
    for (auto& g : list) {
        if (g == "any") return true;
        if (g.size() >= 7 && g.size() <= g_gameId.size() && !g_gameId.compare(0, g.size(), g)) return true;
    }
    return false;
}
}  // namespace

const std::string& GameId() { return g_gameId; }
const std::string& GameNumber() { return g_gameNum; }
const std::string& SteamBranch() { return g_branch; }
const std::string& SteamBuild() { return g_build; }


namespace {
// ---- the game's own mods (game builds since d688fe6ae923): %APPDATA%\Dirt Town\<Steam account>\mods\<folder>\mod.toml
// with format = 1. A mod of ours may carry its machines in that format too, in <mod>\official\<folder>\: on such a
// game that copy goes to the game's mods folder (each account's that has one) and the loader's own version of the mod
// is not loaded. The copies carry a .modloader file (the game ignores it): only those are updated or taken away.
bool g_gameMods = false;
bool g_scanComplete = false;
int g_gameFormat = 0;                                     // the mod format the game reads (1 since d688, 2 since 48a77946f76f)
std::vector<std::string> g_official;                      // "folder (mod)" installed or up to date this start
std::vector<std::string> g_oldFormat;                     // "mod: folder (format N)" not copied: the game reads another format

// the bytes right after text in the game's read-only data ("" when it is not there)
std::string ImageAfter(const char* text, size_t n) {
    auto base = (const uint8_t*)GetModuleHandleW(nullptr);
    auto nt = (const IMAGE_NT_HEADERS*)(base + ((const IMAGE_DOS_HEADER*)base)->e_lfanew);
    auto sec = IMAGE_FIRST_SECTION(nt);
    size_t k = strlen(text);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++, sec++) {
        if ((sec->Characteristics & (IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_WRITE)) || !(sec->Characteristics & IMAGE_SCN_CNT_INITIALIZED_DATA)) continue;
        const char* s = (const char*)base + sec->VirtualAddress;
        size_t m = sec->Misc.VirtualSize < sec->SizeOfRawData ? sec->Misc.VirtualSize : sec->SizeOfRawData;
        for (size_t j = 0; j + k + n <= m; j++) if (s[j] == text[0] && !memcmp(s + j, text, k)) return std::string(s + j + k, n);
    }
    return "";
}
// the game's own refusal line names the format it reads: "mod.toml: written for mod format %d, this game reads 2"
int ReadGameFormat() {
    std::string d = ImageAfter(", this game reads ", 2);
    if (d.empty() || d[0] < '1' || d[0] > '9') return 1;  // not found: the first builds with mods read format 1
    return (d.size() > 1 && d[1] >= '0' && d[1] <= '9') ? (d[0] - '0') * 10 + (d[1] - '0') : d[0] - '0';
}

bool ImageHas(const char* text) {
    auto base = (const uint8_t*)GetModuleHandleW(nullptr);
    auto nt = (const IMAGE_NT_HEADERS*)(base + ((const IMAGE_DOS_HEADER*)base)->e_lfanew);
    auto sec = IMAGE_FIRST_SECTION(nt);
    size_t k = strlen(text);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++, sec++) {
        if ((sec->Characteristics & (IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_WRITE)) || !(sec->Characteristics & IMAGE_SCN_CNT_INITIALIZED_DATA)) continue;
        const char* s = (const char*)base + sec->VirtualAddress;
        size_t n = sec->Misc.VirtualSize < sec->SizeOfRawData ? sec->Misc.VirtualSize : sec->SizeOfRawData;
        for (size_t j = 0; j + k <= n; j++) if (s[j] == text[0] && !memcmp(s + j, text, k)) return true;
    }
    return false;
}
std::vector<fs::path> GameModDirs() {                     // every account's mods folder the game made
    std::vector<fs::path> out;
    wchar_t app[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"APPDATA", app, MAX_PATH);
    if (!n || n >= MAX_PATH) return out;
    std::error_code ec;
    for (auto& e : fs::directory_iterator(fs::path(app) / L"Dirt Town", ec)) {
        if (!e.is_directory(ec)) continue;
        if (fs::is_directory(e.path() / L"mods", ec)) { out.push_back(e.path() / L"mods"); continue; }
        // a Steam account's folder (all digits) without mods yet: make it, so mods work on the first start too
        std::wstring nm = e.path().filename().wstring();
        bool acct = !nm.empty();
        for (wchar_t c : nm) if (c < L'0' || c > L'9') acct = false;
        std::error_code e2;
        if (acct && fs::create_directory(e.path() / L"mods", e2)) {
            Log("game: made the game's mods folder %s", U8(e.path() / L"mods").c_str());
            out.push_back(e.path() / L"mods");
        }
    }
    return out;
}

bool IsSafeModId(const std::string& s) {
    if (s.empty() || s.size() > 64) return false;
    for (unsigned char c : s) {
        if (!isalnum(c) && c != '_' && c != '-') return false;
    }
    return true;
}
std::string ModIdOf(const fs::path& d) {
    std::error_code ec;
    std::string id;
    if (fs::is_regular_file(d / "mod.toml", ec) && TopKey(d / "mod.toml", "id", id) && IsSafeModId(id)) {
        return id;
    }
    return U8(d.filename());
}
bool HasCodeDll(const fs::path& d) {
    std::error_code ec;
    for (auto it = fs::directory_iterator(d, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        std::string f = Lower(U8(it->path().filename()));
        if (it->is_regular_file(ec) && Ends(f, ".dll") && f != "version.dll" && f != "coreloader.dll") return true;
    }
    return false;
}
bool HasLoaderPayload(const fs::path& d) {
    std::error_code ec;
    if (fs::is_directory(d / "override", ec) || fs::is_directory(d / "sites", ec) ||
        fs::is_directory(d / "official", ec)) return true;
    if (HasCodeDll(d)) return true;
    std::string fv;
    if (fs::is_regular_file(d / "mod.toml", ec) && !TopKey(d / "mod.toml", "format", fv)) return true;
    return false;
}
bool LooksLikeNativeWorkshopItem(const fs::path& d) {
    std::error_code ec;
    if (fs::is_regular_file(d / "workshop.toml", ec) || fs::is_regular_file(d / ".workshop.toml", ec) ||
        fs::is_regular_file(d / "mod.toml", ec)) return true;
    for (auto it = fs::directory_iterator(d, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        std::string f = Lower(U8(it->path().filename()));
        if (it->is_regular_file(ec) && Ends(f, ".toml")) return true;
    }
    return false;
}
void AddLibrarySteamApps(const fs::path& steamApps, std::set<std::string>& seen, std::vector<fs::path>& out) {
    std::error_code ec;
    if (!fs::is_directory(steamApps, ec)) return;
    fs::path can = fs::weakly_canonical(steamApps, ec);
    std::string key = Lower(U8(can.empty() ? steamApps : can));
    if (seen.insert(key).second) out.push_back(steamApps);
}
void ParseVdfLibraries(const fs::path& vdf, std::set<std::string>& seen, std::vector<fs::path>& out) {
    FILE* f = _wfopen(vdf.c_str(), L"rb");
    if (!f) return;
    std::string t; char b[4096]; size_t r;
    while ((r = fread(b, 1, sizeof b, f)) > 0) t.append(b, r);
    fclose(f);
    size_t pos = 0;
    while ((pos = t.find("\"path\"", pos)) != std::string::npos) {
        pos += 6;
        size_t a = t.find('"', pos); if (a == std::string::npos) break;
        size_t e = a + 1;
        std::string raw;
        while (e < t.size() && t[e] != '"') {
            if (t[e] == '\\' && e + 1 < t.size()) {
                if (t[e + 1] == '\\' || t[e + 1] == '"') { raw += t[e + 1]; e += 2; continue; }
            }
            raw += t[e++];
        }
        if (!raw.empty()) {
            fs::path lib(Wide(raw));
            AddLibrarySteamApps(lib / "steamapps", seen, out);
        }
        pos = e + 1;
    }
}
std::vector<fs::path> WorkshopContentRoots(const fs::path& game) {
    std::set<std::string> seen;
    std::vector<fs::path> apps;
    fs::path gameApps = game.parent_path().parent_path();
    AddLibrarySteamApps(gameApps, seen, apps);
    ParseVdfLibraries(gameApps / "libraryfolders.vdf", seen, apps);
    ParseVdfLibraries(gameApps.parent_path() / "config" / "libraryfolders.vdf", seen, apps);

    wchar_t steamReg[MAX_PATH] = {};
    DWORD sz = sizeof(steamReg);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", RRF_RT_REG_SZ, nullptr, steamReg, &sz) == ERROR_SUCCESS && steamReg[0]) {
        fs::path sp(steamReg);
        AddLibrarySteamApps(sp / "steamapps", seen, apps);
        ParseVdfLibraries(sp / "steamapps" / "libraryfolders.vdf", seen, apps);
        ParseVdfLibraries(sp / "config" / "libraryfolders.vdf", seen, apps);
    }

    std::error_code ec;
    std::vector<fs::path> roots;
    for (auto& sa : apps) {
        fs::path wr = sa / "workshop" / "content" / "5275590";
        if (fs::is_directory(wr, ec)) roots.push_back(wr);
    }
    return roots;
}

// a folder in mods that is not a mod itself, but holds one deeper (unzipped one folder too deep):
// the outermost folders under it with a mod.toml, override\ or sites\ (official\ copies are skipped)
bool IsModDir(const fs::path& d) {
    std::error_code ec;
    if (fs::is_regular_file(d / "mod.toml", ec) || fs::is_directory(d / "override", ec) || fs::is_directory(d / "sites", ec) ||
        fs::is_directory(d / "official", ec)) return true;
    return HasCodeDll(d);
}
void NestedMods(const fs::path& d, int depth, std::vector<fs::path>& out) {
    std::error_code ec;
    for (auto& e : fs::directory_iterator(d, ec)) {
        if (!e.is_directory(ec) || Parked(e.path()) || Lower(U8(e.path().filename())) == "official") continue;
        if (fs::is_regular_file(e.path() / "mod.toml", ec)) out.push_back(e.path());
        else if (depth > 1) NestedMods(e.path(), depth - 1, out);
    }
}
// A wrapper is either an official package or a loader mod. Never silently run an
// incompatible wrapper's old DLL because a format was refused or a copy failed.
bool InstallOfficial(const std::string& mod, const fs::path& dir, const std::vector<fs::path>& targets,
                     std::set<std::wstring>& mine) {
    std::error_code ec;
    bool installed = false, matched = false;
    for (auto& e : fs::directory_iterator(dir / "official", ec)) {
        const auto src = e.path();
        if (!e.is_directory(ec) || !fs::is_regular_file(src / "mod.toml", ec)) continue;
        std::string fv;
        if (!TopKey(src / "mod.toml", "format", fv) || fv != std::to_string(g_gameFormat)) continue;
        matched = true;
        for (auto& t : targets) {
            auto dst = t / src.filename();
            if (!mine.insert(Wide(Lower(U8(dst)))).second) {
                Log("official: duplicate destination for %s, keeping the first package", mod.c_str());
                continue;
            }
            if (official::Sync(src, dst, Log)) installed = true;
            else g_broken.push_back(mod + " (official install failed, see modloader.log)");
        }
    }
    if (ec && ec != std::errc::no_such_file_or_directory) {
        g_broken.push_back(mod + " (could not read official folder)");
    } else if (!matched) {
        g_oldFormat.push_back(mod);
        Log("official: %s has no format %d payload, skipped", mod.c_str(), g_gameFormat);
    } else if (targets.empty()) Log("official: %s pending a player profile", mod.c_str());
    if (installed) g_official.push_back(mod);
    return installed;
}
}  // namespace


bool GameHasMods() { return g_gameMods; }
int GameModFormat() { return g_gameFormat; }
const std::vector<std::string>& OfficialCopies() { return g_official; }

void Prepare(const fs::path& game, const char* loaderVersion, LogFn log) {
    if (log) Log = log;
    g_game = game; g_cache = game / "mods" / ".unpacked";
    ReadGameId(); ReadSteam(game);
    Log("game: Dirt Town %s %s, Steam branch %s, Steam build %s", g_gameNum.empty() ? "?" : g_gameNum.c_str(),
        g_gameId.empty() ? "(its build id was not found)" : g_gameId.c_str(),
        g_branch.empty() ? "(not from Steam)" : g_branch.c_str(), g_build.empty() ? "?" : g_build.c_str());
    g_mineText = loaderVersion; g_mine = VersionKey(loaderVersion);
    g_gameMods = ImageHas("mod: loaded");
    g_gameFormat = g_gameMods ? ReadGameFormat() : 0;
    g_oldFormat.clear(); g_official.clear();
    std::vector<fs::path> gameMods = g_gameMods ? GameModDirs() : std::vector<fs::path>();
    if (gameMods.size() == 1) { auto w = fs::path(gameMods[0]).make_preferred().u8string(); g_gameFolder.assign(w.begin(), w.end()); }
    std::set<std::wstring> mine;                           // the game mods folders' copies still wanted
    if (g_gameMods) Log("game: it has its own mods, format %d (%zu mods folder%s): mods with an official folder of that format go there",
                        g_gameFormat, gameMods.size(), gameMods.size() == 1 ? "" : "s");
    std::error_code ec;
    fs::path root = game / "mods";
    struct Mod { std::string name, low; fs::path dir; std::string zip, workshopId; bool fromWorkshop = false; };
    struct WsZip { fs::path zip; std::wstring cacheStem; std::string itemId; };
    struct WsFolder { std::string itemId; fs::path dir; };
    std::vector<Mod> all;
    std::set<std::string> taken;
    bool scanComplete = true;
    std::vector<fs::path> zips;
    std::vector<WsZip> wsZips;
    std::vector<WsFolder> wsFolders;
    int wsNative = 0;
    // A real top-level folder wins over a duplicate inside another folder,
    // independent of directory iteration order.
    std::vector<fs::path> nested;
    for (auto& e : fs::directory_iterator(root, ec)) {
        if (Parked(e.path())) continue;
        if (e.is_directory()) {
            std::string nm = ModIdOf(e.path());
            if (!IsModDir(e.path())) {
                NestedMods(e.path(), 3, nested);
                continue;
            }
            all.push_back({ nm, Lower(nm), e.path(), "", "", false });
            taken.insert(Lower(nm));
        } else if (e.is_regular_file() && Lower(U8(e.path().extension())) == ".zip") zips.push_back(e.path());
    }
    if (ec) scanComplete = false;
    std::sort(nested.begin(), nested.end());
    for (auto& d : nested) {
        auto id = ModIdOf(d);
        if (!taken.insert(Lower(id)).second) {
            Log("skip duplicate nested folder %s", U8(d).c_str());
            continue;
        }
        all.push_back({ id, Lower(id), d, "", "", false });
    }
    // Discover Steam Workshop items (AppID 5275590) when enabled
    if (cfg::Features().workshopMods) {
        std::vector<fs::path> wsRoots = WorkshopContentRoots(game);
        for (auto& wr : wsRoots) {
            std::vector<fs::path> itemDirs;
            std::error_code wec;
            for (auto& item : fs::directory_iterator(wr, wec)) {
                if (item.is_directory(wec) && !Parked(item.path())) itemDirs.push_back(item.path());
            }
            std::sort(itemDirs.begin(), itemDirs.end());
            int wsLoaderInRoot = 0, wsNativeInRoot = 0;
            for (auto& itemDir : itemDirs) {
                std::string itemId = U8(itemDir.filename());
                bool hadAnyLoader = false;
                for (auto& f : fs::directory_iterator(itemDir, wec)) {
                    if (f.is_regular_file(wec) && Lower(U8(f.path().extension())) == ".zip") {
                        std::wstring stem = L"ws_" + itemDir.filename().wstring() + L"_" + f.path().stem().wstring();
                        wsZips.push_back({ f.path(), stem, itemId });
                        hadAnyLoader = true;
                    }
                }
                if (HasLoaderPayload(itemDir)) {
                    wsFolders.push_back({ itemId, itemDir });
                    hadAnyLoader = true;
                } else {
                    std::vector<fs::path> wsNested;
                    NestedMods(itemDir, 3, wsNested);
                    std::sort(wsNested.begin(), wsNested.end());
                    for (auto& d : wsNested) {
                        std::string fv;
                        if (TopKey(d / "mod.toml", "format", fv) && !HasLoaderPayload(d)) continue;
                        wsFolders.push_back({ itemId, d });
                        hadAnyLoader = true;
                    }
                }
                if (hadAnyLoader) {
                    wsLoaderInRoot++;
                } else if (LooksLikeNativeWorkshopItem(itemDir)) {
                    wsNativeInRoot++;
                    wsNative++;
                    Log("workshop: item %s is a native Dirt Town Workshop mod (handled by the game)", itemId.c_str());
                }
            }
            if (!itemDirs.empty()) {
                Log("workshop: scanned %s (%zu item(s): %d loader mod(s), %d native game item(s))",
                    U8(wr).c_str(), itemDirs.size(), wsLoaderInRoot, wsNativeInRoot);
            }
        }
    }
    for (auto& wf : wsFolders) {
        std::string nm = ModIdOf(wf.dir);
        if (!taken.insert(Lower(nm)).second) {
            Log("workshop: skipping %s from item %s (already installed locally)", nm.c_str(), wf.itemId.c_str());
            continue;
        }
        all.push_back({ nm, Lower(nm), wf.dir, "", wf.itemId, true });
    }
    // the cache: what is there for zips that are gone (or parked) goes
    std::set<std::wstring> keep;
    for (auto& z : zips) keep.insert(z.stem().wstring());
    for (auto& wz : wsZips) keep.insert(wz.cacheStem);
    if (scanComplete) for (auto& e : fs::directory_iterator(g_cache, ec)) {
        std::wstring s = e.path().filename().wstring();
        if (Ends(Lower(U8(e.path().filename())), ".stamp")) s = e.path().stem().wstring();
        bool has = false;
        for (auto& k : keep) if (!_wcsicmp(k.c_str(), s.c_str())) has = true;
        if (has && !Ends(Lower(U8(e.path().filename())), ".unpacking~")) continue;
        std::error_code e2;
        fs::remove_all(e.path(), e2);
        Log("mods: %s removed from the unpacked copies (its zip is gone)", U8(e.path().filename()).c_str());
    }
    std::sort(zips.begin(), zips.end());
    if (!zips.empty() || !wsZips.empty()) fs::create_directories(g_cache, ec);
    for (auto& z : zips) {
        std::vector<fs::path> roots;
        if (!Unpack(z, roots)) { scanComplete = false; continue; }
        for (auto& r : roots) {
            std::string nm = ModIdOf(r.filename().empty() ? r.parent_path() : r);
            fs::path d = r.filename().empty() ? r.parent_path() : r;
            if (taken.count(Lower(nm))) {
                Log("mods: %s: %s is also a folder in mods (or another zip): that one is used, not the zip's", U8(z.filename()).c_str(), nm.c_str());
                continue;
            }
            taken.insert(Lower(nm));
            all.push_back({ nm, Lower(nm), d, U8(z.filename()), "", false });
        }
    }
    for (auto& wz : wsZips) {
        std::vector<fs::path> roots;
        if (!Unpack(wz.zip, roots, wz.cacheStem)) { scanComplete = false; continue; }
        for (auto& r : roots) {
            fs::path d = r.filename().empty() ? r.parent_path() : r;
            std::string nm = ModIdOf(d);
            if (taken.count(Lower(nm))) {
                Log("workshop: skipping %s from item %s (%s) because it is already installed locally",
                    nm.c_str(), wz.itemId.c_str(), U8(wz.zip.filename()).c_str());
                continue;
            }
            taken.insert(Lower(nm));
            all.push_back({ nm, Lower(nm), d, U8(wz.zip.filename()), wz.itemId, true });
        }
    }
    (void)wsNative;
    std::sort(all.begin(), all.end(), [](const Mod& a, const Mod& b) { return a.low < b.low; });
    g_dirs.clear(); g_handed = 0;
    std::map<std::string, std::vector<std::string>> dependencies;
    for (auto& m : all) {
        fs::path toml = m.dir / "mod.toml";
        std::string v, from = m.zip.empty() ? (m.fromWorkshop ? " (from Workshop item " + m.workshopId + ")" : "")
                                            : (m.fromWorkshop ? " (from Workshop item " + m.workshopId + "/" + m.zip + ")" : " (from " + m.zip + ")");
        bool hasToml = fs::is_regular_file(toml, ec);
        if (hasToml && TopKey(toml, "enabled", v) && Lower(v) == "false") { Log("mod %s%s: enabled = false, not loaded", m.name.c_str(), from.c_str()); continue; }
        if (fs::is_directory(m.dir / "official", ec) && !g_gameMods) {
            Log("skip %s: the game does not advertise an official machine format", m.name.c_str());
            continue;
        }
        if (g_gameMods && fs::is_directory(m.dir / "official", ec)) {
            if (InstallOfficial(m.name, m.dir, gameMods, mine)) ++g_handed;
            continue;
        }
        if (hasToml && TopKey(toml, "format", v)) {
            if (m.fromWorkshop) {
                bool hybrid = fs::is_directory(m.dir / "override", ec) || fs::is_directory(m.dir / "sites", ec) || HasCodeDll(m.dir);
                if (!hybrid) continue;
                Log("workshop: item %s carries both format %s content and loader files", m.workshopId.c_str(), v.c_str());
            } else {
                bool there = false;                           // also installed where the game reads it: nothing to tell
                for (auto& t : gameMods) there |= fs::is_regular_file(t / m.dir.filename() / "mod.toml", ec);
                Log("official: %s belongs in the folder shown on the game's MODS page%s", m.name.c_str(), there ? " (it is there too)" : "");
                if (!there && g_gameMods) g_misplaced.push_back(m.name + (m.zip.empty() ? "" : " (in " + m.zip + ")"));
                continue;
            }
        }
        if (hasToml) {
            kit::Manifest manifest;
            auto why = kit::Inspect(m.dir, manifest);
            if (!why.empty()) {
                Log("skip %s: %s", m.name.c_str(), why.c_str());
                continue;
            }
            if (!manifest.minLoader.empty() && VersionKey(manifest.minLoader.c_str()) > g_mine) {
                Log("skip %s: needs loader %s", m.name.c_str(), manifest.minLoader.c_str());
                g_late.push_back({ m.name, VersionKey(manifest.minLoader.c_str()), manifest.minLoader });
                continue;
            }
            dependencies[m.low] = std::move(manifest.dependencies);
            auto& games = manifest.games;
            if (!GameFits(games)) {
                std::string l;
                for (auto& g : games) l += (l.empty() ? "" : ", ") + g;
                if (cfg::Features().allowUnpinnedMods) {
                    Log("compat: loading %s on build %s despite manifest pin (%s)",
                        m.name.c_str(), g_gameId.empty() ? "unknown" : g_gameId.c_str(), l.c_str());
                } else if (cfg::Features().testMod != m.low) {
                    Log("skip %s%s: requires game %s, running %s", m.name.c_str(), from.c_str(), l.c_str(), g_gameId.c_str());
                    g_wrongGame.push_back(m.name + " (made for " + l + ")");
                    continue;
                } else {
                    Log("developer: testing %s despite game mismatch (%s)", m.name.c_str(), l.c_str());
                }
            }
        }
        // made for other loaders: say so instead of failing quietly
        if (fs::exists(m.dir / "mod.dtenc", ec)) {
            g_foreign.push_back(m.name + ": a locked pack for the Dirt Town Launcher (it needs that launcher's own loader)");
            Log("mod %s%s: a locked .dtenc pack for another loader, not loaded", m.name.c_str(), from.c_str());
            continue;
        }
        if (fs::exists(m.dir / "mod.json", ec) && !hasToml && !fs::is_directory(m.dir / "override", ec)) {
            g_foreign.push_back(m.name + ": a plugin for another runtime (mod.json)");
            continue;
        }
        if (IsModDir(m.dir)) g_dirs.push_back(m.dir);
    }
    // Stable topological order. Missing and circular dependencies never load.
    auto pending = std::move(g_dirs);
    g_dirs.clear();
    std::set<std::string> ready;
    while (!pending.empty()) {
        auto n = pending.size();
        for (auto it = pending.begin(); it != pending.end();) {
            auto id = Lower(ModIdOf(*it));
            auto& deps = dependencies[id];
            if (std::all_of(deps.begin(), deps.end(), [&](const auto& k){ return ready.count(k); })) {
                Log("ready %s", id.c_str());
                ready.insert(id);
                g_dirs.push_back(*it);
                it = pending.erase(it);
            } else ++it;
        }
        if (pending.size() == n) break;
    }
    for (auto& d : pending) {
        auto id = Lower(ModIdOf(d));
        for (auto& k : dependencies[id]) if (!ready.count(k))
            Log("skip %s: missing or circular dependency %s", id.c_str(), k.c_str());
    }
    // Never retire managed copies after an incomplete scan or a failed update.
    g_scanComplete = scanComplete && g_broken.empty();
    if (g_scanComplete)
        for (auto& t : gameMods) {
            std::vector<fs::path> retired;
            for (auto& e : fs::directory_iterator(t, ec))
                if (e.is_directory(ec) && !mine.count(Wide(Lower(U8(e.path())))) &&
                    fs::is_regular_file(e.path() / ".modloader", ec)) retired.push_back(e.path());
            for (auto& p : retired) official::Retire(p, Log);
        }
}

const std::vector<fs::path>& Dirs() { return g_dirs; }
const char* LoaderVersion() { return g_mineText.c_str(); }
int Count() {
    int n = g_handed;                                      // the mods handed to the game's own mods folder count too
    std::error_code ec;
    for (auto& d : g_dirs) {
        bool mod = fs::is_regular_file(d / "mod.toml", ec) || fs::is_directory(d / "override", ec) || fs::is_directory(d / "sites", ec);
        for (auto it = fs::directory_iterator(d, ec); !mod && !ec && it != fs::directory_iterator(); it.increment(ec)) {
            std::string f = Lower(U8(it->path().filename()));
            mod = it->is_regular_file(ec) && f.size() > 4 && f.compare(f.size() - 4, 4, ".dll") == 0 && f != "version.dll";
        }
        n += mod;
    }
    return n;
}

std::string ModId(const fs::path& dir) { return ModIdOf(dir); }

fs::path Dir(const std::string& name) {
    std::string l = Lower(name);
    for (auto& d : g_dirs) if (Lower(ModIdOf(d)) == l) return d;
    return {};
}

std::string DirA(const char* name) {
    fs::path d = Dir(name);
    if (d.empty()) return "";
    std::wstring w = d.wstring();
    int n = WideCharToMultiByte(CP_ACP, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n : 0, '\0');
    if (n > 0) WideCharToMultiByte(CP_ACP, 0, w.c_str(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s + "\\";
}

bool ScanComplete() { return g_scanComplete; }
bool NeedsReport() {
    return !g_misplaced.empty() || !g_foreign.empty() || !g_broken.empty() || !g_oldFormat.empty() || !g_wrongGame.empty() || !g_late.empty();
}
void Report() {
    std::error_code ec;
    if (fs::exists(g_game / "modloader_dt.exe", ec))
        g_foreign.push_back("modloader_dt.exe (another mod loader's launcher, next to dirttown.exe)");
    if (!g_foreign.empty()) {
        std::string t = "These are made for another mod loader, so this one does not load them:\n", key = "foreign";
        for (auto& f : g_foreign) { t += "\n  - " + f; key += "|" + f.substr(0, f.find(':')); }
        t += "\n\nOnly one mod loader can run at a time (each is a version.dll next to dirttown.exe). Mods made for this one "
             "are folders or zips in mods with a mod.toml.";
        Notice(key, t);
    }
    if (!g_broken.empty()) {
        std::string t = "These packages could not be installed. See mods/modloader.log for details.\n", key = "broken";
        for (auto& b : g_broken) { t += "\n  - " + b; key += "|" + b; }
        Notice(key, t);
    }
    if (!g_misplaced.empty()) {
        std::string t = "These mods are in the wrong folder, so Dirt Town does not load them:\n", key = "misplaced";
        for (auto& m : g_misplaced) { t += "\n  - " + m; key += "|" + m; }
        t += "\n\nThey are made for the game's own MODS page. Move each mod's folder (unzipped) into the folder shown there";
        t += (g_gameFolder.empty() ? std::string() : ":\n" + g_gameFolder) + "\n\nThen start the game again.";
        Notice(key, t);
    }
    if (!g_oldFormat.empty()) {
        std::string t = "These packages have no machine for the game's format " +
                        std::to_string(g_gameFormat) + ".\n", key = "format" + std::to_string(g_gameFormat);
        for (auto& o : g_oldFormat) { t += "\n  - " + o; key += "|" + o; }
        t += "\n\nWait for an update of the mod made for this version of Dirt Town.";
        Notice(key, t);
    }
    if (!g_wrongGame.empty()) {
        std::string t = "These mods are made for another version of Dirt Town, so they are not loaded:\n", key = "game:" + g_gameId;
        for (auto& w : g_wrongGame) { t += "\n  - " + w; key += "|" + w; }
        t += "\n\nYour game is " + (g_gameNum.empty() ? std::string() : g_gameNum + " ") + g_gameId +
             (g_branch.empty() ? std::string() : " (Steam branch " + g_branch + ")") + ". Wait for an update of the mod, or if "
             "one of Dirt Town's Steam branches still has the version they are made for, switch to it: right-click Dirt Town > "
             "Properties > Betas.";
        Notice(key, t);
    }
    std::string later, key = "newer";
    for (auto& l : g_late) {
        later += "\n  - " + l.name + " (needs " + l.text + ")";
        key += "|" + l.name + "@" + l.text;
    }
    if (!later.empty())
        Notice(key, "These mods need a newer Dirt Town Mod Loader than this one (" + g_mineText + "), so they are not loaded:\n" + later +
               "\n\nInstall the newest loader: its version.dll goes next to dirttown.exe.");
}

std::string Sha256File(const fs::path& p) {
    std::string hex;
    BCRYPT_ALG_HANDLE a = nullptr; BCRYPT_HASH_HANDLE h = nullptr;
    if (BCryptOpenAlgorithmProvider(&a, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return hex;
    if (BCryptCreateHash(a, &h, nullptr, 0, nullptr, 0, 0) == 0) {
        if (FILE* f = _wfopen(p.c_str(), L"rb")) {
            std::vector<uint8_t> b(1 << 20); size_t n; bool ok = true;
            while (ok && (n = fread(b.data(), 1, b.size(), f)) > 0) ok = BCryptHashData(h, b.data(), (ULONG)n, 0) == 0;
            if (ferror(f)) ok = false;
            fclose(f);
            uint8_t d[32];
            if (ok && BCryptFinishHash(h, d, 32, 0) == 0) { char x[3]; for (auto c : d) { snprintf(x, sizeof x, "%02x", c); hex += x; } }
        }
        BCryptDestroyHash(h);
    }
    BCryptCloseAlgorithmProvider(a, 0);
    return hex;
}
}  // namespace mods
