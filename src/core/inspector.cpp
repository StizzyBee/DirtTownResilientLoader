// The inspector (loader 2.3.0): a tool window for mod makers, off unless mod_configs\mod_loader.ini "inspector key" names a key.
// The site's machines, live, and a memory view of any of them: bytes as hex, floats, doubles, ints or pointers,
// changed bytes lit, pointers followed with a click, a dump to mods\inspector\. Drawn in the game's ImGui frame
// from kit_spawner.cpp (FrameImpl). Docs: docs/INSPECTOR.md.
#include "inspector.h"
#include "ml_api.h"
#include "mod_config.h"
#include "luau_bridge.h"
#include "imgui.h"
#include <windows.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace inspector {
namespace {
using LogFn = void (*)(const char*, ...);
LogFn Log = [](const char*, ...) {};
std::uint8_t* g_ib = nullptr;
std::uint32_t g_imageSize = 0;
bool g_open = false;
std::uintptr_t g_sel = 0;
std::uintptr_t g_siteView = 0;                             // the site itself is in the memory view                                  // the machine picked in the list
std::vector<std::uintptr_t> g_stack;                       // the memory view's places: [0] the machine, then pointers followed
int g_offset = 0;                                          // the view's first byte, from the place
int g_mode = 0;                                            // 0 hex 1 float 2 double 3 int32 4 pointer
int g_rows = 64;
char g_filter[64] = "";
std::uint8_t g_prev[4096], g_cur[4096];
std::uintptr_t g_prevAt = 0;
DWORD g_changedAt[4096];

// copy n bytes from at, or false when any of it cannot be read
bool Read(std::uintptr_t at, void* out, std::size_t n) {
    __try { memcpy(out, (const void*)at, n); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool Readable(std::uintptr_t at) {
    std::uint8_t b;
    return at > 0x10000 && at < 0x7FFFFFFFFFFFull && Read(at, &b, 1);
}
std::uintptr_t Base() { return (std::uintptr_t)g_ib; }
bool InImage(std::uintptr_t p) { return p >= Base() && p < Base() + g_imageSize; }

std::string Name(std::uintptr_t m) {
    const MLApi* api = ModLoaderApi(3);
    char n[128] = "";
    if (api && api->MachineName(m, n, sizeof n)) return n;
    return "?";
}
// a short note on what a pointer points at: the game's image (+rva), a machine of the list, a text
std::string PtrNote(std::uintptr_t p, std::uintptr_t site) {
    char b[160];
    if (!p) return "";
    if (InImage(p)) { snprintf(b, sizeof b, "game+0x%llX", (unsigned long long)(p - Base())); return b; }
    int n = ml::MachineCount(site);
    for (int i = 0; i < n; i++) if (ml::Machine(site, i) == p) { snprintf(b, sizeof b, "machine %s", Name(p).c_str()); return b; }
    if (!Readable(p)) return "";
    char s[40] = {};
    if (Read(p, s, 39)) {
        int k = 0;
        while (k < 39 && s[k] >= 32 && s[k] < 127) k++;
        if (k >= 4 && (k == 39 || s[k] == 0)) { snprintf(b, sizeof b, "\"%.*s\"", k, s); return b; }
    }
    std::uintptr_t vt = 0;
    if (Read(p, &vt, 8) && InImage(vt)) { snprintf(b, sizeof b, "object, vtable game+0x%llX", (unsigned long long)(vt - Base())); return b; }
    return "heap";
}

void Dump(std::uintptr_t at, const std::string& what) {
    static std::uint8_t buf[0x4000];
    std::size_t n = 0;
    while (n < sizeof buf && Read(at + n, buf + n, 0x100)) n += 0x100;
    std::string dir = std::string(".\\mods\\inspector");
    CreateDirectoryA(dir.c_str(), nullptr);
    SYSTEMTIME t; GetLocalTime(&t);
    char path[MAX_PATH];
    snprintf(path, sizeof path, "%s\\%s_%04d%02d%02d_%02d%02d%02d.bin", dir.c_str(), what.c_str(), t.wYear, t.wMonth, t.wDay,
             t.wHour, t.wMinute, t.wSecond);
    if (FILE* f = fopen(path, "wb")) { fwrite(buf, 1, n, f); fclose(f); }
    Log("inspector: %zu bytes of %s (0x%llX) -> %s", n, what.c_str(), (unsigned long long)at, path);
    if (const MLApi* api = ModLoaderApi(3)) api->Toast("Inspector: dump saved in mods\\inspector");
}

void MachineList(std::uintptr_t site) {
    int n = ml::MachineCount(site);
    std::uintptr_t mine = 0;
    if (const MLApi* api = ModLoaderApi(3)) mine = api->Controlled(site);
    double me[3] = {};
    bool haveMe = mine && ml::MachinePos(mine, me);
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##filter", "filter by name", g_filter, sizeof g_filter);
    if (ImGui::BeginTable("##machines", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV,
                          ImVec2(0, 0))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, 28);
        ImGui::TableSetupColumn("name");
        ImGui::TableSetupColumn("m", ImGuiTableColumnFlags_WidthFixed, 48);
        ImGui::TableSetupColumn("vtable", ImGuiTableColumnFlags_WidthFixed, 82);
        ImGui::TableHeadersRow();
        for (int i = 0; i < n; i++) {
            std::uintptr_t m = ml::Machine(site, i);
            if (!m) continue;
            std::string nm = Name(m);
            if (g_filter[0] && !strstr(nm.c_str(), g_filter)) continue;
            double p[3] = {};
            bool havePos = ml::MachinePos(m, p);
            std::uintptr_t vt = 0;
            Read(m, &vt, 8);
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::Text("%d", i);
            ImGui::TableSetColumnIndex(1);
            char label[160];
            snprintf(label, sizeof label, "%s%s##m%d", nm.c_str(), m == mine ? "  (you)" : "", i);
            if (ImGui::Selectable(label, g_sel == m, ImGuiSelectableFlags_SpanAllColumns)) {
                g_sel = m; g_siteView = 0; g_stack.assign(1, m); g_offset = 0;
            }
            if (ImGui::IsItemHovered() && havePos) ImGui::SetTooltip("%.2f, %.2f, %.2f", p[0], p[1], p[2]);
            ImGui::TableSetColumnIndex(2);
            if (havePos && haveMe) ImGui::Text("%.0f", std::sqrt((p[0] - me[0]) * (p[0] - me[0]) + (p[1] - me[1]) * (p[1] - me[1]) + (p[2] - me[2]) * (p[2] - me[2])));
            ImGui::TableSetColumnIndex(3);
            if (InImage(vt)) ImGui::Text("+%llX", (unsigned long long)(vt - Base()));
        }
        ImGui::EndTable();
    }
}

void MemoryView(std::uintptr_t site) {
    if (g_stack.empty()) { ImGui::TextDisabled("Pick a machine on the left."); return; }
    std::uintptr_t place = g_stack.back();
    // where we are
    std::string path = g_stack[0] == g_siteView ? std::string("site") : Name(g_stack[0]);
    for (std::size_t i = 1; i < g_stack.size(); i++) path += " > ptr";
    ImGui::Text("%s", path.c_str());
    ImGui::SameLine();
    ImGui::TextDisabled("0x%llX", (unsigned long long)place);
    if (g_stack.size() > 1) { ImGui::SameLine(); if (ImGui::SmallButton("back")) { g_stack.pop_back(); g_offset = 0; return; } }
    ImGui::SameLine();
    if (ImGui::SmallButton("copy address")) { char b[32]; snprintf(b, sizeof b, "0x%llX", (unsigned long long)(place + g_offset)); ImGui::SetClipboardText(b); }
    ImGui::SameLine();
    if (ImGui::SmallButton("dump 16 KB")) Dump(place, Name(g_stack[0]) + (g_stack.size() > 1 ? "_ptr" : ""));

    static const char* modes[] = { "hex", "float", "double", "int32", "pointer" };
    float k = ImGui::GetIO().DisplaySize.y / 1080.0f;
    if (k < 0.75f) k = 0.75f;
    ImGui::SetNextItemWidth(110 * k);
    ImGui::Combo("##mode", &g_mode, modes, 5);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(200 * k);
    ImGui::InputScalar("offset", ImGuiDataType_S32, &g_offset, nullptr, nullptr, "%X", ImGuiInputTextFlags_CharsHexadecimal);
    if (g_offset < 0) g_offset = 0;
    g_offset &= ~7;
    ImGui::SameLine();
    ImGui::SetNextItemWidth(160 * k);
    ImGui::InputInt("rows", &g_rows, 8, 64);
    if (g_rows < 4) g_rows = 4;
    if (g_rows > 256) g_rows = 256;

    std::uintptr_t at = place + (std::uintptr_t)g_offset;
    std::size_t n = (std::size_t)g_rows * 16;
    memset(g_cur, 0, sizeof g_cur);
    bool ok = Read(at, g_cur, n);
    if (!ok) { ImGui::TextColored(ImVec4(1, 0.4f, 0.3f, 1), "0x%llX cannot be read", (unsigned long long)at); return; }
    DWORD now = GetTickCount();
    if (g_prevAt != at) { memcpy(g_prev, g_cur, n); memset(g_changedAt, 0, sizeof g_changedAt); g_prevAt = at; }
    for (std::size_t i = 0; i < n; i++) if (g_cur[i] != g_prev[i]) g_changedAt[i] = now;
    memcpy(g_prev, g_cur, n);
    auto lit = [&](std::size_t i, std::size_t w) {
        for (std::size_t k = i; k < i + w; k++) if (g_changedAt[k] && now - g_changedAt[k] < 1000) return true;
        return false;
    };
    const ImVec4 hot(1.0f, 0.75f, 0.2f, 1.0f);

    ImGui::BeginChild("##mem", ImVec2(0, 0), ImGuiChildFlags_Borders);
    for (int r = 0; r < g_rows; r++) {
        std::size_t o = (std::size_t)r * 16;
        ImGui::TextDisabled("+%04X", (unsigned)(g_offset + o));
        ImGui::SameLine();
        if (g_mode == 0) {
            for (int c = 0; c < 16; c++) {
                ImGui::SameLine(0, c == 8 ? 10.f : 4.f);
                if (lit(o + c, 1)) ImGui::TextColored(hot, "%02X", g_cur[o + c]);
                else ImGui::Text("%02X", g_cur[o + c]);
            }
            ImGui::SameLine(0, 12);
            char a[17];
            for (int c = 0; c < 16; c++) { std::uint8_t b = g_cur[o + c]; a[c] = b >= 32 && b < 127 ? (char)b : '.'; }
            a[16] = 0;
            ImGui::TextDisabled("%s", a);
        } else if (g_mode == 1 || g_mode == 3) {
            for (int c = 0; c < 4; c++) {
                ImGui::SameLine(0, 8);
                char t[32];
                if (g_mode == 1) { float f; memcpy(&f, g_cur + o + c * 4, 4); snprintf(t, sizeof t, "%12.4f", std::isfinite(f) && std::fabs(f) < 1e9f ? f : NAN); }
                else { std::int32_t v; memcpy(&v, g_cur + o + c * 4, 4); snprintf(t, sizeof t, "%12d", v); }
                if (lit(o + c * 4, 4)) ImGui::TextColored(hot, "%s", t); else ImGui::Text("%s", t);
            }
        } else if (g_mode == 2) {
            for (int c = 0; c < 2; c++) {
                ImGui::SameLine(0, 8);
                double d; memcpy(&d, g_cur + o + c * 8, 8);
                char t[40]; snprintf(t, sizeof t, "%18.6f", std::isfinite(d) && std::fabs(d) < 1e12 ? d : NAN);
                if (lit(o + c * 8, 8)) ImGui::TextColored(hot, "%s", t); else ImGui::Text("%s", t);
            }
        } else {
            for (int c = 0; c < 2; c++) {
                std::uintptr_t p; memcpy(&p, g_cur + o + c * 8, 8);
                ImGui::SameLine(0, 8);
                char t[40]; snprintf(t, sizeof t, "%016llX##p%d_%d", (unsigned long long)p, r, c);
                bool canFollow = !InImage(p) && Readable(p);
                if (canFollow) { if (ImGui::SmallButton(t)) { g_stack.push_back(p); g_offset = 0; ImGui::EndChild(); return; } }
                else if (lit(o + c * 8, 8)) ImGui::TextColored(hot, "%016llX", (unsigned long long)p);
                else ImGui::Text("%016llX", (unsigned long long)p);
                std::string note = PtrNote(p, site);
                if (!note.empty()) { ImGui::SameLine(); ImGui::TextDisabled("%s", note.c_str()); }
            }
        }
    }
    ImGui::EndChild();
}

void Window(std::uintptr_t site) {
    // sized for the screen (1 at 1080 lines), like the loader's other windows
    float k = ImGui::GetIO().DisplaySize.y / 1080.0f;
    if (k < 0.75f) k = 0.75f;
    ImGui::SetNextWindowSize(ImVec2(1100 * k, 700 * k), ImGuiCond_Appearing);
    ImGui::SetNextWindowPos(ImVec2(40 * k, 60 * k), ImGuiCond_Appearing);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10 * k, 8 * k));
    ImGui::SetNextWindowBgAlpha(0.92f);
    bool open = true;
    bool shown = ImGui::Begin("Mod Loader inspector", &open, ImGuiWindowFlags_NoCollapse);
    ImGui::PopStyleVar();
    if (!shown) { ImGui::End(); if (!open) g_open = false; return; }
    ImGui::SetWindowFontScale(k);
    if (!open) g_open = false;
    const MLApi* api = ModLoaderApi(4);
    ImGui::Text("game %s %s", api ? api->game_version : "", api ? api->game_id : "");
    ImGui::SameLine(0, 20);
    ImGui::Text("site 0x%llX", (unsigned long long)site);
    ImGui::SameLine(0, 20);
    ImGui::Text("machines %d (site+0x%X)", ml::MachineCount(site), ml::SiteMachinesOffset());
    ImGui::SameLine(0, 20);
    ImGui::Text("Luau %s", luau::Api() ? "found" : "not found");
    ImGui::SameLine(0, 20);
    if (ImGui::SmallButton("view the site")) { g_sel = 0; g_siteView = site; g_stack.assign(1, site); g_offset = 0; }
    // a machine that left the site: drop the view
    if (g_sel) {
        bool there = false;
        int n = ml::MachineCount(site);
        for (int i = 0; i < n && !there; i++) there = ml::Machine(site, i) == g_sel;
        if (!there) { g_sel = 0; g_stack.clear(); }
    } else if (!g_stack.empty() && (g_stack[0] != g_siteView || g_siteView != site)) {
        g_stack.clear(); g_siteView = 0;
    }
    if (ImGui::BeginTable("##split", 2, ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV, ImVec2(0, 0))) {
        ImGui::TableSetupColumn("list", ImGuiTableColumnFlags_WidthFixed, 360 * k);
        ImGui::TableSetupColumn("memory");
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::BeginChild("##left", ImVec2(0, -4));
        MachineList(site);
        ImGui::EndChild();
        ImGui::TableSetColumnIndex(1);
        ImGui::BeginChild("##right", ImVec2(0, -4));
        MemoryView(site);
        ImGui::EndChild();
        ImGui::EndTable();
    }
    ImGui::End();
}
}  // namespace

void Init(std::uint8_t* game, void (*log)(const char*, ...)) {
    if (log) Log = log;
    g_ib = game;
    auto dos = (IMAGE_DOS_HEADER*)game;
    auto nt = (IMAGE_NT_HEADERS64*)(game + dos->e_lfanew);
    g_imageSize = nt->OptionalHeader.SizeOfImage;
}

bool Poll(bool foreground) {
    static bool last = false;
    static bool modder = cfg::ModderMode();             // read once: a restart turns it on or off
    if (!modder) return false;
    bool down = foreground && cfg::Held(cfg::Key("mod_loader", "inspector key"));
    if (down && !last) {
        g_open = !g_open;
        if (const MLApi* api = ModLoaderApi(3)) api->FreeMouse("inspector", g_open ? 1 : 0);
    }
    last = down;
    return g_open;
}

void Frame(std::uintptr_t site) {
    if (!g_open) return;
    Window(site);
    if (!g_open)
        if (const MLApi* api = ModLoaderApi(3)) api->FreeMouse("inspector", 0);
}
}  // namespace inspector
