#include "pe_resolver.h"
#include <windows.h>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

namespace resolver {
namespace {

struct PDataEntry {
    uint32_t begin;
    uint32_t end;
    uint32_t unwind;
};

struct PEView {
    const uint8_t* base = nullptr;
    size_t size = 0;
    bool isFile = false;

    uint32_t textVa = 0, textRaw = 0, textSize = 0;
    uint32_t rdataVa = 0, rdataRaw = 0, rdataSize = 0;
    std::vector<IMAGE_SECTION_HEADER> sections;
    std::vector<PDataEntry> pdata;

    bool Init(const uint8_t* img, size_t sz, bool fileBuf) {
        base = img;
        size = sz;
        isFile = fileBuf;
        if (!base || sz < sizeof(IMAGE_DOS_HEADER)) return false;
        auto dos = (const IMAGE_DOS_HEADER*)base;
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
        if ((size_t)dos->e_lfanew + sizeof(IMAGE_NT_HEADERS64) > sz) return false;
        auto nt = (const IMAGE_NT_HEADERS64*)(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
            return false;

        auto sec = IMAGE_FIRST_SECTION(nt);
        sections.assign(sec, sec + nt->FileHeader.NumberOfSections);
        for (const auto& s : sections) {
            if (!memcmp(s.Name, ".text", 5)) {
                textVa = s.VirtualAddress;
                textRaw = s.PointerToRawData;
                textSize = s.Misc.VirtualSize;
            } else if (!memcmp(s.Name, ".rdata", 6)) {
                rdataVa = s.VirtualAddress;
                rdataRaw = s.PointerToRawData;
                rdataSize = s.Misc.VirtualSize;
            }
        }
        if (!textVa || !rdataVa) return false;

        // Parse .pdata directory for O(log N) function lookup both in memory and offline.
        const auto& exc = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
        if (exc.VirtualAddress && exc.Size >= 12) {
            const uint8_t* p = PtrRva(exc.VirtualAddress);
            if (p) {
                size_t count = exc.Size / 12;
                pdata.reserve(count);
                for (size_t i = 0; i < count; i++) {
                    PDataEntry e{};
                    memcpy(&e, p + i * 12, 12);
                    if (e.begin && e.end > e.begin) pdata.push_back(e);
                }
                std::sort(pdata.begin(), pdata.end(), [](const PDataEntry& a, const PDataEntry& b) {
                    return a.begin < b.begin;
                });
            }
        }
        return !pdata.empty();
    }

    const uint8_t* PtrRva(uint32_t rva) const {
        if (!isFile) {
            return (rva < size) ? (base + rva) : nullptr;
        }
        for (const auto& s : sections) {
            uint32_t end = s.VirtualAddress + std::max(s.Misc.VirtualSize, s.SizeOfRawData);
            if (rva >= s.VirtualAddress && rva < end) {
                uint32_t off = s.PointerToRawData + (rva - s.VirtualAddress);
                return (off < size) ? (base + off) : nullptr;
            }
        }
        return nullptr;
    }

    const uint8_t* TextPtr(uint32_t rva) const {
        if (rva < textVa || rva >= textVa + textSize) return nullptr;
        uint32_t off = isFile ? (textRaw + (rva - textVa)) : rva;
        return (off < size) ? (base + off) : nullptr;
    }

    const uint8_t* RdataPtr(uint32_t rva) const {
        if (rva < rdataVa || rva >= rdataVa + rdataSize) return nullptr;
        uint32_t off = isFile ? (rdataRaw + (rva - rdataVa)) : rva;
        return (off < size) ? (base + off) : nullptr;
    }

    bool InText(uint32_t rva) const { return rva >= textVa && rva < textVa + textSize; }

    bool FuncOf(uint32_t rva, uint32_t& begin, uint32_t& end) const {
        auto it = std::upper_bound(pdata.begin(), pdata.end(), rva, [](uint32_t v, const PDataEntry& e) {
            return v < e.begin;
        });
        if (it == pdata.begin()) return false;
        --it;
        if (rva < it->begin || rva >= it->end) return false;
        // Follow chained unwind entries (cold splits) back to primary if needed
        const PDataEntry* cur = &*it;
        int guard = 0;
        while ((cur->unwind & 1u) && guard++ < 8) {
            uint32_t target = cur->unwind & ~1u;
            const auto* chained = (const PDataEntry*)PtrRva(target);
            if (!chained) break;
            cur = chained;
        }
        begin = cur->begin;
        end = cur->end;
        return true;
    }

    bool IsFuncStart(uint32_t rva) const {
        uint32_t b = 0, e = 0;
        return FuncOf(rva, b, e) && b == rva;
    }

    int32_t ReadI32(uint32_t rva) const {
        const uint8_t* p = PtrRva(rva);
        int32_t v = 0;
        if (p) memcpy(&v, p, 4);
        return v;
    }

    uint32_t ReadU32(uint32_t rva) const {
        return (uint32_t)ReadI32(rva);
    }

    std::vector<uint32_t> FindStringRvas(const char* needle, bool exactEnd = true) const {
        std::vector<uint32_t> out;
        const uint8_t* rd = RdataPtr(rdataVa);
        if (!rd) return out;
        size_t len = strlen(needle);
        if (!len || len >= rdataSize) return out;
        for (uint32_t i = 0; i + len <= rdataSize; i++) {
            if (rd[i] != (uint8_t)needle[0]) continue;
            if (memcmp(rd + i, needle, len) != 0) continue;
            if (i > 0 && rd[i - 1] != 0) continue;
            if (exactEnd && (i + len >= rdataSize || rd[i + len] != 0)) continue;
            out.push_back(rdataVa + i);
        }
        return out;
    }

    std::vector<uint32_t> FindLeaTo(const std::vector<uint32_t>& targets, uint32_t lo = 0, uint32_t hi = 0) const {
        std::vector<uint32_t> out;
        if (targets.empty()) return out;
        if (!lo) lo = textVa;
        if (!hi) hi = textVa + textSize;
        const uint8_t* tx = TextPtr(textVa);
        if (!tx) return out;
        uint32_t sOff = lo - textVa, eOff = hi - textVa;
        for (uint32_t i = sOff; i + 7 <= eOff; i++) {
            uint8_t r = tx[i], op = tx[i + 1], m = tx[i + 2];
            if ((r != 0x48 && r != 0x4C) || op != 0x8D || (m & 0xC7) != 0x05) continue;
            int32_t disp = 0;
            memcpy(&disp, tx + i + 3, 4);
            uint32_t tgt = (uint32_t)((int64_t)(textVa + i) + 7 + disp);
            for (uint32_t want : targets) {
                if (tgt == want) {
                    out.push_back(textVa + i);
                    break;
                }
            }
        }
        return out;
    }

    std::vector<uint32_t> FindCallersOf(uint32_t target, uint32_t lo = 0, uint32_t hi = 0) const {
        std::vector<uint32_t> out;
        if (!target) return out;
        if (!lo) lo = textVa;
        if (!hi) hi = textVa + textSize;
        const uint8_t* tx = TextPtr(textVa);
        if (!tx) return out;
        uint32_t sOff = lo - textVa, eOff = hi - textVa;
        for (uint32_t i = sOff; i + 5 <= eOff; i++) {
            if (tx[i] != 0xE8) continue;
            int32_t disp = 0;
            memcpy(&disp, tx + i + 1, 4);
            if ((uint32_t)((int64_t)(textVa + i) + 5 + disp) == target)
                out.push_back(textVa + i);
        }
        return out;
    }

    std::vector<std::pair<uint32_t, uint32_t>> FindCallsIn(uint32_t lo, uint32_t hi) const {
        std::vector<std::pair<uint32_t, uint32_t>> out;
        const uint8_t* tx = TextPtr(textVa);
        if (!tx || lo < textVa || hi > textVa + textSize) return out;
        uint32_t sOff = lo - textVa, eOff = hi - textVa;
        for (uint32_t i = sOff; i + 5 <= eOff; i++) {
            if (tx[i] != 0xE8) continue;
            int32_t disp = 0;
            memcpy(&disp, tx + i + 1, 4);
            uint32_t tgt = (uint32_t)((int64_t)(textVa + i) + 5 + disp);
            if (InText(tgt) && IsFuncStart(tgt)) {
                out.push_back({textVa + i, tgt});
            }
        }
        return out;
    }

    // Hex pattern with ".." wildcards (e.g. "488b05........488b09")
    std::vector<uint32_t> FindSig(const char* hexPat, uint32_t lo = 0, uint32_t hi = 0, size_t maxHits = 8) const {
        std::vector<uint32_t> out;
        if (!lo) lo = textVa;
        if (!hi) hi = textVa + textSize;
        const uint8_t* tx = TextPtr(textVa);
        if (!tx) return out;

        std::vector<int> pat;
        size_t slen = strlen(hexPat);
        for (size_t i = 0; i + 1 < slen; i += 2) {
            if (hexPat[i] == '.' || hexPat[i] == '?') pat.push_back(-1);
            else {
                unsigned v = 0;
                if (sscanf_s(hexPat + i, "%2x", &v) != 1) return out;
                pat.push_back((int)v);
            }
        }
        if (pat.empty()) return out;

        size_t anchor = 0;
        while (anchor < pat.size() && pat[anchor] < 0) anchor++;
        if (anchor >= pat.size()) return out;
        uint8_t anchorByte = (uint8_t)pat[anchor];

        uint32_t sOff = lo - textVa, eOff = hi - textVa;
        for (uint32_t i = sOff; i + pat.size() <= eOff; i++) {
            if (tx[i + anchor] != anchorByte) continue;
            bool ok = true;
            for (size_t k = 0; k < pat.size(); k++) {
                if (pat[k] >= 0 && tx[i + k] != (uint8_t)pat[k]) { ok = false; break; }
            }
            if (ok) {
                out.push_back(textVa + i);
                if (out.size() >= maxHits) break;
            }
        }
        return out;
    }

    uint32_t FindFirstFnByString(const char* str, bool exactEnd = true, uint32_t minSize = 0) const {
        auto s = FindStringRvas(str, exactEnd);
        for (uint32_t lea : FindLeaTo(s)) {
            uint32_t b = 0, e = 0;
            if (FuncOf(lea, b, e) && e - b >= minSize) return b;
        }
        return 0;
    }
};

int DecodeSiteRegFromMovRdx(const uint8_t* b3) {
    // mov rdx, r15 (4C 89 FA) -> 0
    // mov rdx, rdi (48 89 FA) -> 1
    // mov rdx, r12 (4C 89 E2) -> 2
    // mov rdx, rbx (48 89 DA) -> 3
    // mov rdx, rsi (48 89 F2) -> 4
    // mov rdx, r13 (4C 89 EA) -> 5
    // mov rdx, r14 (4C 89 F2) -> 6
    if (b3[1] != 0x89) return -1;
    if (b3[0] == 0x4C && b3[2] == 0xFA) return 0;
    if (b3[0] == 0x48 && b3[2] == 0xFA) return 1;
    if (b3[0] == 0x4C && b3[2] == 0xE2) return 2;
    if (b3[0] == 0x48 && b3[2] == 0xDA) return 3;
    if (b3[0] == 0x48 && b3[2] == 0xF2) return 4;
    if (b3[0] == 0x4C && b3[2] == 0xEA) return 5;
    if (b3[0] == 0x4C && b3[2] == 0xF2) return 6;
    return -1;
}

// Very small JSON integer field helper for optional hooks.json overrides.
void ApplyHooksJson(const std::filesystem::path& path, const std::string& gameId, ResolvedGame& out, LogFn log) {
    std::error_code ec;
    if (path.empty() || !std::filesystem::exists(path, ec)) return;
    std::ifstream in(path);
    if (!in) return;
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (gameId.empty()) return;
    size_t gp = text.find("\"" + gameId + "\"");
    if (gp == std::string::npos) return;
    size_t brace = text.find('{', gp);
    size_t endBrace = text.find('}', brace == std::string::npos ? gp : brace);
    if (brace == std::string::npos || endBrace == std::string::npos) return;
    std::string block = text.substr(brace, endBrace - brace + 1);

    auto getHex = [&](const char* key, uint32_t& dst) {
        std::string k = std::string("\"") + key + "\"";
        size_t p = block.find(k);
        if (p == std::string::npos) return;
        p = block.find(':', p + k.size());
        if (p == std::string::npos) return;
        while (++p < block.size() && (block[p] == ' ' || block[p] == '"' || block[p] == '\t')) {}
        if (p < block.size()) {
            uint32_t v = (uint32_t)strtoul(block.c_str() + p, nullptr, 0);
            if (v) dst = v;
        }
    };
    auto getInt = [&](const char* key, int& dst) {
        std::string k = std::string("\"") + key + "\"";
        size_t p = block.find(k);
        if (p == std::string::npos) return;
        p = block.find(':', p + k.size());
        if (p == std::string::npos) return;
        while (++p < block.size() && (block[p] == ' ' || block[p] == '\t')) {}
        if (p < block.size()) dst = atoi(block.c_str() + p);
    };

    getHex("springs", out.light.springs);
    getHex("springCall0", out.light.springCalls[0]);
    getHex("springCall1", out.light.springCalls[1]);
    getHex("drawItem", out.light.drawItem);
    getHex("hudSite", out.light.hudSite);
    getHex("hudFn", out.light.hudFn);
    getHex("lateSite", out.light.lateSite);
    getHex("lateFn", out.light.lateFn);
    getInt("siteReg", out.light.siteReg);
    getHex("mouseSite", out.light.mouseSite);
    getHex("cabCall", out.light.cabCall);
    getHex("cabDraw", out.light.cabDraw);
    getHex("camCall", out.light.camCall);
    getHex("camFn", out.light.camFn);
    getHex("cabChk1", out.light.cabChk1);
    getHex("cabChk2", out.light.cabChk2);
    getHex("footCall", out.light.footCall);
    getHex("footLea", out.light.footLea);
    getHex("addText", out.light.addText);
    getHex("gimgui", out.imgui.gimgui);
    getHex("alloc_fn", out.imgui.alloc_fn);
    getHex("free_fn", out.imgui.free_fn);
    getHex("alloc_user", out.imgui.alloc_user);
    getHex("set_next_size", out.imgui.set_next_size);
    getHex("create_ctx", out.imgui.create_ctx);
    getHex("siteMachines", out.site.machines);
    getHex("siteSeat", out.site.seat);
    getHex("sitePlayer", out.site.player);
    getHex("siteWalkers", out.site.walkers);
    getInt("posSlot", out.site.posSlot);
    out.source = "hooks.json";
    if (log) log("resolver: applied hooks.json overrides for build %s", gameId.c_str());
}

bool TryReadCache(const std::filesystem::path& cachePath, const std::string& gameId, uint64_t exeSize, ResolvedGame& out) {
    std::error_code ec;
    if (cachePath.empty() || !std::filesystem::exists(cachePath, ec)) return false;
    std::ifstream in(cachePath);
    if (!in) return false;
    std::string key = gameId + ":" + std::to_string(exeSize);
    std::string line, curSection;
    bool inTarget = false;
    std::vector<std::pair<std::string, uint32_t>> vals;
    while (std::getline(in, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        if (line.front() == '[' && line.back() == ']') {
            curSection = line.substr(1, line.size() - 2);
            inTarget = (curSection == key);
            continue;
        }
        if (!inTarget) continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq);
        uint32_t v = (uint32_t)strtoul(line.c_str() + eq + 1, nullptr, 0);
        vals.push_back({k, v});
    }
    if (vals.size() < 20) return false;
    for (const auto& [k, v] : vals) {
        if (k == "springs") out.light.springs = v;
        else if (k == "spring0") out.light.springCalls[0] = v;
        else if (k == "spring1") out.light.springCalls[1] = v;
        else if (k == "drawItem") out.light.drawItem = v;
        else if (k == "hudSite") out.light.hudSite = v;
        else if (k == "hudFn") out.light.hudFn = v;
        else if (k == "lateSite") out.light.lateSite = v;
        else if (k == "lateFn") out.light.lateFn = v;
        else if (k == "siteReg") out.light.siteReg = (int)v;
        else if (k == "mouseSite") out.light.mouseSite = v;
        else if (k == "mouseLen") out.light.mouseLen = (int)v;
        else if (k == "cabCall") out.light.cabCall = v;
        else if (k == "cabDraw") out.light.cabDraw = v;
        else if (k == "camCall") out.light.camCall = v;
        else if (k == "camFn") out.light.camFn = v;
        else if (k == "cabChk1") out.light.cabChk1 = v;
        else if (k == "cabChk2") out.light.cabChk2 = v;
        else if (k == "footCall") out.light.footCall = v;
        else if (k == "footLea") out.light.footLea = v;
        else if (k == "addText") out.light.addText = v;
        else if (k == "gimgui") out.imgui.gimgui = v;
        else if (k == "alloc_fn") out.imgui.alloc_fn = v;
        else if (k == "free_fn") out.imgui.free_fn = v;
        else if (k == "alloc_user") out.imgui.alloc_user = v;
        else if (k == "set_next_size") out.imgui.set_next_size = v;
        else if (k == "create_ctx") out.imgui.create_ctx = v;
        else if (k == "machines") out.site.machines = v;
        else if (k == "seat") out.site.seat = v;
        else if (k == "player") out.site.player = v;
        else if (k == "walkers") out.site.walkers = v;
        else if (k == "control") out.site.control = v;
        else if (k == "avatars") out.site.avatars = v;
        else if (k == "tick") out.site.tick = v;
        else if (k == "order") out.site.order = v;
        else if (k == "owned") out.site.owned = v;
        else if (k == "reach") out.site.reach = v;
        else if (k == "state") out.site.state = v;
        else if (k == "owner") out.site.owner = v;
        else if (k == "posSlot") out.site.posSlot = (int)v;
        else if (k == "foot") out.bring.foot = v;
        else if (k == "ring") out.bring.ring = v;
        else if (k == "put") out.bring.put = v;
        else if (k == "spawn") out.bring.spawn = v;
        else if (k == "centre") out.bring.centre = v;
        else if (k == "rot") out.bring.rot = v;
        else if (k == "freeFn") out.bring.freeFn = v;
        else if (k == "station") out.bring.station = v;
        else if (k == "beside") out.bring.beside = v;
        else if (k == "pickA") out.bring.pickA = v;
        else if (k == "pickB") out.bring.pickB = v;
        else if (k == "footmode") out.bring.footmode = v;
        else if (k == "placeat") out.bring.placeat = v;
        else if (k == "ground") out.bring.ground = v;
        else if (k == "findmine") out.bring.findmine = v;
        else if (k == "sendcheck") out.bring.sendcheck = v;
        else if (k == "sendback") out.bring.sendback = v;
        else if (k == "own") out.bring.own = v;
        else if (k == "setfind") out.bring.setfind = v;
        else if (k == "unlink") out.bring.unlink = v;
        else if (k == "strdtor") out.bring.strdtor = v;
        else if (k == "gameOrder") out.bring.gameOrder = v;
        else if (k == "catalog") out.bring.catalog = v;
        else if (k == "catStockAt") out.bring.catStockAt = v;
        else if (k == "catStockCount") out.bring.catStockCount = v;
    }
    return out.light.hudSite && out.light.springs && out.imgui.valid() && out.site.coreValid();
}

void WriteCache(const std::filesystem::path& cachePath, const ResolvedGame& g) {
    if (cachePath.empty() || g.gameId.empty()) return;
    std::error_code ec;
    std::filesystem::create_directories(cachePath.parent_path(), ec);
    FILE* f = _wfopen(cachePath.c_str(), L"w");
    if (!f) return;
    fprintf(f, "[%s:%llu]\n", g.gameId.c_str(), (unsigned long long)g.exeSize);
    auto w = [&](const char* k, uint32_t v) { fprintf(f, "%s=0x%X\n", k, v); };
    w("springs", g.light.springs); w("spring0", g.light.springCalls[0]); w("spring1", g.light.springCalls[1]);
    w("drawItem", g.light.drawItem);
    w("hudSite", g.light.hudSite); w("hudFn", g.light.hudFn);
    w("lateSite", g.light.lateSite); w("lateFn", g.light.lateFn);
    fprintf(f, "siteReg=%d\n", g.light.siteReg);
    w("mouseSite", g.light.mouseSite); fprintf(f, "mouseLen=%d\n", g.light.mouseLen);
    w("cabCall", g.light.cabCall); w("cabDraw", g.light.cabDraw);
    w("camCall", g.light.camCall); w("camFn", g.light.camFn);
    w("cabChk1", g.light.cabChk1); w("cabChk2", g.light.cabChk2);
    w("footCall", g.light.footCall); w("footLea", g.light.footLea); w("addText", g.light.addText);
    w("gimgui", g.imgui.gimgui); w("alloc_fn", g.imgui.alloc_fn); w("free_fn", g.imgui.free_fn);
    w("alloc_user", g.imgui.alloc_user); w("set_next_size", g.imgui.set_next_size); w("create_ctx", g.imgui.create_ctx);
    w("machines", g.site.machines); w("seat", g.site.seat); w("player", g.site.player);
    w("walkers", g.site.walkers); w("control", g.site.control); w("avatars", g.site.avatars);
    w("tick", g.site.tick); w("order", g.site.order); w("owned", g.site.owned);
    w("reach", g.site.reach); w("state", g.site.state); w("owner", g.site.owner);
    fprintf(f, "posSlot=%d\n", g.site.posSlot);
    w("foot", g.bring.foot); w("ring", g.bring.ring); w("put", g.bring.put); w("spawn", g.bring.spawn);
    w("centre", g.bring.centre); w("rot", g.bring.rot); w("freeFn", g.bring.freeFn);
    w("station", g.bring.station); w("beside", g.bring.beside); w("pickA", g.bring.pickA); w("pickB", g.bring.pickB);
    w("footmode", g.bring.footmode); w("placeat", g.bring.placeat); w("ground", g.bring.ground);
    w("findmine", g.bring.findmine); w("sendcheck", g.bring.sendcheck); w("sendback", g.bring.sendback);
    w("own", g.bring.own); w("setfind", g.bring.setfind); w("unlink", g.bring.unlink); w("strdtor", g.bring.strdtor);
    w("gameOrder", g.bring.gameOrder); w("catalog", g.bring.catalog);
    w("catStockAt", g.bring.catStockAt); w("catStockCount", g.bring.catStockCount);
    fclose(f);
}

void Tally(ResolvedGame& g) {
    struct Check { const char* name; bool ok; };
    Check checks[] = {
        {"springs", g.light.springs && g.light.springCalls[0] && g.light.springCalls[1]},
        {"drawItem", g.light.drawItem != 0},
        {"hud", g.light.hudSite && g.light.hudFn},
        {"late", g.light.lateSite && g.light.lateFn && g.light.siteReg >= 0},
        {"mouse", g.light.mouseSite != 0},
        {"cab", g.light.cabCall && g.light.cabDraw && g.light.cabChk1 && g.light.cabChk2},
        {"camera", g.light.camCall && g.light.camFn},
        {"footer", g.light.footCall && g.light.footLea && g.light.addText},
        {"imgui", g.imgui.valid()},
        {"site", g.site.coreValid()},
        {"gameOrder", g.bring.gameOrder != 0},
        {"catalog", g.bring.catalog != 0 && g.bring.catStockAt != 0},
        {"centre", g.bring.centre != 0},
        {"footmode", g.bring.footmode != 0},
    };
    g.totalCount = (int)(sizeof(checks) / sizeof(checks[0]));
    g.resolvedCount = 0;
    g.failedItems.clear();
    for (const auto& c : checks) {
        if (c.ok) g.resolvedCount++;
        else g.failedItems.push_back(c.name);
    }
}

}  // namespace

ResolvedGame Resolve(const uint8_t* image, size_t imageSize, bool isFileBuffer,
                     const std::string& gameId, uint64_t exeSize,
                     const std::filesystem::path& hooksJsonPath,
                     const std::filesystem::path& cachePath,
                     LogFn log) {
    ResolvedGame out;
    out.gameId = gameId;
    out.exeSize = exeSize;

    PEView pe;
    if (!pe.Init(image, imageSize, isFileBuffer)) {
        if (log) log("resolver: PE initialization failed");
        return out;
    }

    if (TryReadCache(cachePath, gameId, exeSize, out)) {
        out.source = "cache";
        ApplyHooksJson(hooksJsonPath, gameId, out, log);
        Tally(out);
        if (log) log("resolver: loaded %d/%d hook groups from cache (%s)", out.resolvedCount, out.totalCount, gameId.c_str());
        return out;
    }

    out.source = "dynamic";
    ULONGLONG t0 = GetTickCount64();

    // 1. main_loop via stable UI/control hint strings
    uint32_t mainLo = 0, mainHi = 0;
    {
        auto bindS = pe.FindStringRvas("Bind Hold grade in Controls");
        if (bindS.empty()) bindS = pe.FindStringRvas("receiving the site, {0}%");
        for (uint32_t lea : pe.FindLeaTo(bindS)) {
            uint32_t b = 0, e = 0;
            if (pe.FuncOf(lea, b, e) && e - b > 0x4000) { mainLo = b; mainHi = e; break; }
        }
    }

    // 2. hudFn ("Debug dump") + hudSite inside main_loop
    out.light.hudFn = pe.FindFirstFnByString("Debug dump");
    if (out.light.hudFn && mainLo) {
        for (uint32_t c : pe.FindCallersOf(out.light.hudFn, mainLo, mainHi)) {
            out.light.hudSite = c;
            break;
        }
    }

    // 3. lateFn + lateSite + siteReg inside main_loop
    if (mainLo) {
        auto nomach = pe.FindStringRvas("no machine has number %zu of %zu");
        for (const auto& [site, tgt] : pe.FindCallsIn(mainLo, mainHi)) {
            uint32_t fb = 0, fe = 0;
            if (!pe.FuncOf(tgt, fb, fe) || fe - fb < 0x100 || fe - fb > 0x500) continue;
            if (pe.FindLeaTo(nomach, fb, fe).empty()) continue;
            const uint8_t* p = pe.TextPtr(site - 6);
            if (!p) continue;
            if ((p[0] == 0x48 || p[0] == 0x4C) && p[1] == 0x89 && (p[3] == 0x48 || p[3] == 0x4C) && p[4] == 0x89) {
                int reg = DecodeSiteRegFromMovRdx(p);
                if (reg >= 0) {
                    out.light.lateFn = tgt;
                    out.light.lateSite = site;
                    out.light.siteReg = reg;
                    break;
                }
            }
        }
    }

    // 4. mouseSite inside main_loop
    if (mainLo) {
        auto hits = pe.FindSig("3a9c24........7417488b8c24........0fb6d3e8", mainLo, mainHi, 1);
        if (!hits.empty()) {
            out.light.mouseSite = hits[0];
            out.light.mouseLen = 7;
        }
    }

    // 5. camCall + camFn inside main_loop
    if (mainLo) {
        auto hits = pe.FindSig("e8........0fb68424........84c074190fb69424", mainLo, mainHi, 1);
        if (!hits.empty()) {
            uint32_t s = hits[0];
            out.light.camCall = s;
            out.light.camFn = (uint32_t)((int64_t)s + 5 + pe.ReadI32(s + 1));
        }
    }

    // 6. drawItem
    {
        auto hits = pe.FindSig("4183f801744a4183f802741cc7828000000000000000c5f857c0c5fa118284000000c3", 0, 0, 2);
        for (uint32_t h : hits) {
            const uint8_t* p = pe.TextPtr(h + 0x70);
            if (p && *p == 0xC3) { out.light.drawItem = h; break; }
        }
    }

    // 7. springs + springCalls[2]
    {
        auto hits = pe.FindSig("415741564154555756534883c480c5f811742440c5f8117c2450c57811442460", 0, 0, 4);
        for (uint32_t sp : hits) {
            auto callers = pe.FindCallersOf(sp);
            if (callers.size() == 2) {
                uint32_t b0 = 0, e0 = 0, b1 = 0, e1 = 0;
                if (pe.FuncOf(callers[0], b0, e0) && pe.FuncOf(callers[1], b1, e1) && b0 == b1) {
                    out.light.springs = sp;
                    out.light.springCalls[0] = callers[0];
                    out.light.springCalls[1] = callers[1];
                    break;
                }
            }
        }
    }

    // 8. cabDraw + cabCall
    out.light.cabDraw = pe.FindFirstFnByString("TO GRADE");
    if (out.light.cabDraw) {
        for (uint32_t c : pe.FindCallersOf(out.light.cabDraw)) {
            uint32_t fb = 0, fe = 0;
            if (pe.FuncOf(c, fb, fe) && fe - fb < 0x600) {
                out.light.cabCall = c;
                break;
            }
        }
    }

    // 9. ImGui globals + create_ctx + set_next_size + cabChk1/cabChk2
    {
        auto snsHits = pe.FindSig("488b05........488b09838858200000024889887c200000", 0, 0, 1);
        if (!snsHits.empty()) {
            uint32_t sns = snsHits[0];
            out.imgui.set_next_size = sns;
            out.imgui.gimgui = (uint32_t)((int64_t)sns + 7 + pe.ReadI32(sns + 3));
        }

        uint32_t imguiInitLo = 0, imguiInitHi = 0;
        auto iniS = pe.FindStringRvas("/imgui.ini");
        for (uint32_t lea : pe.FindLeaTo(iniS)) {
            if (pe.FuncOf(lea, imguiInitLo, imguiInitHi)) break;
        }

        auto ctxHits = pe.FindSig("488b15........4889cbb9602d0000ff15", 0, 0, 1);
        if (!ctxHits.empty()) {
            uint32_t cc = ctxHits[0];
            out.imgui.create_ctx = cc;
            out.imgui.alloc_user = (uint32_t)((int64_t)cc + 7 + pe.ReadI32(cc + 3));
            out.imgui.alloc_fn = (uint32_t)((int64_t)(cc + 15) + 6 + pe.ReadI32(cc + 17));
            out.imgui.free_fn = out.imgui.alloc_fn ? (out.imgui.alloc_fn - 8) : 0;

            uint32_t createFnStart = 0, createFnEnd = 0;
            if (pe.FuncOf(cc, createFnStart, createFnEnd)) {
                for (uint32_t c : pe.FindCallersOf(createFnStart)) {
                    if (imguiInitLo && c >= imguiInitLo && c < imguiInitHi) continue;
                    uint32_t fb = 0, fe = 0;
                    if (!pe.FuncOf(c, fb, fe)) continue;
                    auto chk1 = pe.FindSig("48894310", c, fe, 1);
                    if (!chk1.empty()) {
                        out.light.cabChk1 = chk1[0];
                        auto chk2 = pe.FindSig("48894308", chk1[0], fe, 1);
                        if (!chk2.empty()) out.light.cabChk2 = chk2[0];
                        break;
                    }
                }
            }
        }
    }

    // 10. Main menu footer (footLea, footCall, addText)
    {
        auto sky = pe.FindStringRvas("Dirt Town by Skyturns", false);
        auto leas = pe.FindLeaTo(sky);
        if (!leas.empty()) {
            out.light.footLea = leas[0];
            uint32_t mb = 0, me = 0;
            if (pe.FuncOf(out.light.footLea, mb, me)) {
                for (const auto& [site, tgt] : pe.FindCallsIn(mb, me)) {
                    if (site > out.light.footLea && site < out.light.footLea + 0x200) {
                        const uint8_t* p = pe.TextPtr(tgt);
                        if (p && p[0] == 0x48 && p[1] == 0x81 && p[2] == 0xEC) {
                            out.light.footCall = site;
                            out.light.addText = tgt;
                            break;
                        }
                    }
                }
            }
        }
    }

    // 11. Site core offsets via footmode
    {
        auto fmHits = pe.FindSig("4883ec384989ca83b9........02741031c04883c438", 0, 0, 1);
        if (!fmHits.empty()) {
            uint32_t fm = fmHits[0], fb = 0, fe = 0;
            out.bring.footmode = fm;
            pe.FuncOf(fm, fb, fe);
            out.site.control = pe.ReadU32(fm + 9);
            out.site.seat = pe.ReadU32(fm + 0x22);
            out.site.machines = pe.ReadU32(fm + 0x2D);
            auto sp = pe.FindSig("496392........490392........", fb, fe, 1);
            if (!sp.empty()) {
                out.site.player = pe.ReadU32(sp[0] + 3);
                out.site.walkers = pe.ReadU32(sp[0] + 10);
            }
            // avatars deque pointer loaded inside footmode (`mov r8, [rcx + avatars]`: 4c 8b 81 disp32)
            auto av = pe.FindSig("4c8b81........4c894c2428", fb, fe, 1);
            if (!av.empty()) out.site.avatars = pe.ReadU32(av[0] + 3);
        }
    }

    // 12. Bring / Spawner functions and remaining Site offsets
    out.bring.gameOrder = pe.FindFirstFnByString("order: %s%s%s%s%s%s%s%s at tick %d");
    if (out.bring.gameOrder) {
        const uint8_t* p = pe.TextPtr(out.bring.gameOrder + 14);
        if (p && p[0] == 0x80 && p[1] == 0xB9) out.site.order = pe.ReadU32(out.bring.gameOrder + 16);
        uint32_t ob = 0, oe = 0;
        if (pe.FuncOf(out.bring.gameOrder, ob, oe)) {
            // tick is loaded into stack/register near the "order: ... at tick %d" string lea
            auto tk = pe.FindSig("8b83........894424", ob, oe, 1);
            if (tk.empty()) tk = pe.FindSig("8b8e........", ob, oe, 1);
            if (!tk.empty()) out.site.tick = pe.ReadU32(tk[0] + 2);
        }
    }

    out.bring.catalog = pe.FindFirstFnByString("station: lists mod item '%s' as %s");
    if (out.bring.catalog) {
        uint32_t cb = 0, ce = 0;
        if (pe.FuncOf(out.bring.catalog, cb, ce)) {
            auto cat = pe.FindSig("b9........e8........41b8........488d15", cb, ce, 1);
            if (!cat.empty()) {
                out.bring.catStockAt = cat[0] + 10;
                uint32_t bytes = pe.ReadU32(out.bring.catStockAt + 2);
                out.bring.catStockCount = bytes / 0x20;
            }
        }
    }

    {
        auto cHits = pe.FindSig("56534883ec58c5f811742440488b02488b80", 0, 0, 8);
        if (!cHits.empty()) {
            out.bring.centre = cHits[0];
            uint32_t cb = 0, ce = 0;
            if (pe.FuncOf(out.bring.centre, cb, ce)) {
                for (uint32_t off = 0; off < 64; off += 4) {
                    uint32_t rb = 0, re = 0;
                    if (pe.FuncOf(ce + off, rb, re) && rb > ce && (re - rb) >= 0x200) {
                        out.bring.rot = rb;
                        break;
                    }
                }
            }
        }
    }

    // foot + posSlot
    {
        auto nomach = pe.FindStringRvas("no machine has number %zu of %zu");
        for (uint32_t f : pe.FindSig("4157415641554154555756534881ec38", 0, 0, 512)) {
            uint32_t fb = 0, fe = 0;
            if (!pe.FuncOf(f, fb, fe) || fb != f || (fe - fb) < 0x800) continue;
            if (pe.FindLeaTo(nomach, fb, fe).empty()) continue;
            auto vcall = pe.FindSig("c5f877ff90........", fb, fe, 1);
            if (!vcall.empty()) {
                out.bring.foot = fb;
                uint32_t off = pe.ReadU32(vcall[0] + 5);
                if (off >= 0x40 && off <= 0x200 && (off % 8) == 0) out.site.posSlot = (int)(off / 8);
                break;
            }
        }
    }

    // put -> ground + pick_fn -> station, beside, ring
    out.bring.put = pe.FindFirstFnByString("put down: %s at (%.1f, %.1f) at tick %d");
    if (out.bring.put) {
        uint32_t pb = 0, peEnd = 0;
        if (pe.FuncOf(out.bring.put, pb, peEnd)) {
            auto calls = pe.FindCallsIn(pb, peEnd);
            if (!calls.empty()) out.bring.ground = calls[0].second;
            for (auto it = calls.rbegin(); it != calls.rend(); ++it) {
                uint32_t kb = 0, ke = 0;
                if (!pe.FuncOf(it->second, kb, ke) || (ke - kb) < 0x200 || (ke - kb) > 0x900) continue;
                uint32_t st = 0, bs = 0, pA = 0, pB = 0, rg = 0;
                for (const auto& [site, tgt] : pe.FindCallsIn(kb, ke)) {
                    const uint8_t* p = pe.TextPtr(tgt);
                    if (!p) continue;
                    if (!st && !memcmp(p, "\x41\x54\x55\x57\x56\x53\x48\x83\xEC\x10", 10)) {
                        st = tgt; pA = site;
                    } else if (!bs && !memcmp(p, "\x57\x56\x53\x48\x81\xEC\xB0\x00\x00\x00", 10)) {
                        bs = tgt; pB = site;
                        uint32_t bb = 0, be = 0;
                        if (pe.FuncOf(tgt, bb, be)) {
                            for (const auto& [bsSite, bt] : pe.FindCallsIn(bb, be)) {
                                const uint8_t* rp = pe.TextPtr(bt);
                                if (rp && !memcmp(rp, "\x41\x54\x55\x57\x56\x53\x48\x81\xEC\xB0\x00\x00\x00", 13)) {
                                    rg = bt; break;
                                }
                            }
                            auto rch = pe.FindSig("c5fa1081........", bb, be, 1);
                            if (!rch.empty()) out.site.reach = pe.ReadU32(rch[0] + 4);
                        }
                    }
                }
                if (st && bs) {
                    out.bring.station = st; out.bring.pickA = pA;
                    out.bring.beside = bs; out.bring.pickB = pB;
                    out.bring.ring = rg;
                    break;
                }
            }
        }
    }

    out.bring.spawn = pe.FindFirstFnByString("spawn: %s at (%.2f, %.2f) yaw %.0f, machine %zu%s%s");
    {
        auto pStr = pe.FindStringRvas("pool: nothing in place %zu of %zu");
        for (uint32_t lea : pe.FindLeaTo(pStr)) {
            uint32_t fb = 0, fe = 0;
            if (!pe.FuncOf(lea, fb, fe) || (fe - fb) < 0x1000) continue;
            const uint8_t* p = pe.TextPtr(fb);
            if (p && !memcmp(p, "\x41\x57\x41\x56\x41\x55\x41\x54\x55\x57\x56\x53\x48\x81\xEC", 15)) {
                // Distinguish PlaceAt from sibling functions: accesses site.machines in its body
                if (out.site.machines) {
                    char pat[16];
                    sprintf_s(pat, "%02x%02x%02x%02x",
                              out.site.machines & 0xFF, (out.site.machines >> 8) & 0xFF,
                              (out.site.machines >> 16) & 0xFF, (out.site.machines >> 24) & 0xFF);
                    if (pe.FindSig(pat, fb, fb + 0x40, 1).empty()) continue;
                }
                out.bring.placeat = fb;
                break;
            }
        }
    }
    {
        auto s1 = pe.FindStringRvas("it is not on the site");
        auto s2 = pe.FindStringRvas("it is the host's");
        for (uint32_t lea : pe.FindLeaTo(s1)) {
            uint32_t fb = 0, fe = 0;
            if (pe.FuncOf(lea, fb, fe) && !pe.FindLeaTo(s2, fb, fe).empty()) {
                out.bring.sendcheck = fb;
                break;
            }
        }
    }
    out.bring.sendback = pe.FindFirstFnByString("send back: %s not sent at tick %d: %s");
    out.bring.own = pe.FindFirstFnByString("found: %s at tick %d%s");
    if (out.bring.own) {
        uint32_t ob = 0, oe = 0;
        if (pe.FuncOf(out.bring.own, ob, oe)) {
            // own calls operator delete (`free`) and std::string destructor (`strdtor`) many times
            std::vector<uint32_t> targets;
            for (const auto& [s, t] : pe.FindCallsIn(ob, oe)) targets.push_back(t);
            std::sort(targets.begin(), targets.end());
            uint32_t best1 = 0, best2 = 0;
            size_t c1 = 0, c2 = 0;
            for (size_t i = 0; i < targets.size();) {
                size_t j = i;
                while (j < targets.size() && targets[j] == targets[i]) j++;
                size_t cnt = j - i;
                if (cnt > c1) { c2 = c1; best2 = best1; c1 = cnt; best1 = targets[i]; }
                else if (cnt > c2) { c2 = cnt; best2 = targets[i]; }
                i = j;
            }
            // Distinguish free vs strdtor by function size (free is 5 bytes JMP thunk, strdtor is ~0x19 bytes)
            auto isFree = [&](uint32_t f) {
                uint32_t fb = 0, fe = 0;
                return pe.FuncOf(f, fb, fe) && (fe - fb) <= 8;
            };
            if (best1 && isFree(best1)) { out.bring.freeFn = best1; out.bring.strdtor = best2; }
            else if (best2 && isFree(best2)) { out.bring.freeFn = best2; out.bring.strdtor = best1; }
        }
    }

    ApplyHooksJson(hooksJsonPath, gameId, out, log);
    Tally(out);
    WriteCache(cachePath, out);

    ULONGLONG ms = GetTickCount64() - t0;
    if (log) {
        log("resolver: dynamically resolved %d/%d hook groups in %llu ms (build=%s, siteReg=%d, posSlot=%d)",
            out.resolvedCount, out.totalCount, ms, gameId.empty() ? "unknown" : gameId.c_str(),
            out.light.siteReg, out.site.posSlot);
        if (!out.failedItems.empty()) {
            std::string f;
            for (size_t i = 0; i < out.failedItems.size(); i++) f += (i ? ", " : "") + out.failedItems[i];
            log("resolver: degraded/unavailable groups: %s", f.c_str());
        }
    }
    return out;
}

}  // namespace resolver
