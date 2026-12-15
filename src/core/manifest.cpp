// Loader manifests, packed-file lookup and composition of data edits.
#include "kit.h"
#include "inflate.h"
#include "mod_dirs.h"
#include "ml_api.h"
#include "mod_config.h"
#include <windows.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <set>
#include <sstream>
#include <tuple>
#include <vector>

namespace fs = std::filesystem;

#ifndef KIT_PACK_PATH
#define KIT_PACK_PATH(game) ((game) / "data.pack")
#endif

namespace kit {
namespace {

std::string U8(const fs::path& p) { auto u = p.generic_u8string(); return std::string(u.begin(), u.end()); }
fs::path P(const std::string& u8) { return fs::path(std::u8string(u8.begin(), u8.end())); }
std::string Lower(std::string s) { for (auto& c : s) { c = (char)tolower((unsigned char)c); if (c == '\\') c = '/'; } return s; }

bool ReadAll(const fs::path& p, std::string& out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss; ss << f.rdbuf(); out = ss.str();
    return true;
}
bool WriteAll(const fs::path& p, const std::string& data) {
    std::error_code ec; fs::create_directories(p.parent_path(), ec);
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(data.data(), (std::streamsize)data.size());
    f.close();
    return (bool)f;
}

// ================================================================== TOML (the part mod.toml files use)
struct TVal {
    enum Kind { None, Str, Int, Float, Bool, Arr } k = None;
    std::string s; long long i = 0; double f = 0; bool b = false; std::vector<TVal> a;
    double Num() const { return k == Int ? double(i) : f; }
};
using TTable = std::map<std::string, TVal>;
struct TDoc { TTable root; std::map<std::string, std::vector<TTable>> arrays; std::string err; };

struct TomlParser {
    const std::string& t; size_t p = 0; std::string err;
    explicit TomlParser(const std::string& s) : t(s) {}
    bool End() const { return p >= t.size(); }
    char C(size_t o = 0) const { return p + o < t.size() ? t[p + o] : '\0'; }
    bool Starts(const char* s) const { return t.compare(p, strlen(s), s) == 0; }
    void Ws() { while (!End() && (C() == ' ' || C() == '\t')) p++; }
    void WsNl() {                                         // whitespace, newlines and comments
        for (;;) {
            Ws();
            if (C() == '#') { while (!End() && C() != '\n') p++; }
            if (C() == '\n' || C() == '\r') { p++; continue; }
            break;
        }
    }
    void Fail(const char* m) { if (err.empty()) { size_t line = 1 + std::count(t.begin(), t.begin() + std::min(p, t.size()), '\n'); err = std::string(m) + " (line " + std::to_string(line) + ")"; } }
    static void Utf8(std::string& o, unsigned long cp) {
        if (cp < 0x80) o += char(cp);
        else if (cp < 0x800) { o += char(0xC0 | (cp >> 6)); o += char(0x80 | (cp & 0x3F)); }
        else if (cp < 0x10000) { o += char(0xE0 | (cp >> 12)); o += char(0x80 | ((cp >> 6) & 0x3F)); o += char(0x80 | (cp & 0x3F)); }
        else { o += char(0xF0 | (cp >> 18)); o += char(0x80 | ((cp >> 12) & 0x3F)); o += char(0x80 | ((cp >> 6) & 0x3F)); o += char(0x80 | (cp & 0x3F)); }
    }
    bool Escape(std::string& o) {                         // at the char after '\'
        char c = C(); p++;
        switch (c) {
        case 'b': o += '\b'; return true; case 't': o += '\t'; return true; case 'n': o += '\n'; return true;
        case 'f': o += '\f'; return true; case 'r': o += '\r'; return true; case '"': o += '"'; return true;
        case '\\': o += '\\'; return true; case 'e': o += '\x1b'; return true;
        case 'u': case 'U': {
            int n = c == 'u' ? 4 : 8; unsigned long cp = 0;
            for (int i = 0; i < n; i++, p++) {
                char h = C(); int v = isdigit((unsigned char)h) ? h - '0' : (h >= 'a' && h <= 'f') ? h - 'a' + 10 : (h >= 'A' && h <= 'F') ? h - 'A' + 10 : -1;
                if (v < 0) { Fail("bad \\u escape"); return false; }
                cp = cp * 16 + v;
            }
            Utf8(o, cp); return true;
        }
        }
        Fail("bad escape"); return false;
    }
    bool String(std::string& o) {
        if (Starts("\"\"\"")) {                          // multi-line basic
            p += 3; if (C() == '\n') p++;
            for (;;) {
                if (End()) { Fail("unterminated \"\"\" string"); return false; }
                if (Starts("\"\"\"")) {                  // up to two quotes may come right before the closing three
                    size_t q = 0; while (q < 5 && C(q) == '"') q++;
                    o.append(q - 3, '"'); p += q;
                    return true;
                }
                char c = C();
                if (c == '\\') {
                    size_t q = p + 1;                     // line-ending backslash: skip whitespace up to the next text
                    while (q < t.size() && (t[q] == ' ' || t[q] == '\t')) q++;
                    if (q < t.size() && t[q] == '\n') {
                        p = q;
                        while (!End() && (C() == ' ' || C() == '\t' || C() == '\n')) p++;
                        continue;
                    }
                    p++; if (!Escape(o)) return false; continue;
                }
                o += c; p++;
            }
        }
        if (Starts("'''")) {                              // multi-line literal
            p += 3; if (C() == '\n') p++;
            size_t e = t.find("'''", p);
            if (e == std::string::npos) { Fail("unterminated ''' string"); return false; }
            while (e + 3 < t.size() && t[e + 3] == '\'') e++;
            o = t.substr(p, e - p); p = e + 3; return true;
        }
        if (C() == '"') {
            p++;
            for (;;) {
                if (End() || C() == '\n') { Fail("unterminated string"); return false; }
                char c = C();
                if (c == '"') { p++; return true; }
                if (c == '\\') { p++; if (!Escape(o)) return false; continue; }
                o += c; p++;
            }
        }
        if (C() == '\'') {
            p++;
            size_t e = t.find('\'', p);
            if (e == std::string::npos || t.find('\n', p) < e) { Fail("unterminated string"); return false; }
            o = t.substr(p, e - p); p = e + 1; return true;
        }
        return false;
    }
    bool Value(TVal& v) {
        char c = C();
        if (c == '"' || c == '\'') { v.k = TVal::Str; return String(v.s); }
        if (c == '[') {
            p++; v.k = TVal::Arr;
            for (;;) {
                WsNl();
                if (C() == ']') { p++; return true; }
                TVal e; if (!Value(e)) return false;
                v.a.push_back(std::move(e));
                WsNl();
                if (C() == ',') { p++; continue; }
                if (C() == ']') { p++; return true; }
                Fail("bad array"); return false;
            }
        }
        if (c == '{') {                                   // inline table: not used by mod.toml, skipped
            int depth = 0;
            do { if (C() == '{') depth++; else if (C() == '}') depth--; else if (C() == '"' || C() == '\'') { std::string s; if (!String(s)) return false; continue; } p++; } while (!End() && depth > 0);
            v.k = TVal::None; return true;
        }
        if (Starts("true")) { p += 4; v.k = TVal::Bool; v.b = true; return true; }
        if (Starts("false")) { p += 5; v.k = TVal::Bool; v.b = false; return true; }
        size_t s = p;
        while (!End() && (isalnum((unsigned char)C()) || strchr("+-._:", C()))) p++;
        std::string w = t.substr(s, p - s);
        w.erase(std::remove(w.begin(), w.end(), '_'), w.end());
        if (w.empty()) { Fail("missing value"); return false; }
        char* e = nullptr;
        if (w.size() > 2 && w[0] == '0' && (w[1] == 'x' || w[1] == 'o' || w[1] == 'b')) {
            v.k = TVal::Int; v.i = (long long)strtoull(w.c_str() + 2, &e, w[1] == 'x' ? 16 : w[1] == 'o' ? 8 : 2);
        } else if (w.find_first_of(".eE") != std::string::npos || w == "inf" || w == "nan" || w == "+inf" || w == "-inf") {
            v.k = TVal::Float; v.f = strtod(w.c_str(), &e);
        } else { v.k = TVal::Int; v.i = strtoll(w.c_str(), &e, 10); }
        if (!e || *e) { Fail("bad value"); return false; }
        return true;
    }
    bool Key(std::string& k) {
        Ws();
        k.clear();
        for (;;) {
            if (C() == '"' || C() == '\'') { std::string s; if (!String(s)) return false; k += s; }
            else { size_t s = p; while (!End() && (isalnum((unsigned char)C()) || C() == '_' || C() == '-')) p++; if (p == s) { Fail("bad key"); return false; } k += t.substr(s, p - s); }
            Ws();
            if (C() == '.') { p++; k += '.'; Ws(); continue; }
            return true;
        }
    }
    bool Parse(TDoc& d) {
        TTable* cur = &d.root;
        TTable ignored;
        for (;;) {
            WsNl();
            if (End()) break;
            if (Starts("[[")) {
                p += 2; std::string name; if (!Key(name)) break;
                if (!Starts("]]")) { Fail("bad [[table]]"); break; }
                p += 2;
                auto& v = d.arrays[name]; v.emplace_back(); cur = &v.back();
            } else if (C() == '[') {
                p++; std::string name; if (!Key(name)) break;
                if (C() != ']') { Fail("bad [table]"); break; }
                p++; ignored.clear(); cur = &ignored;   // plain tables: not used by mod.toml
            } else {
                std::string k; if (!Key(k)) break;
                if (C() != '=') { Fail("expected ="); break; }
                p++; Ws();
                TVal v; if (!Value(v)) break;
                (*cur)[k] = std::move(v);
            }
            Ws();
            if (C() == '#') while (!End() && C() != '\n') p++;
            if (!End() && C() != '\n') { Fail("junk after a value"); break; }
        }
        d.err = err;
        return err.empty();
    }
};

bool ParseToml(std::string text, TDoc& d) {
    size_t w = 0;                                        // CRLF -> LF, like Python's tomllib
    for (size_t r = 0; r < text.size(); r++) { if (text[r] == '\r' && r + 1 < text.size() && text[r + 1] == '\n') continue; text[w++] = text[r]; }
    text.resize(w);
    if (text.size() >= 3 && (uint8_t)text[0] == 0xEF && (uint8_t)text[1] == 0xBB && (uint8_t)text[2] == 0xBF) text.erase(0, 3);
    TomlParser tp(text);
    return tp.Parse(d);
}
const TVal* Get(const TTable& t, const char* k) { auto it = t.find(k); return it == t.end() ? nullptr : &it->second; }
std::string GetS(const TTable& t, const char* k, const std::string& def = "") { auto v = Get(t, k); return v && v->k == TVal::Str ? v->s : def; }
bool Has(const TTable& t, const char* k) { return Get(t, k) != nullptr; }

// ================================================================== data.pack (format from the kit's tools)
const uint8_t kKey[32] = { 0x13,0xd2,0x7a,0x8a,0xdf,0x02,0x2f,0x76,0xca,0xc1,0x0a,0x0a,0x53,0xbe,0xc4,0x44,
                           0xb6,0xd5,0x16,0x5d,0x27,0xbf,0xf9,0x68,0x5e,0xe5,0x5d,0x3f,0xec,0xd6,0xf7,0x5a };
void Xor(uint8_t* b, size_t n, uint64_t off) { for (size_t i = 0; i < n; i++) b[i] ^= kKey[(off + i) & 31]; }

using dtz::Inflate;                                      // raw DEFLATE: inflate.h (zip mods use it too)

struct PackEntry { uint8_t flag; uint64_t off, raw, stored; };
struct Pack {
    FILE* f = nullptr;
    std::map<std::string, PackEntry> idx;
    ~Pack() { if (f) fclose(f); }
    bool Open(const fs::path& p) {
        f = _wfopen(p.c_str(), L"rb");
        if (!f) return false;
        uint8_t head[32];
        if (fread(head, 1, 32, f) != 32 || memcmp(head, "DIGP", 4)) return false;
        Xor(head + 4, 20, 4);
        uint32_t ver; uint64_t io, il;
        memcpy(&ver, head + 4, 4); memcpy(&io, head + 8, 8); memcpy(&il, head + 16, 8);
        if (ver != 1 || il > (64u << 20)) return false;
        std::vector<uint8_t> b(il);
        if (_fseeki64(f, (long long)io, SEEK_SET) || fread(b.data(), 1, il, f) != il) return false;
        Xor(b.data(), il, io);
        size_t q = 4; uint32_t n; memcpy(&n, b.data(), 4);
        for (uint32_t i = 0; i < n; i++) {
            if (q + 2 > il) return false;
            uint16_t l; memcpy(&l, &b[q], 2); q += 2;
            if (q + l + 25 > il) return false;
            std::string name((const char*)&b[q], l); q += l;
            PackEntry e; e.flag = b[q++];
            memcpy(&e.off, &b[q], 8); memcpy(&e.raw, &b[q + 8], 8); memcpy(&e.stored, &b[q + 16], 8); q += 24;
            idx[Lower(name)] = e;
        }
        return q == il;
    }
    bool Read(const std::string& rel, std::string& out) {
        auto it = idx.find(rel);
        if (it == idx.end() || !f) return false;
        auto& e = it->second;
        std::vector<uint8_t> b(e.stored);
        if (_fseeki64(f, (long long)e.off, SEEK_SET) || fread(b.data(), 1, b.size(), f) != b.size()) return false;
        Xor(b.data(), b.size(), e.off);
        if (!e.flag) { out.assign((const char*)b.data(), b.size()); return true; }
        Inflate z; z.in = b.data(); z.n = b.size(); z.out.reserve(e.raw);
        if (!z.Run() || z.out.size() != e.raw) return false;
        out = std::move(z.out);
        return true;
    }
};

// ================================================================== the mods
std::map<std::string, std::string> g_names;               // mod folder (lower case) -> its name in mod.toml
std::vector<std::string> g_codeMods;                      // mods with events = [...] (engine changes: the loader's build only)
struct Edit {
    std::string mod, file, find, rep, app, spawnerDisplay;
    bool hasFind = false, hasRep = false, hasApp = false;
};
std::map<fs::path, TDoc> manifests;

std::map<std::string, SpawnerReplacement> g_spawnerReplacements;

bool Skipped(const std::string& rel, bool topLevel) {   // files of a kit mod that are not game files
    std::string l = Lower(rel);
    if (topLevel && (l == "mod.toml" || l == "workshop.toml" || l == ".workshop.toml" || l == "readme.txt" || l == "readme.md")) return true;
    if (l.rfind("docs/", 0) == 0) return true;
    if (l.starts_with("loader/") || l.starts_with("official/") || l.starts_with("sites/")) return true;
    if (topLevel && (l.size() > 4 && (l.compare(l.size() - 4, 4, ".dll") == 0 || l.compare(l.size() - 4, 4, ".zip") == 0))) return true;
    return false;
}

}  // namespace

// Read each loader manifest once. Validation precedes *all* uses, including
// loose overrides, sites, settings, event registration and DLL discovery.
std::string Inspect(const fs::path& dir, Manifest& manifest) {
    auto& doc = manifests[dir];
    std::string text;
    if (!ReadAll(dir / "mod.toml", text)) return "cannot read mod.toml";
    if (!ParseToml(std::move(text), doc)) return "invalid mod.toml " + doc.err;
    if (auto v = Get(doc.root, "enabled"); v && (v->k != TVal::Bool || !v->b)) return "disabled or invalid enabled setting";
    if (auto v = Get(doc.root, "loader"); v && v->k != TVal::Str) return "loader needs a quoted version";
    manifest.minLoader = GetS(doc.root, "loader");
    std::error_code ec;
    auto root = fs::is_directory(dir / "override", ec) ? dir / "override" : dir;
    for (auto key : {"game", "requires", "needs"}) {
        const auto* v = Get(doc.root, key);
        if (!v) continue;
        if (v->k == TVal::Str && !strcmp(key, "game") && !v->s.empty()) {
            manifest.games.push_back(Lower(v->s));
            continue;
        }
        if (v->k != TVal::Arr) return std::string(key) + " needs a list of strings";
        for (auto& item : v->a) {
            if (item.k != TVal::Str || item.s.empty()) return std::string("invalid entry in ") + key;
            if (!strcmp(key, "game")) manifest.games.push_back(Lower(item.s));
            else if (!strcmp(key, "requires")) manifest.dependencies.push_back(Lower(item.s));
            else {
                auto p = P(item.s);
                if (p.has_root_path() || std::find(p.begin(), p.end(), fs::path("..")) != p.end() ||
                    !fs::is_regular_file(root / p, ec)) return "missing required file " + item.s;
            }
        }
    }
    return {};
}
const SpawnerReplacement* FindSpawnerReplacement(const char* id) {
    const auto found = g_spawnerReplacements.find(id);
    return found == g_spawnerReplacements.end() ? nullptr : &found->second;
}

void LoadMods(const fs::path& game, std::map<std::string, std::string>& over, LogFn Log) {
    std::error_code ec;
    fs::path cache = game / "mods" / ".cache";
    const auto& dirs = mods::Dirs();
    std::vector<Edit> edits;
    std::map<std::string, std::string> owner;            // rel -> mod that added it
    for (auto& d : dirs) {
        auto dn = mods::ModId(d);
        const bool loaderLayout = fs::is_directory(d / "override", ec);
        const auto root = loaderLayout ? d / "override" : d;
        const auto parsed = manifests.find(d);
        if (!loaderLayout && parsed == manifests.end()) continue;
        const bool skipLooseFiles = !loaderLayout && parsed != manifests.end() && Has(parsed->second.root, "format");
        int nfiles = 0;
        if (!skipLooseFiles) {
            for (auto it = fs::recursive_directory_iterator(root, ec); it != fs::recursive_directory_iterator(); it.increment(ec)) {
                if (!it->is_regular_file()) continue;
                auto rel = Lower(U8(it->path().lexically_relative(root)));
                if (!loaderLayout && Skipped(rel, it.depth() == 0)) continue;
                if (auto o = owner.find(rel); o != owner.end())
                    Log("mod %s: CONFLICT, %s also comes from %s (%s wins)", dn.c_str(), rel.c_str(), o->second.c_str(), dn.c_str());
                owner[rel] = dn;
                over[rel] = U8(it->path());
                nfiles++;
            }
        }
        if (parsed == manifests.end()) {
            Log("mod %s: %d override file(s)", dn.c_str(), nfiles);
            continue;
        }
        auto& doc = parsed->second;
        std::string name = GetS(doc.root, "name", dn);
        g_names[Lower(dn)] = name;
        // a code mod's events (sdk/modloader.h) and settings (mod_configs\<folder>.ini)
        if (auto v = Get(doc.root, "events"); v && v->k == TVal::Arr) {
            std::vector<std::string> ev;
            for (auto& e : v->a) if (e.k == TVal::Str) ev.push_back(e.s);
            ml::Declare(dn, ev);
            if (!ev.empty()) g_codeMods.push_back(name);
        }
        if (auto it = doc.arrays.find("setting"); it != doc.arrays.end()) {
            std::vector<cfg::Setting> st;
            for (auto& s : it->second) {
                cfg::Setting e{ GetS(s, "name"), GetS(s, "default"), GetS(s, "help") };
                if (auto d = Get(s, "default"); d && (d->k == TVal::Int || d->k == TVal::Float || d->k == TVal::Bool)) {
                    char b[48];
                    if (d->k == TVal::Bool) snprintf(b, sizeof b, "%s", d->b ? "true" : "false");
                    else if (d->k == TVal::Int) snprintf(b, sizeof b, "%lld", (long long)d->i);
                    else snprintf(b, sizeof b, "%g", d->Num());
                    e.def = b;
                }
                if (!e.name.empty()) st.push_back(e);
            }
            if (!st.empty()) cfg::Declare(dn.c_str(), name.c_str(), st);
        }
        int ne = 0;
        if (auto it = doc.arrays.find("site_edit"); it != doc.arrays.end())
            for (auto& t : it->second) {
                Edit e; e.mod = name; e.file = Lower(GetS(t, "file"));
                auto path = P(e.file);
                if (e.file.empty() || e.file.find(':') != std::string::npos || path.has_root_path() ||
                    std::find(path.begin(), path.end(), fs::path("..")) != path.end()) {
                    Log("mod %s: site_edit needs a relative game path, skipped", name.c_str());
                    continue;
                }
                if ((Has(t, "find") && Get(t, "find")->k != TVal::Str) ||
                    (Has(t, "replace") && (Get(t, "replace")->k != TVal::Str || !Has(t, "find"))) ||
                    (Has(t, "append") && Get(t, "append")->k != TVal::Str)) {
                    Log("mod %s: invalid site_edit for %s, skipped", name.c_str(), e.file.c_str());
                    continue;
                }
                if (Has(t, "find")) { e.hasFind = true; e.find = GetS(t, "find"); }
                if (Has(t, "replace")) { e.hasRep = true; e.rep = GetS(t, "replace"); }
                if (Has(t, "append")) { e.hasApp = true; e.app = GetS(t, "append"); }
                if (mods::GameHasMods() && e.hasFind && e.hasRep)
                    e.spawnerDisplay = GetS(t, "spawner_display");
                edits.push_back(e); ne++;
            }
        // machines from [[catalog]] rows and [[byte_patch]] rows were for game 9b728dc85f75 only (loader 2.x): the
        // game loads machines itself now (the mod's official\ folder, mod_dirs.cpp)
        for (const char* gone : { "catalog", "byte_patch", "excavator_bucket" })
            if (auto it = doc.arrays.find(gone); it != doc.arrays.end() && !it->second.empty())
                Log("mod %s: %zu [[%s]] row(s) not used: the loader leaves machines to the game's own mods (the mod's official folder)",
                    name.c_str(), it->second.size(), gone);
        Log("mod %s %s: %d file(s), %d site edit(s)%s", name.c_str(),
            GetS(doc.root, "version").c_str(), nfiles, ne, loaderLayout ? " (files from its override folder)" : "");
    }
    manifests.clear();
    if (edits.empty()) return;
    std::set<std::string> changed;
    // edited copies of game files, in the order the kit applies them
    Pack pack;
    bool havePack = pack.Open(KIT_PACK_PATH(game));
    if (!havePack) Log("data.pack unavailable. Edits need a loose override as their base.");
    std::map<std::string, std::string> text;              // rel -> edited content so far
    std::map<std::string, SpawnerReplacement> spawnerLabels;
    std::vector<std::string> order;
    std::set<std::string> broken;
    auto base = [&](const std::string& rel, std::string& out) -> bool {
        auto o = over.find(rel);
        if (o != over.end()) return ReadAll(P(o->second), out);
        return havePack && pack.Read(rel, out);
    };
    for (auto& e : edits) {
        if (broken.count(e.file)) continue;
        if (!text.count(e.file)) {
            std::string b;
            if (!base(e.file, b)) { Log("kit: %s edits %s, which is not in the game: skipped", e.mod.c_str(), e.file.c_str()); broken.insert(e.file); continue; }
            text[e.file] = b; order.push_back(e.file);
        }
        std::string& s = text[e.file];
        if (e.hasFind) {
            size_t n = 0, at = std::string::npos;
            if (!e.find.empty()) for (size_t q = s.find(e.find); q != std::string::npos; q = s.find(e.find, q + 1)) { if (!n) at = q; n++; }
            if (n != 1) { Log("kit: %s, edit on %s: the text to find occurs %zu times (needs exactly 1), edit skipped", e.mod.c_str(), e.file.c_str(), n); continue; }
            changed.insert(e.file);
            s.replace(at, e.find.size(), e.hasRep ? e.rep : "");
            if (!e.spawnerDisplay.empty()) spawnerLabels[e.file] = { e.spawnerDisplay, e.mod };
        }
        if (e.hasApp) {
            changed.insert(e.file);
            while (!s.empty() && s.back() == '\n') s.pop_back();
            std::string a = e.app;
            while (!a.empty() && a.front() == '\n') a.erase(0, 1);
            while (!a.empty() && a.back() == '\n') a.pop_back();
            s += "\n\n" + a + "\n";
        }
    }
    for (auto& rel : order) {
        if (!changed.count(rel)) continue;
        fs::path out = cache / P(rel);
        if (!WriteAll(out, text[rel])) { Log("kit: could not write %s", U8(out).c_str()); continue; }
        over[rel] = U8(out);
        const auto label = spawnerLabels.find(rel);
        if (label != spawnerLabels.end() && rel.starts_with("machines/") && rel.ends_with(".toml")) {
            const std::string id = rel.substr(9, rel.size() - 14);
            g_spawnerReplacements.emplace(id, label->second);
        }
        text.erase(rel);
        Log("kit: %s edited -> %s", rel.c_str(), U8(out).c_str());
    }
}

const std::vector<std::string>& EventMods() { return g_codeMods; }
std::string ModName(const fs::path& dir) {
    auto id = mods::ModId(dir);
    auto it = g_names.find(Lower(id));
    return it == g_names.end() ? id : it->second;
}
}  // namespace kit
