// The loader's spawner (F10): every machine, attachment and trailer the game can order, the mods' ones first and the game's own folded under a bar,
// on a sheet of the game's paper. It is drawn in the game's own ImGui frame with the game's own fonts (Roboto,
// Courier Prime) and the game's palette, so it reads as one of the game's pages, the same look as the trainer.
//
// How: the game is built with Dear ImGui 1.92.9 (docking branch). The loader compiles the same version
// (third_party/imgui-1.92.9-docking) and points it at the game's context and the game's allocator, after checking
// the game's code still has the struct offsets this copy was built with. An order goes through the kit menu's
// order() (kit_thunks.asm KitCallOrder), so loose boxes, mod trailers and "Bring to me" work as they did on F6.
#include "kit_spawner.h"
#include "kit.h"
#include "kit_catalog.h"
#include "inspector.h"
#include "luau_bridge.h"
#include "net.h"
#include "kit_bring.h"
#include "ml_api.h"
#include "mod_config.h"
#include "imgui.h"
#include "imgui_internal.h"
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

extern "C" std::uint8_t g_spawnerOpen = 0;

static_assert(sizeof(ImGuiIO) == 0xC28 && sizeof(ImGuiStyle) == 0x558 && sizeof(ImGuiContext) == 0x2D60, "Dear ImGui 1.92.9 docking");
static_assert(offsetof(ImGuiContext, IO) == 0x30 && offsetof(ImGuiContext, CurrentWindow) == 0x1620 &&
              offsetof(ImGuiContext, NextWindowData) == 0x2058, "Dear ImGui 1.92.9 docking");

namespace kit::spawner {
namespace {
// ---- the game build's ImGui (9b728dc85f75; InitLight sets another build's)
uint32_t kGImGui = 0x27AF508;                            // ImGuiContext* GImGui
uint32_t kAllocFn = 0x1B687B8, kFreeFn = 0x1B687B0, kAllocUser = 0x27AF580;
uint32_t kSetNextSize = 0x17DC7D0, kCreateCtx = 0x182EA0E;
bool g_light = false;                                    // the light hooks (a game build with its own mods)
bool g_lightSheet = false;                               // and the sheet works there (kit::bring::InitLight)

LogFn Log = [](const char*, ...) {};
uint8_t* g_ib;
bool g_on = false;
char g_keyName[16] = "F10";                               // mod_configs\mod_loader.ini "spawner menu"

StationCatalog g_catalog;

bool Bytes(uint32_t at, const char* hex) {           // hex with ".." for a byte that may be anything
    for (size_t i = 0; hex[i * 2] && hex[i * 2 + 1]; i++) {
        if (hex[i * 2] == '.') continue;
        unsigned v; sscanf(hex + i * 2, "%2x", &v);
        if (g_ib[at + i] != v) return false;
    }
    return true;
}
uint32_t Rip(uint32_t at, uint32_t dispAt, uint32_t next) { return next + *(int32_t*)(g_ib + dispAt) + 0 * at; }

// ---- the trainer's look (mods/internal/src/ui.cpp), on the game's context
ImFont *fBlack, *fBold, *fLabel, *fMono, *fMonoBold;
float g_k = 1.0f;                                      // sheet size (1 at 1080p)
constexpr float kTitle = 27.0f, kSection = 17.5f, kLabel = 17.0f, kCaps = 13.5f, kSmall = 13.0f, kMono = 15.5f;
constexpr ImU32 kInk = IM_COL32(42, 35, 22, 255), kRed = IM_COL32(178, 59, 40, 255), kMuted = IM_COL32(112, 98, 62, 255);
constexpr ImU32 kPaperTop = IM_COL32(240, 224, 166, 255), kPaperBot = IM_COL32(222, 202, 130, 255);
constexpr ImU32 kPaper = IM_COL32(236, 220, 160, 255), kRule = IM_COL32(170, 150, 96, 255);

float S() { return g_k; }
ImU32 Col(ImU32 c, float a = 1.0f) { ImVec4 v = ImGui::ColorConvertU32ToFloat4(c); v.w *= a; return ImGui::ColorConvertFloat4ToU32(v); }
float Px(float v) { float r = std::floor(v * S() + 0.5f); return r < 1.0f ? 1.0f : r; }
float RowH() { return std::floor(30.0f * S()); }

struct Font {                                          // a face at a size on our scale, whatever the game's scale is
    Font(ImFont* f, float size) {
        const ImGuiStyle& st = ImGui::GetStyle();
        float g = st.FontScaleMain * st.FontScaleDpi; if (g < 0.05f) g = 1.0f;
        ImGui::PushFont(f, size * S() / g);
    }
    ~Font() { ImGui::PopFont(); }
};

void Upper(const char* t, char* out, size_t n) {
    const char* end = ImGui::FindRenderedTextEnd(t);
    size_t len = size_t(end - t); if (len >= n) len = n - 1;
    for (size_t i = 0; i < len; i++) out[i] = t[i] >= 'a' && t[i] <= 'z' ? char(t[i] - 32) : t[i];
    out[len] = 0;
}
void Frame(ImDrawList* dl, ImVec2 a, ImVec2 b, float t, ImU32 c) {
    float h = t * 0.5f; dl->AddRect(ImVec2(a.x + h, a.y + h), ImVec2(b.x - h, b.y - h), c, 0, 0, t);
}
void Paper(ImDrawList* dl, ImVec2 a, ImVec2 b) {
    for (int i = 3; i >= 1; --i)
        dl->AddRectFilled(ImVec2(a.x - i + 3, a.y - i + 5), ImVec2(b.x + i + 3, b.y + i + 5), IM_COL32(0, 0, 0, 20), 3.0f);
    dl->AddRectFilledMultiColor(a, b, kPaperTop, kPaperTop, kPaperBot, kPaperBot);
    float step = 21.0f * S();
    for (float x = a.x + step; x < b.x - 2; x += step)
        dl->AddLine(ImVec2(std::floor(x) + 0.5f, a.y), ImVec2(std::floor(x) + 0.5f, b.y), IM_COL32(120, 96, 30, 13));
}
void Leader(ImDrawList* dl, float x0, float x1, float y, float alpha = 0.55f) {
    float step = 5.0f * S(), d = Px(1.4f);
    if (x1 - x0 < step * 3) return;
    ImU32 c = Col(kInk, alpha);
    y = std::floor(y);
    for (float x = std::ceil(x0 / step) * step; x + d <= x1; x += step)
        dl->AddRectFilled(ImVec2(std::floor(x), y), ImVec2(std::floor(x) + d, y + d), c);
}
void Clip(ImDrawList* dl, float cx, float top, float w) {      // the clipboard's metal clip
    float k = S(), x0 = float(int(cx - w * 0.5f)), x1 = float(int(cx + w * 0.5f));
    float y0 = top - 23 * k, y1 = top + 14 * k, lip = top + 21 * k;
    dl->AddRectFilled(ImVec2(x0 + 2 * k, y0 + 4 * k), ImVec2(x1 + 3 * k, lip + 4 * k), IM_COL32(0, 0, 0, 36), 4 * k);
    dl->AddRectFilled(ImVec2(x0, y1 - 4 * k), ImVec2(x1, lip), IM_COL32(172, 164, 128, 255), 5 * k, ImDrawFlags_RoundCornersBottom);
    dl->AddRectFilledMultiColor(ImVec2(x0, y0), ImVec2(x1, y1), IM_COL32(158, 155, 147, 255), IM_COL32(158, 155, 147, 255),
                                IM_COL32(118, 115, 108, 255), IM_COL32(118, 115, 108, 255));
    dl->AddLine(ImVec2(x0, y0 + 0.5f), ImVec2(x1, y0 + 0.5f), IM_COL32(190, 188, 180, 255));
    float in = w * 0.085f, sy = y0 + 13 * k;
    dl->AddRectFilled(ImVec2(x0 + in, sy), ImVec2(x1 - in, sy + 5 * k), IM_COL32(88, 86, 80, 255), 2.5f * k);
}
bool Button(const char* text, ImVec2 size, bool selected, float fontSize = kCaps, float height = 0) {
    ImGuiWindow* w = ImGui::GetCurrentWindow();
    if (w->SkipItems) return false;
    char up[96]; Upper(text, up, sizeof up);
    ImVec2 ts; { Font f(fBold, fontSize); ts = ImGui::CalcTextSize(up); }
    float bw = size.x > 0 ? size.x : ts.x + 26 * S(), bh = height > 0 ? height : RowH();
    ImVec2 a = ImGui::GetCursorScreenPos(), b(a.x + bw, a.y + bh);
    bool clicked = ImGui::InvisibleButton(text, ImVec2(bw, bh));
    bool inked = selected || ImGui::IsItemActive(), hov = ImGui::IsItemHovered();
    ImDrawList* dl = w->DrawList;
    if (inked) dl->AddRectFilled(a, b, kInk);
    else { if (hov) dl->AddRectFilled(a, b, Col(kInk, 0.11f)); Frame(dl, a, b, Px(2.0f), kInk); }
    Font f(fBold, fontSize);
    dl->AddText(ImVec2(a.x + std::floor((bw - ts.x) * 0.5f), a.y + std::floor((bh - ts.y) * 0.5f)), inked ? kPaper : kInk, up);
    return clicked;
}
float ButtonW(const char* text, float fontSize = kCaps) {
    char up[96]; Upper(text, up, sizeof up);
    Font f(fBold, fontSize); return std::floor(ImGui::CalcTextSize(up).x + 26 * S());
}
void Dim(const char* t, ImU32 c = kMuted) {
    Font f(fLabel, kSmall);
    ImGui::PushStyleColor(ImGuiCol_Text, c); ImGui::TextUnformatted(t); ImGui::PopStyleColor();
}
void Sub(const char* title) {                                  // small caps heading with faint dots
    ImGui::Dummy(ImVec2(0, 3 * S()));
    ImVec2 p = ImGui::GetCursorScreenPos(); float full = ImGui::GetContentRegionAvail().x;
    char up[64]; Upper(title, up, sizeof up);
    Font f(fLabel, kSmall); ImVec2 ts = ImGui::CalcTextSize(up);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddText(p, kMuted, up);
    Leader(dl, p.x + ts.x + 10 * S(), p.x + full, p.y + ts.y * 0.58f, 0.32f);
    ImGui::Dummy(ImVec2(full, ts.y + 2 * S()));
}

// text wrapped at spaces only (ImGui's own wrap can split the last word, "your" / "s", at the paper's edge)
void WordWrap(const char* t, float width) {
    std::string line;
    const char* p = t;
    while (*p) {
        const char* e = p; while (*e && *e != ' ') e++;
        std::string word(p, e);
        std::string tryLine = line.empty() ? word : line + " " + word;
        if (!line.empty() && ImGui::CalcTextSize(tryLine.c_str()).x > width) { ImGui::TextUnformatted(line.c_str()); line = word; }
        else line = tryLine;
        p = *e ? e + 1 : e;
    }
    if (!line.empty()) ImGui::TextUnformatted(line.c_str());
}

// ---- the sheet
const char* const kTabs[] = { "Machines", "Attachments", "Trailers" };
const uint64_t kTabType[] = { 0x100, 0x101, 0x102 };
int g_tab = 0, g_deliver = 0;                          // 0 bring to me, 1 at the station, 2 send back, 3 remove
bool g_stockOpen[3] = { false, false, false };         // the game's own rows unfolded, per tab

// a framed bar across the sheet with a turned-down corner arrow: click to fold the rows under it open or shut
bool FoldBar(const char* text, bool open) {
    ImGuiWindow* w = ImGui::GetCurrentWindow();
    if (w->SkipItems) return false;
    const float k = S();
    char up[96]; Upper(text, up, sizeof up);
    ImVec2 a = ImGui::GetCursorScreenPos(); float full = ImGui::GetContentRegionAvail().x, bh = std::floor(28 * k);
    ImVec2 b(a.x + full, a.y + bh);
    bool clicked = ImGui::InvisibleButton(text, ImVec2(full, bh));
    bool hov = ImGui::IsItemHovered(), act = ImGui::IsItemActive();
    ImDrawList* dl = w->DrawList;
    if (open || act) dl->AddRectFilled(a, b, kInk);
    else { if (hov) dl->AddRectFilled(a, b, Col(kInk, 0.11f)); Frame(dl, a, b, Px(2.0f), kInk); }
    ImU32 c = open || act ? kPaper : kInk;
    float s = std::floor(6 * k), cx = a.x + 14 * k + s * 0.5f, cy = a.y + bh * 0.5f;
    if (open) dl->AddTriangleFilled(ImVec2(cx - s, cy - s * 0.55f), ImVec2(cx + s, cy - s * 0.55f), ImVec2(cx, cy + s * 0.65f), c);
    else      dl->AddTriangleFilled(ImVec2(cx - s * 0.55f, cy - s), ImVec2(cx - s * 0.55f, cy + s), ImVec2(cx + s * 0.65f, cy), c);
    Font f(fBold, kCaps * 0.95f);
    ImVec2 ts = ImGui::CalcTextSize(up);
    dl->AddText(ImVec2(a.x + 34 * k, a.y + std::floor((bh - ts.y) * 0.5f)), c, up);
    const char* hint = open ? "HIDE" : "SHOW";
    { Font g(fBold, kCaps * 0.8f); ImVec2 hs = ImGui::CalcTextSize(hint);
      dl->AddText(ImVec2(b.x - 12 * k - hs.x, a.y + std::floor((bh - hs.y) * 0.5f)), Col(c, 0.75f), hint); }
    return clicked;
}
ImVec2 g_pos(-1, -1);
char g_note[128]; ULONGLONG g_noteAt = 0;
char g_toast[96]; ULONGLONG g_toastAt = 0, g_toastLong = 0;   // g_toastAt == g_toastLong: a long toast (6 s)

float Scale() {
    float h = ImGui::GetIO().DisplaySize.y; if (h <= 0) h = 1080.0f;
    float s = h < 800 ? 0.8f : h < 1300 ? 1.0f : h < 1700 ? 1.25f : h < 2000 ? 1.5f : 2.0f;
    return s;
}

void Style(ImGuiStyle& s, float k) {
    auto r = [k](float v) { return float(int(v * k + 0.5f)); };
    s.WindowRounding = s.ChildRounding = s.FrameRounding = s.GrabRounding = s.PopupRounding = s.ScrollbarRounding = 0;
    s.WindowBorderSize = s.ChildBorderSize = 0; s.PopupBorderSize = 1;
    s.WindowPadding = ImVec2(r(26), r(20)); s.FramePadding = ImVec2(r(9), r(6.5f));
    s.ItemSpacing = ImVec2(r(8), r(6)); s.ItemInnerSpacing = ImVec2(r(8), r(5));
    s.ScrollbarSize = r(9); s.GrabMinSize = r(12); s.WindowMinSize = ImVec2(8, 8);   // the slips are small; the sheets set their size
    s.Alpha = 1.0f;
    const ImVec4 ink = ImGui::ColorConvertU32ToFloat4(kInk), none(0, 0, 0, 0);
    auto inkA = [&](float a) { return ImVec4(ink.x, ink.y, ink.z, a); };
    ImVec4* c = s.Colors;
    c[ImGuiCol_Text] = ink; c[ImGuiCol_TextDisabled] = ImGui::ColorConvertU32ToFloat4(kMuted);
    c[ImGuiCol_WindowBg] = none; c[ImGuiCol_ChildBg] = none; c[ImGuiCol_Border] = ink;
    c[ImGuiCol_PopupBg] = ImGui::ColorConvertU32ToFloat4(kPaperTop);
    c[ImGuiCol_ScrollbarBg] = inkA(0.05f); c[ImGuiCol_ScrollbarGrab] = inkA(0.30f);
    c[ImGuiCol_ScrollbarGrabHovered] = inkA(0.45f); c[ImGuiCol_ScrollbarGrabActive] = inkA(0.60f);
    c[ImGuiCol_NavCursor] = none;
}

// "Send back" mode: the game's own send-back (the forward station board's), which knows the mods' rows too
void SendBack(std::uintptr_t site, const Row& r) {
    char why[96];
    bool ok = kit::bring::SendBack(site, r.name, why, sizeof why);
    snprintf(g_note, sizeof g_note, "%s: %s", r.display, why);
    g_noteAt = GetTickCount64();
    if (!ok) { snprintf(g_toast, sizeof g_toast, "%s: %s", r.display, why); g_toastAt = g_toastLong = g_noteAt; }
    Log("spawner: %s (%s), send back: %s", r.display, r.name, why);
}
// "Remove" mode (mods' rows): yours sent back and the row no longer yours, so the forward station's board drops it
void Remove(std::uintptr_t site, const Row& r) {
    char why[96];
    bool ok = kit::bring::Remove(site, r.name, why, sizeof why);
    snprintf(g_note, sizeof g_note, "%s: %s", r.display, why);
    g_noteAt = GetTickCount64();
    if (!ok) { snprintf(g_toast, sizeof g_toast, "%s: %s", r.display, why); g_toastAt = g_toastLong = g_noteAt; }
    Log("spawner: %s (%s), remove: %s", r.display, r.name, why);
}

void Order(std::uintptr_t site, const Row& r) {
    uint32_t flags = g_deliver ? 0x10001 : 1;
    // the game's order runs here and now: a machine that comes is on the site when it returns. Nothing new: say why
    // (the game only logs it): the site's 16 buckets and beds; yours already out there (one of each of yours) is brought
    // to you ("At the station": put down at the forward station)
    // what the spawner brings is yours, as if bought: the forward station's board lists it (bring out, send back), the
    // save keeps it; Remove takes it back. Made yours before the order (so the game delivers it as yours) and the new
    // machine claimed after (the kit's spawns of mods' rows come without an owner). Not loose boxes (no row shipped)
    const int kind = r.type == 0x100 ? 0 : r.type == 0x101 ? 1 : 2;
    char why[128] = "";
    // "At the station" and yours is already out: put down beside the forward station here, free. The game's own order
    // would move it there too, but bills a recovery ($100) for it; and a site without a station is said up front.
    if (g_deliver && kind != 2) {
        const int re = kit::bring::Restation(site, r.name, r.cls.c_str(), kind, why, sizeof why);
        if (re != 0) {
            g_noteAt = GetTickCount64();
            if (re > 0) {
                if (!r.cls.empty()) kit::bring::ClaimRow(site, r.name);
                snprintf(g_note, sizeof g_note, "%s: yours was out on the site \xC2\xB7 now waiting at the station", r.display);
                Log("spawner: %s (%s), at the station: yours was out on the site, put down at the station", r.display, r.name);
            } else {
                snprintf(g_note, sizeof g_note, "%s: %s", r.display, why);
                snprintf(g_toast, sizeof g_toast, "%s: %s", r.display, why);
                g_toastAt = g_toastLong = g_noteAt;
                Log("spawner: %s (%s), at the station: %s", r.display, r.name, why);
            }
            return;
        }
    }
    // "Bring to me" and yours is already beside you: another one (as many as you like)
    if (!g_deliver && kind != 2) {
        char made[32] = "";
        const int an = kit::bring::Another(site, r.name, r.cls.c_str(), made, sizeof made, why, sizeof why);
        if (an != 0) {
            g_noteAt = GetTickCount64();
            if (an > 0) {
                snprintf(g_note, sizeof g_note, "%s: another one \xC2\xB7 beside you", r.display);
                Log("spawner: %s (%s), bring to me: yours was beside you already, another one: %s", r.display, r.name, made);
            } else {
                snprintf(g_note, sizeof g_note, "%s: %s", r.display, why);
                snprintf(g_toast, sizeof g_toast, "%s: %s", r.display, why);
                g_toastAt = g_toastLong = g_noteAt;
                Log("spawner: %s (%s), another one: %s", r.display, r.name, why);
            }
            return;
        }
    }
    const bool own = !r.cls.empty(), had = own && kit::bring::Owned(site, r.name);
    // "Bring to me" from the seat of a machine: the game refuses it, the kit brings it. Trailers too where the game's
    // order brings them (staging); the kit's F6 path spawns those itself
    if (!g_deliver && (kind != 2 || g_light) && own) {
        char made[32] = "";
        const int se = kit::bring::Seated(site, r.name, r.cls.c_str(), kind, made, sizeof made, why, sizeof why);
        if (se != 0) {
            g_noteAt = GetTickCount64();
            snprintf(g_note, sizeof g_note, "%s: %s", r.display, why);
            if (se > 0) {
                if (!had) kit::bring::Own(site, r.name);
                Log("spawner: %s (%s), bring to me from the seat: %s%s%s", r.display, r.name, why, *made ? ", " : "", made);
            } else {
                snprintf(g_toast, sizeof g_toast, "%s: %s", r.display, why);
                g_toastAt = g_toastLong = g_noteAt;
                Log("spawner: %s (%s), bring to me from the seat: %s", r.display, r.name, why);
            }
            return;
        }
    }
    if (own && !had) kit::bring::Own(site, r.name);
    const uint64_t before = kit::bring::Machines(site);
    kit::bring::Order(site, r.name, flags);               // the station's order, as the kit's F6 menu sends it
    const uint64_t after = kit::bring::Machines(site);
    g_noteAt = GetTickCount64();
    if (!net::IsHost(site)) {                              // a guest: the game asks the host, whose game sends it
        snprintf(g_note, sizeof g_note, "%s: asked the host for it", r.display);
        Log("spawner: %s (%s), asked of the host (this game is a guest)", r.display, r.name);
        return;
    }
    if (before == UINT64_MAX || after == UINT64_MAX || after > before) {
        snprintf(g_note, sizeof g_note, g_deliver ? "%s ordered \xC2\xB7 waiting at the station" : "%s ordered \xC2\xB7 on its way to you", r.display);
        Log("spawner: %s (%s), %s", r.display, r.name, g_deliver ? "at the station" : "bring to me");
        if (own && before != UINT64_MAX && after != UINT64_MAX) kit::bring::Claim(site, before, after);
        return;
    }
    // (an "At the station" row of yours out on the site never gets here: Restation above took it, so Nothing does not
    // bring it to you)
    kit::bring::Nothing(site, r.name, r.cls.c_str(), kind, why, sizeof why);
    // nothing came: one of the row on the site stays yours (claimed), else the row goes back to how it was
    if (own && !kit::bring::ClaimRow(site, r.name) && !had) kit::bring::Disown(site, r.name);
    snprintf(g_note, sizeof g_note, "%s: %s", r.display, why);
    snprintf(g_toast, sizeof g_toast, "%s: %s", r.display, why);
    g_toastAt = g_toastLong = g_noteAt;
    Log("spawner: %s (%s), nothing new came: %s", r.display, r.name, why);
}

// ---- the self-test: mods\spawner_test.txt (any text; "attachments" in it adds the attachment rows) starts it in a site.
// Each machine and trailer row, one after the other, the way the sheet does it: Bring to me, then 3 s later Remove,
// then 3 s later a look at what is left. One line per row in mods\spawner_test_result.txt and the log ("spawntest:").
// PASS: something came (or yours was brought), and after Remove what came is gone, or the note says the game keeps it.
struct SelfTest {
    bool on = false; size_t next = 0; int phase = 0; ULONGLONG at = 0; int saveDeliver = 0;
    bool attachments = false; int pass = 0, fail = 0, skip = 0;
    uintptr_t site = 0;
    std::vector<size_t> todo; std::string before, ordered, removed, made; FILE* out = nullptr;
};
SelfTest g_st;
std::string GameDir() {
    char exe[MAX_PATH] = ""; GetModuleFileNameA(nullptr, exe, MAX_PATH);
    std::string d = exe; return d.substr(0, d.find_last_of("\\/") + 1);
}
std::vector<std::string> NameList(std::uintptr_t site) {
    static char buf[65536];
    std::vector<std::string> v;
    if (!kit::bring::Names(site, buf, sizeof buf)) return v;
    for (char *p = buf, *e; *p; p = e + 1) { e = strchr(p, '\n'); if (!e) break; v.emplace_back(p, e); }
    return v;
}
std::string NewNames(const std::string& before, const std::vector<std::string>& now) {
    std::string r;
    for (auto& n : now) if (before.find("\n" + n + "\n") == std::string::npos) r += (r.empty() ? "" : ", ") + n;
    return r;
}
std::string Joined(const std::vector<std::string>& v) { std::string s = "\n"; for (auto& n : v) s += n + "\n"; return s; }
void TestLine(const char* fmt, ...) {
    char t[640]; va_list a; va_start(a, fmt); vsnprintf(t, sizeof t, fmt, a); va_end(a);
    Log("spawntest: %s", t);
    if (g_st.out) { fprintf(g_st.out, "%s\n", t); fflush(g_st.out); }
}
void SelfTestStart(std::uintptr_t site, const std::string& args) {
    if (g_light) g_catalog.Refresh(site, Log, true);
    g_st = SelfTest{};
    g_st.site = site;
    g_st.attachments = args.find("attachments") != std::string::npos;
    for (size_t i = 0; i < g_catalog.items.size(); i++) {
        const Row& r = g_catalog.items[i];
        if (r.cls.empty() || r.type == 0x1) continue;  // loose items outside station ownership
        if (r.type == 0x101 && !g_st.attachments) continue;
        g_st.todo.push_back(i);
    }
    g_st.out = fopen((GameDir() + "mods\\spawner_test_result.txt").c_str(), "wb");
    g_st.saveDeliver = g_deliver; g_deliver = 0;
    g_st.on = true; g_st.at = GetTickCount64();
    TestLine("Dirt Town spawner self-test: %zu rows (%s), %s", g_st.todo.size(),
             g_st.attachments ? "machines, attachments, trailers" : "machines and trailers",
             kit::bring::OnFoot(site) ? "on foot" : "SEATED (the test is meant on foot)");
}
void SelfTestStep(std::uintptr_t site) {
    if (!g_st.on || GetTickCount64() < g_st.at) return;
    if (site && g_st.site == site) g_catalog.Refresh(site, Log);
    if (!site || g_st.site != site) { TestLine("left the site: stopped after %zu rows", g_st.next); g_st.on = false; }
    else if (g_st.next < g_st.todo.size() && g_st.todo[g_st.next] >= g_catalog.items.size()) {
        TestLine("catalog changed: stopped");
        g_st.on = false;
    } else if (g_st.next >= g_st.todo.size()) {
        TestLine("done: %d PASS, %d FAIL, %d SKIP (the game cannot spawn those)", g_st.pass, g_st.fail, g_st.skip);
        g_st.on = false;
    }
    if (!g_st.on) { g_deliver = g_st.saveDeliver; if (g_st.out) fclose(g_st.out); g_st.out = nullptr; return; }
    const Row& r = g_catalog.items[g_st.todo[g_st.next]];
    if (g_st.phase == 0) {                                 // bring to me
        g_st.before = Joined(NameList(site));
        g_note[0] = 0;
        Order(site, r);
        g_st.ordered = g_note;
        g_st.phase = 1; g_st.at = GetTickCount64() + 3000;
    } else if (g_st.phase == 1) {                          // what came, then remove
        if (strstr(g_st.ordered.c_str(), "cannot spawn this one")) {    // the game's own limit: nothing to remove
            g_st.skip++;
            TestLine("SKIP  %-22s %-18s | %s", r.display, r.name, g_st.ordered.c_str());
            g_st.next++; g_st.phase = 0; g_st.at = GetTickCount64() + 1000;
            return;
        }
        g_st.made = NewNames(g_st.before, NameList(site));
        g_note[0] = 0;
        Remove(site, r);
        g_st.removed = g_note;
        g_st.phase = 2; g_st.at = GetTickCount64() + 3000;
    } else {                                               // what is left
        const std::string now = Joined(NameList(site));
        std::string left;
        for (size_t p = 0, q; p < g_st.made.size(); p = q + 2) {
            q = g_st.made.find(", ", p); if (q == std::string::npos) q = g_st.made.size();
            std::string n = g_st.made.substr(p, q - p);
            if (now.find("\n" + n + "\n") != std::string::npos) left += (left.empty() ? "" : ", ") + n;
        }
        const bool came = !g_st.made.empty() || strstr(g_st.ordered.c_str(), "yours was") || strstr(g_st.ordered.c_str(), "brought") ||
                          strstr(g_st.ordered.c_str(), "site's own one is here");
        const bool keeps = strstr(g_st.removed.c_str(), "it stays") != nullptr;
        const bool ok = came && (left.empty() || keeps) && !strstr(g_st.removed.c_str(), "not removed") &&
                        !strstr(g_st.removed.c_str(), "failed") && !strstr(g_st.removed.c_str(), "would not");
        (ok ? g_st.pass : g_st.fail)++;
        TestLine("%s  %-22s %-18s | order: %s | came: %s | remove: %s | left: %s", ok ? "PASS" : "FAIL",
                 r.display, r.name, g_st.ordered.c_str(), g_st.made.empty() ? "-" : g_st.made.c_str(), g_st.removed.c_str(),
                 left.empty() ? "-" : left.c_str());
        g_st.next++; g_st.phase = 0; g_st.at = GetTickCount64() + 1000;
    }
}
void SelfTestPoll(std::uintptr_t site) {
    static ULONGLONG lastLook = 0;
    if (g_st.on) { SelfTestStep(site); return; }
    if (!site || GetTickCount64() - lastLook < 1000) return;
    lastLook = GetTickCount64();
    const std::string path = GameDir() + "mods\\spawner_test.txt";
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return;
    char buf[256] = ""; size_t n = fread(buf, 1, sizeof buf - 1, f); buf[n] = 0; fclose(f);
    const std::string done = GameDir() + "mods\\spawner_test.done";
    DeleteFileA(done.c_str()); MoveFileA(path.c_str(), done.c_str());
    if (g_light && !g_lightSheet) { Log("spawntest: the spawner is off on this build: no test"); return; }
    SelfTestStart(site, buf);
}

void Sheet(std::uintptr_t site) {
    static int lastSheetFrame = -2;
    if (g_light) g_catalog.Refresh(site, Log, ImGui::GetFrameCount() != lastSheetFrame + 1);
    lastSheetFrame = ImGui::GetFrameCount();
    ImGuiIO& io = ImGui::GetIO();
    const ImVec2 disp = io.DisplaySize;
    const float k = g_k, clipRoom = 26.0f * k;
    const float w = std::fmin(500.0f * k, disp.x - 20), h = std::fmin(640.0f * k, disp.y * 0.86f);
    if (g_pos.x < 0) g_pos = ImVec2(std::floor(disp.x - w - 40 * k), std::floor(70 * k));
    ImGui::SetNextWindowPos(g_pos, ImGuiCond_Appearing);
    ImGui::SetNextWindowSize(ImVec2(w, h), ImGuiCond_Always);
    const ImGuiWindowFlags fl = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking;
    if (!ImGui::Begin("##dtspawner", nullptr, fl)) { ImGui::End(); return; }
    ImVec2 pos = ImGui::GetWindowPos(), sz = ImGui::GetWindowSize();
    ImVec2 fix(pos.x < 0 ? 0 : pos.x + sz.x > disp.x ? disp.x - sz.x : pos.x, pos.y < clipRoom ? clipRoom : pos.y + sz.y > disp.y ? disp.y - sz.y : pos.y);
    if (fix.x != pos.x || fix.y != pos.y) ImGui::SetWindowPos(fix);
    g_pos = fix;

    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 wp = ImGui::GetWindowPos(), ws = ImGui::GetWindowSize();
    dl->PushClipRectFullScreen();
    Paper(dl, wp, ImVec2(wp.x + ws.x, wp.y + ws.y));
    Clip(dl, wp.x + ws.x * 0.5f, wp.y, ws.x * 0.24f);
    dl->PopClipRect();

    // title, the red cross, the heavy rule
    ImGui::Dummy(ImVec2(0, 4 * k));
    { Font f(fBlack, kTitle); ImGui::TextUnformatted("SPAWNER"); }
    {
        ImVec2 back = ImGui::GetCursorScreenPos();
        float c = 22 * k;
        ImVec2 a(wp.x + ws.x - ImGui::GetStyle().WindowPadding.x - c, wp.y + ImGui::GetStyle().WindowPadding.y + 8 * k);
        ImGui::SetCursorScreenPos(a);
        if (ImGui::InvisibleButton("##close", ImVec2(c, c))) g_spawnerOpen = 0;
        bool hov = ImGui::IsItemHovered();
        if (hov) { Font f(fLabel, kSmall); ImGui::SetTooltip("Put the spawner away (%s brings it back)", g_keyName); }
        float in = hov ? 2 * k : 3.5f * k;
        dl->AddLine(ImVec2(a.x + in, a.y + in), ImVec2(a.x + c - in, a.y + c - in), kRed, 4.2f * k);
        dl->AddLine(ImVec2(a.x + c - in, a.y + in), ImVec2(a.x + in, a.y + c - in), kRed, 4.2f * k);
        ImGui::SetCursorScreenPos(back);
    }
    {
        ImVec2 p = ImGui::GetCursorScreenPos(); float full = ImGui::GetContentRegionAvail().x, t = float(int(3 * k + 0.5f));
        dl->AddRectFilled(p, ImVec2(p.x + full, p.y + t), kInk);
        ImGui::Dummy(ImVec2(full, t + 3 * k));
    }
    Dim(site ? "IN A SITE" : "NOT IN A SITE \xC2\xB7 LOAD ONE TO ORDER");
    ImGui::Dummy(ImVec2(0, 3 * k));

    // the tabs, equal widths across the sheet
    {
        float gap = 5 * k, full = ImGui::GetContentRegionAvail().x, bw = std::floor((full - gap * 2) / 3);
        for (int i = 0; i < 3; i++) {
            if (i) ImGui::SameLine(0, gap);
            ImGui::PushID(i);
            if (Button(kTabs[i], ImVec2(i == 2 ? full - (bw + gap) * 2 : bw, 0), g_tab == i)) g_tab = i;
            ImGui::PopID();
        }
    }
    // where it goes
    {
        ImGui::Dummy(ImVec2(0, 2 * k));
        const char* opts[] = { "Bring to me", "At the station", "Send back", "Remove" };
        const char* tips[] = { "Spawn it next to you (it is yours from then on). Yours is out: it comes to you; again: another one",
                               "Spawn it at the forward station (it is yours from then on). Yours is out: it goes to the station",
                               "Send yours back to the depot: still yours, the forward station's board brings it out again",
                               g_light ? "Send yours back and it is no longer yours (gone from the board)"
                                       : "Mods' machines: send yours back and it is no longer yours (gone from the board)" };
        float gap = 5 * k, total = 0;
        for (int i = 0; i < 4; i++) total += (i ? gap : 0) + ButtonW(opts[i], kCaps * 0.88f);
        ImVec2 p = ImGui::GetCursorScreenPos(); float full = ImGui::GetContentRegionAvail().x, bh = std::floor(24 * k);
        {
            Font f(fLabel, kLabel);
            ImVec2 ts = ImGui::CalcTextSize("Order");
            if (ts.x + 20 * k < full - total) {                      // the label only when the four fit beside it
                dl->AddText(ImVec2(p.x, p.y + (bh - ts.y) * 0.5f), kInk, "Order");
                Leader(dl, p.x + ts.x + 10 * k, p.x + full - total - 10 * k, p.y + bh * 0.62f);
            }
        }
        ImGui::SetCursorScreenPos(ImVec2(p.x + std::fmax(0.0f, full - total), p.y));
        for (int i = 0; i < 4; i++) {
            if (i) ImGui::SameLine(0, gap);
            ImGui::PushID(10 + i);
            if (Button(opts[i], ImVec2(0, 0), g_deliver == i, kCaps * 0.88f, bh)) g_deliver = i;
            if (ImGui::IsItemHovered()) { Font f(fLabel, kSmall); ImGui::SetTooltip("%s", tips[i]); }
            ImGui::PopID();
        }
    }

    // the list
    float footer = 2 * ImGui::GetTextLineHeightWithSpacing() + 34 * k;
    ImGui::Dummy(ImVec2(0, 2 * k));
    ImGui::BeginChild("##rows", ImVec2(0, -footer), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
    {
        ImDrawList* cl = ImGui::GetWindowDrawList();
        auto inTab = [](const Row& r) { return r.type == kTabType[g_tab] || (g_tab == 1 && r.type == 0x1); };
        int mods = 0, stock = 0;
        for (const Row& r : g_catalog.items) if (inTab(r)) (r.mod.empty() ? stock : mods)++;
        // the mods' rows first, then the game's own folded away under a bar (open it to see them)
        for (int pass = 0; pass < 2; pass++) {
            if (pass == 0) {
                Sub("From mods");
                if (!mods) Dim(g_tab == 0 ? "No mod adds a machine." : g_tab == 1 ? "No mod adds an attachment." : "No mod adds a trailer.");
            } else {
                ImGui::Dummy(ImVec2(0, 6 * k));
                char t[64];
                snprintf(t, sizeof t, "%s \xC2\xB7 %d", g_tab == 0 ? "The game's machines" : g_tab == 1 ? "The game's attachments" : "The game's trailers", stock);
                if (FoldBar(t, g_stockOpen[g_tab])) g_stockOpen[g_tab] = !g_stockOpen[g_tab];
                if (!g_stockOpen[g_tab]) break;
                ImGui::Dummy(ImVec2(0, 2 * k));
            }
            for (const Row& r : g_catalog.items) {
                if (!inTab(r) || r.mod.empty() != (pass == 1)) continue;
                ImGui::PushID(r.row);
                ImVec2 p = ImGui::GetCursorScreenPos(); float full = ImGui::GetContentRegionAvail().x, rh = RowH();
                const char* btn = g_deliver == 2 ? "Send back" : g_deliver == 3 ? "Remove" : "Spawn"; float bw = ButtonW(btn, kCaps * 0.88f), bh = std::floor(24 * k);
                float right = p.x + full - bw;
                {
                    Font f(fLabel, kLabel);
                    ImVec2 ts = ImGui::CalcTextSize(r.display);
                    cl->AddText(ImVec2(p.x, p.y + (rh - ts.y) * 0.5f), kInk, r.display);
                    float x = p.x + ts.x + 10 * k;
                    if (!r.mod.empty()) {                       // the mod's name in a small inked tag
                        // a long row name leaves less room: try a smaller tag, then cut the mod's name short ("..")
                        char up[48]; Upper(r.mod.c_str(), up, sizeof up);
                        const float room = right - 10 * k - (x + 8 * k);
                        for (float sz : { 0.80f, 0.70f }) {
                            Font g(fBold, kCaps * sz);
                            char txt[52]; std::snprintf(txt, sizeof txt, "%s", up);
                            ImVec2 tt = ImGui::CalcTextSize(txt);
                            for (size_t n = std::strlen(up); tt.x + 12 * k > room && n > 3 && sz < 0.75f; ) {
                                while (n > 3 && up[n - 1] == ' ') n--;
                                --n; std::snprintf(txt, sizeof txt, "%.*s..", int(n), up);
                                tt = ImGui::CalcTextSize(txt);
                            }
                            if (tt.x + 12 * k > room) continue;
                            float tx = right - 10 * k - tt.x - 12 * k, ty = p.y + std::floor((rh - tt.y - 6 * k) * 0.5f);
                            cl->AddRectFilled(ImVec2(tx, ty), ImVec2(tx + tt.x + 12 * k, ty + tt.y + 6 * k), Col(kInk, 0.85f));
                            cl->AddText(ImVec2(tx + 6 * k, ty + 3 * k), kPaper, txt);
                            right = tx;
                            break;
                        }
                    }
                    Leader(cl, x, right - 10 * k, p.y + rh * 0.62f);
                }
                ImGui::SetCursorScreenPos(ImVec2(p.x + full - bw, p.y + std::floor((rh - bh) * 0.5f)));
                // Remove is for mods' rows: the game's own come back from its owned file (classes you drove)
                const bool off = !site ||
                    (g_deliver == 3 && ((r.mod.empty() && !g_light) || r.cls.empty()));
                if (off) ImGui::BeginDisabled();
                if (Button(btn, ImVec2(bw, 0), false, kCaps * 0.88f, bh) && site) {
                    if (g_deliver == 2) SendBack(site, r); else if (g_deliver == 3) Remove(site, r); else Order(site, r);
                }
                if (off) ImGui::EndDisabled();
                if (site && g_deliver == 3 && off && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                    Font f(fLabel, kSmall);
                    ImGui::SetTooltip(r.mod.empty() ? "The game's own machines: use Send back" : "Loose boxes are not on the board: pick it up or leave it");
                }
                ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + rh));
                ImGui::Dummy(ImVec2(full, 0));
                ImGui::PopID();
            }
        }
        ImGui::Dummy(ImVec2(0, 4 * k));
    }
    ImGui::EndChild();

    // what just happened, the pencil rule and the small print
    {
        ImVec2 p = ImGui::GetCursorScreenPos(); float full = ImGui::GetContentRegionAvail().x;
        ImGui::Dummy(ImVec2(full, 2 * k));
        {   // two lines kept for the note, so a long one wraps instead of running off the paper
            Font f(fMono, kMono * 0.92f);
            const float y0 = ImGui::GetCursorPosY(), two = 2 * ImGui::GetTextLineHeight() + ImGui::GetStyle().ItemSpacing.y;
            if (g_noteAt && GetTickCount64() - g_noteAt < 6000) WordWrap(g_note, full);
            ImGui::SetCursorPosY(y0 + two);
        }
        p = ImGui::GetCursorScreenPos();
        dl->AddRectFilled(ImVec2(p.x, p.y + 2 * k), ImVec2(p.x + full, p.y + 2 * k + (k < 1.25f ? 1.0f : 2.0f)), kRule);
        ImGui::Dummy(ImVec2(full, 6 * k));
        char foot[96]; snprintf(foot, sizeof foot, "Dirt Town spawner \xC2\xB7 %s puts it away", g_keyName);
        Dim(foot);
    }
    ImGui::End();
}

// a value on an inked bar: label, the bar, the value in typewriter
void Gauge(const char* label, float frac, const char* val, ImU32 fill, float valueW = 84) {
    const float k = S();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetCursorScreenPos(); float full = ImGui::GetContentRegionAvail().x, rh = std::floor(23 * k);
    float lw = std::floor(92 * k), vw = std::floor(valueW * k);
    { Font f(fLabel, kLabel * 0.95f); ImVec2 ts = ImGui::CalcTextSize(label); dl->AddText(ImVec2(p.x, p.y + std::floor((rh - ts.y) * 0.5f)), kInk, label); }
    { Font f(fMonoBold, kMono * 0.95f); ImVec2 ts = ImGui::CalcTextSize(val); dl->AddText(ImVec2(p.x + full - ts.x, p.y + std::floor((rh - ts.y) * 0.5f)), kInk, val); }
    ImVec2 a(p.x + lw, p.y + std::floor(5 * k)), b(p.x + full - vw, p.y + rh - std::floor(5 * k));
    float t = frac > 1 ? 1 : frac < 0 || !(frac == frac) ? 0 : frac;
    dl->AddRectFilled(a, b, Col(kInk, 0.06f));
    if (t > 0) dl->AddRectFilled(ImVec2(a.x + Px(2), a.y + Px(2)), ImVec2(a.x + Px(2) + (b.x - a.x - Px(4)) * t, b.y - Px(2)), fill);
    for (int i = 1; i < 4; i++) { float x = std::floor(a.x + (b.x - a.x) * i / 4); dl->AddRectFilled(ImVec2(x, b.y - 4 * k), ImVec2(x + Px(1.2f), b.y), Col(kInk, 0.5f)); }
    Frame(dl, a, b, Px(1.5f), kInk);
    ImGui::Dummy(ImVec2(full, rh));
}

// a slip of paper at the top of the screen for a moment
void Toast() {
    ImGuiIO& io = ImGui::GetIO();
    const float k = g_k;
    ImVec2 ts; { Font f(fBold, kCaps); char up[96]; Upper(g_toast, up, sizeof up); ts = ImGui::CalcTextSize(up); }
    float w = ts.x + 44 * k, h = ts.y + 26 * k;
    ImGui::SetNextWindowPos(ImVec2(std::floor((io.DisplaySize.x - w) * 0.5f), std::floor(90 * k)), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(w, h), ImGuiCond_Always);
    const ImGuiWindowFlags fl = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoInputs |
        ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav;
    if (ImGui::Begin("##dttoast", nullptr, fl)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 wp = ImGui::GetWindowPos(), ws = ImGui::GetWindowSize();
        dl->PushClipRectFullScreen();
        Paper(dl, wp, ImVec2(wp.x + ws.x, wp.y + ws.y));
        dl->AddRectFilled(wp, ImVec2(wp.x + std::floor(6 * k), wp.y + ws.y), kRed);
        Font f(fBold, kCaps); char up[96]; Upper(g_toast, up, sizeof up);
        dl->AddText(ImVec2(wp.x + std::floor((ws.x - ts.x) * 0.5f + 3 * k), wp.y + std::floor((ws.y - ts.y) * 0.5f)), kInk, up);
        dl->PopClipRect();
    }
    ImGui::End();
}

// ---- the HUD's paper slips: a trailer's controls within reach, the tank you drive, passing notes
// a key in an inked box, as the game's own key chips; returns its width
float KeyChip(ImDrawList* dl, ImVec2 p, float h, const char* key, bool draw = true) {
    const float k = S();
    char up[24]; Upper(key, up, sizeof up);
    Font f(fBold, kCaps * 0.92f);
    ImVec2 ts = ImGui::CalcTextSize(up);
    float w = std::floor(std::fmax(ts.x + 14 * k, h));
    if (draw) {
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), kInk, 3 * k);
        dl->AddText(ImVec2(p.x + std::floor((w - ts.x) * 0.5f), p.y + std::floor((h - ts.y) * 0.5f)), kPaper, up);
    }
    return w;
}
// the slip's paper with a red edge, behind what the window holds
void Slip(ImDrawList* dl, ImVec2 a, ImVec2 b) {
    dl->PushClipRectFullScreen();
    Paper(dl, a, b);
    dl->AddRectFilled(a, ImVec2(a.x + std::floor(6 * S()), b.y), kRed);
    dl->PopClipRect();
}
constexpr ImGuiWindowFlags kHudFlags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar |
    ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoInputs |
    ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoBringToFrontOnFocus;

// what is in reach on foot (or the bed from the cab): bottom centre, above the tool belt
void Cards(const MLCard* c, int n) {
    ImGuiIO& io = ImGui::GetIO();
    const float k = g_k, padX = std::floor(22 * k), padY = std::floor(12 * k), chipH = std::floor(24 * k), gap = std::floor(18 * k);
    // measure: each card is its title (small caps), its state, then its keys in a row and a hint
    float w = 0, h = 0;
    for (int i = 0; i < n; i++) {
        char up[64]; Upper(c[i].title, up, sizeof up);
        { Font f(fBold, kCaps); w = std::fmax(w, ImGui::CalcTextSize(up).x); h += ImGui::GetTextLineHeight(); }
        { Font f(fLabel, kLabel); w = std::fmax(w, ImGui::CalcTextSize(c[i].state).x); h += ImGui::GetTextLineHeight() + 2 * k; }
        if (c[i].keys) {
            float row = 0;
            for (int j = 0; j < c[i].keys; j++) {
                row += KeyChip(nullptr, ImVec2(0, 0), chipH, c[i].key[j], false) + 8 * k;
                Font f(fLabel, kLabel * 0.95f); row += ImGui::CalcTextSize(c[i].what[j]).x + (j + 1 < c[i].keys ? gap : 0);
            }
            w = std::fmax(w, row); h += chipH + 6 * k;
        }
        if (c[i].hint && c[i].hint[0]) { Font f(fLabel, kSmall); w = std::fmax(w, ImGui::CalcTextSize(c[i].hint).x); h += ImGui::GetTextLineHeight() + 2 * k; }
        if (i + 1 < n) h += 14 * k;
    }
    w = std::floor(std::fmax(w, 220 * k) + padX * 2 + 6 * k); h = std::floor(h + padY * 2);
    ImGui::SetNextWindowPos(ImVec2(std::floor((io.DisplaySize.x - w) * 0.5f), std::floor(io.DisplaySize.y * 0.865f - h)), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(w, h), ImGuiCond_Always);
    if (ImGui::Begin("##dtcards", nullptr, kHudFlags)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 wp = ImGui::GetWindowPos();
        Slip(dl, wp, ImVec2(wp.x + w, wp.y + h));
        dl->PushClipRectFullScreen();
        float x0 = wp.x + padX + 6 * k, y = wp.y + padY;
        for (int i = 0; i < n; i++) {
            if (i) {                                            // a pencil rule between two cards
                dl->AddRectFilled(ImVec2(x0, y + 6 * k), ImVec2(wp.x + w - padX, y + 6 * k + Px(1.2f)), kRule);
                y += 14 * k;
            }
            char up[64]; Upper(c[i].title, up, sizeof up);
            { Font f(fBold, kCaps); dl->AddText(ImVec2(x0, y), kMuted, up); y += ImGui::GetTextLineHeight(); }
            { Font f(fLabel, kLabel); dl->AddText(ImVec2(x0, y), kInk, c[i].state); y += ImGui::GetTextLineHeight() + 2 * k; }
            if (c[i].keys) {
                float x = x0; y += 3 * k;
                for (int j = 0; j < c[i].keys; j++) {
                    x += KeyChip(dl, ImVec2(x, y), chipH, c[i].key[j]) + 8 * k;
                    Font f(fLabel, kLabel * 0.95f);
                    ImVec2 ts = ImGui::CalcTextSize(c[i].what[j]);
                    dl->AddText(ImVec2(x, y + std::floor((chipH - ts.y) * 0.5f)), kInk, c[i].what[j]);
                    x += ts.x + gap;
                }
                y += chipH + 3 * k;
            }
            if (c[i].hint && c[i].hint[0]) { Font f(fLabel, kSmall); dl->AddText(ImVec2(x0, y + 2 * k), kMuted, c[i].hint); y += ImGui::GetTextLineHeight() + 2 * k; }
        }
        dl->PopClipRect();
    }
    ImGui::End();
}


bool OurWindow() { DWORD pid = 0; GetWindowThreadProcessId(GetForegroundWindow(), &pid); return pid == GetCurrentProcessId(); }

void FrameImpl(std::uintptr_t site) {
    static bool last = false;
    bool fg = OurWindow();
    if (g_lightSheet) {
        auto key = cfg::Key("mod_loader", "spawner menu");
        snprintf(g_keyName, sizeof g_keyName, "%s", cfg::Name(key).c_str());
        bool down = fg && cfg::Held(key);
        if (down && !last) g_spawnerOpen ^= 1;
        last = down;
    }
    const bool scripts = luau::Api() != nullptr;
    if (scripts) {
        char item[64]; bool station = false; float mv[4];
        while (site && luau::TakeSpawn(item, sizeof item, &station, mv)) {
            if (mv[0] == 3) { luau::CompleteNow(site, item); continue; }
            if (mv[0] == 2) { luau::RemoveNow(site, item); continue; }
            if (mv[0] != 0) { kit::bring::MoveTo(site, item, mv[1], mv[2], mv[3]); continue; }
            if (g_light) g_catalog.Refresh(site, Log, true);
            const Row* hit = nullptr;
            for (auto& r : g_catalog.items) if (!strcmp(r.name, item)) { hit = &r; break; }
            if (!hit) { Log("spawner: loader.spawn(\"%s\"): no such item in the shop", item); continue; }
            const int keep = g_deliver; g_deliver = station ? 1 : 0;
            Order(site, *hit);
            g_deliver = keep;
        }
    }
    if (cfg::ModderMode() && g_lightSheet) SelfTestPoll(site);
    // passing notes: the mods' (ModLoaderApi Toast) come up on the slip
    if (const char* t = ml::TakeToast()) { snprintf(g_toast, sizeof g_toast, "%s", t); g_toastAt = GetTickCount64(); }
    bool toast = g_toastAt && GetTickCount64() - g_toastAt < (g_toastAt == g_toastLong ? 6000u : 2500u);
    MLCard cards[4];
    int ncards = fg ? ml::Cards(cards, 4) : 0;
    bool mods = ml::Wants(ML_FRAME);
    bool insp = cfg::ModderMode() && inspector::Poll(fg);
    static char shows[16][208];
    int nshows = scripts ? luau::Shows(shows, 16) : 0;
    ImGuiContext* ctx0 = *(ImGuiContext**)(g_ib + kGImGui);
    static luau::MarkerOut marks[32];
    int nmarks = scripts && ctx0 ? luau::Markers(marks, 32, ctx0->IO.DisplaySize.x, ctx0->IO.DisplaySize.y) : 0;
    static luau::GaugeOut gauges[12];
    int ngauges = scripts ? luau::Gauges(gauges, 12) : 0;               // scripts' loader.gauge bars
    if (!g_spawnerOpen && !toast && !ncards && !mods && !insp && !nshows && !nmarks && !ngauges) return;
    ImGuiContext* ctx = *(ImGuiContext**)(g_ib + kGImGui);
    if (!ctx || !ctx->WithinFrameScope) return;
    ImGui::SetCurrentContext(ctx);
    static bool fontsDone = false;
    if (!fontsDone) {                                  // the game's faces, by the file names it gave them
        fontsDone = true;
        auto find = [](const char* file) -> ImFont* {
            for (ImFont* f : ImGui::GetIO().Fonts->Fonts)
                for (ImFontConfig* c : f->Sources)
                    if (c && !_strnicmp(c->Name, file, strlen(file))) return f;
            return nullptr;
        };
        ImFont* def = ImGui::GetFont();
        fBold = find("Roboto-Bold"); fLabel = find("Roboto-Regular"); fBlack = find("Roboto-Black");
        fMono = find("CourierPrime-Regular"); fMonoBold = find("CourierPrime-Bold");
        std::string names;
        for (ImFont* f : ImGui::GetIO().Fonts->Fonts) names += std::string(names.empty() ? "" : ", ") + f->GetDebugName();
        Log("spawner: the game's fonts: %s (bold %s, regular %s, black %s, courier %s); backend flags 0x%x",
            names.c_str(), fBold ? "yes" : "no", fLabel ? "yes" : "no", fBlack ? "yes" : "no", fMono ? "yes" : "no",
            (unsigned)ImGui::GetIO().BackendFlags);
        if (!fBold) fBold = def;
        if (!fLabel) fLabel = def;
        if (!fBlack) fBlack = fBold;
        if (!fMono) fMono = fLabel;
        if (!fMonoBold) fMonoBold = fMono;
    }
    g_k = Scale();
    ImGuiStyle saved = ImGui::GetStyle();
    Style(ImGui::GetStyle(), g_k);
    if (mods) ml::Frame(site);                             // code mods draw here (their own windows, in this style)
    if (ncards) Cards(cards, ncards);
    if (g_spawnerOpen) Sheet(site);
    if (toast) Toast();
    if (nshows) {                                          // scripts' lines: a slip on the left, the paper look
        ImDrawList* dl = ImGui::GetForegroundDrawList();
        Font f(fMono ? fMono : ImGui::GetFont(), kCaps * 1.05f);
        float w = 0, lh = ImGui::GetTextLineHeight(), pad = Px(8);
        for (int i = 0; i < nshows; i++) w = std::max(w, ImGui::CalcTextSize(shows[i]).x);
        ImVec2 a(Px(24), ImGui::GetIO().DisplaySize.y * 0.32f), b(a.x + w + pad * 2, a.y + lh * nshows + pad * 2);
        Paper(dl, a, b);
        for (int i = 0; i < nshows; i++) dl->AddText(ImVec2(a.x + pad, a.y + pad + lh * i), kInk, shows[i]);
    }
    if (ngauges) {                                         // scripts' gauges: a slip on the right, label, bar, value
        ImDrawList* dl = ImGui::GetForegroundDrawList();
        Font f(fMono ? fMono : ImGui::GetFont(), kCaps * 1.05f);
        float lh = ImGui::GetTextLineHeight(), pad = Px(8), bw = Px(140), lw = 0, vw = 0;
        for (int i = 0; i < ngauges; i++) { lw = std::max(lw, ImGui::CalcTextSize(gauges[i].label).x); vw = std::max(vw, ImGui::CalcTextSize(gauges[i].value).x); }
        float W = lw + bw + vw + pad * 4, X = ImGui::GetIO().DisplaySize.x - W - Px(24), Y = ImGui::GetIO().DisplaySize.y * 0.32f;
        ImVec2 a(X, Y), b(X + W, Y + (lh + Px(4)) * ngauges + pad * 2 - Px(4));
        Paper(dl, a, b);
        for (int i = 0; i < ngauges; i++) {
            float y = a.y + pad + (lh + Px(4)) * i, bx = a.x + pad * 2 + lw;
            dl->AddText(ImVec2(a.x + pad, y), kInk, gauges[i].label);
            dl->AddRect(ImVec2(bx, y + Px(2)), ImVec2(bx + bw, y + lh - Px(2)), kInk, 0, 0, Px(1.2f));
            dl->AddRectFilled(ImVec2(bx + Px(2), y + Px(4)), ImVec2(bx + Px(2) + (bw - Px(4)) * gauges[i].frac, y + lh - Px(4)), IM_COL32(230, 90, 30, 255));
            dl->AddText(ImVec2(bx + bw + pad, y), kInk, gauges[i].value);
        }
    }
    if (nmarks) {                                          // scripts' world markers: a pin and a small paper tag
        ImDrawList* dl = ImGui::GetBackgroundDrawList();
        Font f(fMono ? fMono : ImGui::GetFont(), kCaps * 1.05f);
        float pad = Px(5);
        for (int i = 0; i < nmarks; i++) {
            char line[128]; snprintf(line, sizeof line, marks[i].text[0] ? "%s  %.0f m" : "%s%.0f m", marks[i].text, marks[i].dist);
            ImVec2 p(marks[i].x, marks[i].y), sz = ImGui::CalcTextSize(line);
            dl->AddCircleFilled(p, Px(4), IM_COL32(230, 90, 30, 255));
            dl->AddLine(p, ImVec2(p.x, p.y - Px(14)), kInk, Px(1.5f));
            ImVec2 a(p.x - sz.x * 0.5f - pad, p.y - Px(14) - sz.y - pad * 2), b(p.x + sz.x * 0.5f + pad, p.y - Px(14));
            Paper(dl, a, b);
            dl->AddText(ImVec2(a.x + pad, a.y + pad), kInk, line);
        }
    }
    ImGui::GetStyle() = saved;
    if (insp) inspector::Frame(site);                      // in the game's plain ImGui style
}
}  // namespace

// the light hooks (kit.cpp PatchLight): the game's ImGui for the code mods' windows, the slips and the cards; the
// sheet when kit::bring has this build (LightSheet)
bool InitLight(uint8_t* ib, const LightImGui& a, LogFn log) {
    Log = log; g_ib = ib;
    kGImGui = a.gimgui; kAllocFn = a.alloc_fn; kFreeFn = a.free_fn; kAllocUser = a.alloc_user;
    kSetNextSize = a.set_next_size; kCreateCtx = a.create_ctx;
    bool ok = Bytes(kSetNextSize, "488b05........488b09838858200000024889887c200000") && Rip(kSetNextSize, kSetNextSize + 3, kSetNextSize + 7) == kGImGui &&
              Bytes(kCreateCtx, "488b15........4889cbb9602d0000ff15........") && Rip(kCreateCtx, kCreateCtx + 3, kCreateCtx + 7) == kAllocUser &&
              Rip(kCreateCtx, kCreateCtx + 17, kCreateCtx + 21) == kAllocFn;
    if (!ok) { Log("spawner: the game's ImGui is not what it was built against: no windows of code mods"); g_ib = nullptr; return false; }
    ImGui::SetAllocatorFunctions(*(ImGuiMemAllocFunc*)(ib + kAllocFn), *(ImGuiMemFreeFunc*)(ib + kFreeFn), *(void**)(ib + kAllocUser));
    g_light = true;
    g_on = true;
    snprintf(g_keyName, sizeof g_keyName, "%s", cfg::Name(cfg::Key("mod_loader", "spawner menu")).c_str());
    return true;
}
void LightSheet(bool on) {
    g_lightSheet = on && g_light;
    if (g_lightSheet) Log("spawner: on %s (the station's catalog, read in a site)", g_keyName);
}
uint32_t GImGuiRva() { return kGImGui; }
bool On() { return g_on; }
bool ImGuiInfo(MLImGui* out) {
    if (!g_on || !out) return false;
    ImGuiContext* ctx = *(ImGuiContext**)(g_ib + kGImGui);
    if (!ctx || !ctx->WithinFrameScope || !fBold) return false;
    out->context = ctx;
    out->alloc = *(ImGuiMemAllocFunc*)(g_ib + kAllocFn);
    out->free = *(ImGuiMemFreeFunc*)(g_ib + kFreeFn);
    out->user = *(void**)(g_ib + kAllocUser);
    out->font_bold = fBold; out->font_regular = fLabel; out->font_black = fBlack; out->font_mono = fMono; out->font_mono_bold = fMonoBold;
    out->scale = g_k;
    return true;
}
uint8_t* Image() { return g_ib; }
bool LightSheetOn() { return g_lightSheet; }
const char* KeyName() { return g_keyName; }
}  // namespace kit::spawner

static int g_hudFrame = -1;                               // the ImGui frame KitHudThunk last drew in
static int ImGuiFrame() {
    ImGuiContext* ctx = *(ImGuiContext**)(kit::spawner::Image() + kit::spawner::GImGuiRva());
    return ctx ? ctx->FrameCount : -1;
}
extern "C" void KitBringFrame(std::uintptr_t site);
extern "C" void KitHudLate(std::uintptr_t site) {        // the debug overlay is off: KitHudThunk was skipped this frame
    if (!kit::spawner::Image()) return;
    int f = -1;
    __try { f = ImGuiFrame(); } __except (EXCEPTION_EXECUTE_HANDLER) { return; }
    if (f == g_hudFrame) return;
    KitSpawnerFrame(site);
}
extern "C" void KitSpawnerFrame(std::uintptr_t site) {
    if (!kit::spawner::On()) return;
    __try { g_hudFrame = ImGuiFrame(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    if (kit::spawner::LightSheetOn() || luau::Api() || cfg::ModderMode()) KitBringFrame(site);
    __try { kit::spawner::FrameImpl(site); } __except (EXCEPTION_EXECUTE_HANDLER) { g_spawnerOpen = 0; }
}
