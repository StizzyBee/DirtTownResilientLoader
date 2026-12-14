// The Dirt Town Mod Loader's paper look (the spawner sheet, the HUD's slips) for a code mod's own windows, drawn
// with the game's Dear ImGui in the ML_FRAME event. Header only; build the mod with the same Dear ImGui (1.92.9
// docking) and sdk/imconfig_game.h as IMGUI_USER_CONFIG (dev/mods/build_mod.bat <mod> imgui does both).
//
//     static void OnFrame(uintptr_t site) {
//         MLImGui g;
//         if (!ml->ImGui(&g)) return;
//         paper::Begin(g);                       // the game's context, its fonts and the paper's scale
//         ... ImGui::Begin(...); paper::Sheet(); paper::Title("MY MOD"); paper::Button(...) ...; ImGui::End();
//     }
//
// The loader puts its paper style on the context around ML_FRAME (rounding 0, ink text, no window background), so
// windows drawn here look like its own; paper::Sheet draws the clipboard sheet behind the current window.
#pragma once
#include "modloader.h"
#include "imgui.h"
#include "imgui_internal.h"
#include <cmath>
#include <cstdio>
#include <cstring>

namespace paper {
inline ImFont *fBlack = nullptr, *fBold = nullptr, *fLabel = nullptr, *fMono = nullptr, *fMonoBold = nullptr;
inline float g_k = 1.0f;                                  // the paper's scale (1 at 1080 lines)

constexpr float kTitle = 27.0f, kSection = 17.5f, kLabel = 17.0f, kCaps = 13.5f, kSmall = 13.0f, kMono = 15.5f;
constexpr ImU32 kInk = IM_COL32(42, 35, 22, 255), kRed = IM_COL32(178, 59, 40, 255), kMuted = IM_COL32(112, 98, 62, 255);
constexpr ImU32 kPaperTop = IM_COL32(240, 224, 166, 255), kPaperBot = IM_COL32(222, 202, 130, 255);
constexpr ImU32 kPaper = IM_COL32(236, 220, 160, 255), kRule = IM_COL32(170, 150, 96, 255);

// once per frame, before any drawing: the game's context (and its allocator, the first time), fonts, scale
inline void Begin(const MLImGui& g) {
    static bool alloc = false;
    if (!alloc) { ImGui::SetAllocatorFunctions((ImGuiMemAllocFunc)g.alloc, (ImGuiMemFreeFunc)g.free, g.user); alloc = true; }
    ImGui::SetCurrentContext((ImGuiContext*)g.context);
    fBold = (ImFont*)g.font_bold; fLabel = (ImFont*)g.font_regular; fBlack = (ImFont*)g.font_black;
    fMono = (ImFont*)g.font_mono; fMonoBold = (ImFont*)g.font_mono_bold;
    g_k = g.scale > 0 ? g.scale : 1.0f;
}

inline float S() { return g_k; }
inline ImU32 Col(ImU32 c, float a = 1.0f) { ImVec4 v = ImGui::ColorConvertU32ToFloat4(c); v.w *= a; return ImGui::ColorConvertFloat4ToU32(v); }
inline float Px(float v) { float r = std::floor(v * S() + 0.5f); return r < 1.0f ? 1.0f : r; }
inline float RowH() { return std::floor(30.0f * S()); }

struct Font {                                             // a face at a size on our scale, whatever the game's scale is
    Font(ImFont* f, float size) {
        const ImGuiStyle& st = ImGui::GetStyle();
        float g = st.FontScaleMain * st.FontScaleDpi; if (g < 0.05f) g = 1.0f;
        ImGui::PushFont(f, size * S() / g);
    }
    ~Font() { ImGui::PopFont(); }
};

inline void Upper(const char* t, char* out, size_t n) {
    const char* end = ImGui::FindRenderedTextEnd(t);
    size_t len = size_t(end - t); if (len >= n) len = n - 1;
    for (size_t i = 0; i < len; i++) out[i] = t[i] >= 'a' && t[i] <= 'z' ? char(t[i] - 32) : t[i];
    out[len] = 0;
}
inline void Frame(ImDrawList* dl, ImVec2 a, ImVec2 b, float t, ImU32 c) {
    float h = t * 0.5f; dl->AddRect(ImVec2(a.x + h, a.y + h), ImVec2(b.x - h, b.y - h), c, 0, 0, t);
}
inline void Paper(ImDrawList* dl, ImVec2 a, ImVec2 b) {
    for (int i = 3; i >= 1; --i)
        dl->AddRectFilled(ImVec2(a.x - i + 3, a.y - i + 5), ImVec2(b.x + i + 3, b.y + i + 5), IM_COL32(0, 0, 0, 20), 3.0f);
    dl->AddRectFilledMultiColor(a, b, kPaperTop, kPaperTop, kPaperBot, kPaperBot);
    float step = 21.0f * S();
    for (float x = a.x + step; x < b.x - 2; x += step)
        dl->AddLine(ImVec2(std::floor(x) + 0.5f, a.y), ImVec2(std::floor(x) + 0.5f, b.y), IM_COL32(120, 96, 30, 13));
}
inline void Leader(ImDrawList* dl, float x0, float x1, float y, float alpha = 0.55f) {
    float step = 5.0f * S(), d = Px(1.4f);
    if (x1 - x0 < step * 3) return;
    ImU32 c = Col(kInk, alpha);
    y = std::floor(y);
    for (float x = std::ceil(x0 / step) * step; x + d <= x1; x += step)
        dl->AddRectFilled(ImVec2(std::floor(x), y), ImVec2(std::floor(x) + d, y + d), c);
}
inline void Clip(ImDrawList* dl, float cx, float top, float w) {      // the clipboard's metal clip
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
// the clipboard sheet behind the current window (call right after ImGui::Begin)
inline void Sheet() {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 wp = ImGui::GetWindowPos(), ws = ImGui::GetWindowSize();
    dl->PushClipRectFullScreen();
    Paper(dl, wp, ImVec2(wp.x + ws.x, wp.y + ws.y));
    Clip(dl, wp.x + ws.x * 0.5f, wp.y, ws.x * 0.24f);
    dl->PopClipRect();
}
// the sheet's title in heavy capitals with an inked rule under it; a red X at the top right (true when clicked)
inline bool Title(const char* title, const char* closeTip = nullptr) {
    const float k = S();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 wp = ImGui::GetWindowPos(), ws = ImGui::GetWindowSize();
    ImGui::Dummy(ImVec2(0, 4 * k));
    { Font f(fBlack, kTitle); ImGui::TextUnformatted(title); }
    bool closed = false;
    {
        ImVec2 back = ImGui::GetCursorScreenPos();
        float c = 22 * k;
        ImVec2 a(wp.x + ws.x - ImGui::GetStyle().WindowPadding.x - c, wp.y + ImGui::GetStyle().WindowPadding.y + 8 * k);
        ImGui::SetCursorScreenPos(a);
        closed = ImGui::InvisibleButton("##close", ImVec2(c, c));
        bool hov = ImGui::IsItemHovered();
        if (hov && closeTip) { Font f(fLabel, kSmall); ImGui::SetTooltip("%s", closeTip); }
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
    return closed;
}
// a thin rule across the sheet
inline void Rule() {
    const float k = S();
    ImVec2 p = ImGui::GetCursorScreenPos(); float full = ImGui::GetContentRegionAvail().x;
    ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(p.x, p.y + 2 * k), ImVec2(p.x + full, p.y + 2 * k + (k < 1.25f ? 1.0f : 2.0f)), kRule);
    ImGui::Dummy(ImVec2(full, 6 * k));
}
inline bool Button(const char* text, ImVec2 size, bool selected, float fontSize = kCaps, float height = 0) {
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
inline float ButtonW(const char* text, float fontSize = kCaps) {
    char up[96]; Upper(text, up, sizeof up);
    Font f(fBold, fontSize); return std::floor(ImGui::CalcTextSize(up).x + 26 * S());
}
inline void Dim(const char* t, ImU32 c = kMuted) {
    Font f(fLabel, kSmall);
    ImGui::PushStyleColor(ImGuiCol_Text, c); ImGui::TextUnformatted(t); ImGui::PopStyleColor();
}
// small muted text wrapped to the sheet's width
inline void Note(const char* t) {
    Font f(fLabel, kSmall);
    ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
    ImGui::PushTextWrapPos(0);
    ImGui::TextUnformatted(t);
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
}
inline void Sub(const char* title) {                     // small caps heading with faint dots
    ImGui::Dummy(ImVec2(0, 3 * S()));
    ImVec2 p = ImGui::GetCursorScreenPos(); float full = ImGui::GetContentRegionAvail().x;
    char up[64]; Upper(title, up, sizeof up);
    Font f(fLabel, kSmall); ImVec2 ts = ImGui::CalcTextSize(up);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddText(p, kMuted, up);
    Leader(dl, p.x + ts.x + 10 * S(), p.x + full, p.y + ts.y * 0.58f, 0.32f);
    ImGui::Dummy(ImVec2(full, ts.y + 2 * S()));
}
// a value on an inked bar: label, the bar, the value in typewriter
inline void Gauge(const char* label, float frac, const char* val, ImU32 fill, float valueW = 84) {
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
// a slider drawn on the paper: the label with dots to its value, then a pencil rule with an inked knob
inline bool Slider(const char* id, const char* label, float* v, float lo, float hi, const char* fmt) {
    ImGuiWindow* w = ImGui::GetCurrentWindow();
    if (w->SkipItems) return false;
    const float k = S();
    ImDrawList* dl = w->DrawList;
    ImVec2 p = ImGui::GetCursorScreenPos(); float full = ImGui::GetContentRegionAvail().x;
    float lineH = std::floor(21 * k), trackH = std::floor(18 * k);
    char val[32]; snprintf(val, sizeof val, fmt, *v);
    float vw;
    { Font f(fMonoBold, kMono * 0.95f); ImVec2 ts = ImGui::CalcTextSize(val); vw = ts.x; dl->AddText(ImVec2(p.x + full - ts.x, p.y + std::floor((lineH - ts.y) * 0.5f)), kInk, val); }
    {
        Font f(fLabel, kLabel * 0.95f); ImVec2 ts = ImGui::CalcTextSize(label);
        dl->AddText(ImVec2(p.x, p.y + std::floor((lineH - ts.y) * 0.5f)), kInk, label);
        Leader(dl, p.x + ts.x + 8 * k, p.x + full - vw - 8 * k, p.y + lineH * 0.66f, 0.4f);
    }
    float kn = std::floor(7 * k), x0 = p.x + kn, x1 = p.x + full - kn, ty = std::floor(p.y + lineH + trackH * 0.5f);
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + lineH));
    ImGui::InvisibleButton(id, ImVec2(full, trackH));
    bool act = ImGui::IsItemActive(), hov = ImGui::IsItemHovered(), changed = false;
    if (act && x1 > x0) {
        float t = (ImGui::GetIO().MousePos.x - x0) / (x1 - x0); t = t < 0 ? 0 : t > 1 ? 1 : t;
        float nv = lo + t * (hi - lo);
        if (nv != *v) { *v = nv; changed = true; }
    }
    float t = hi > lo ? (*v - lo) / (hi - lo) : 0; t = t < 0 ? 0 : t > 1 ? 1 : t;
    dl->AddRectFilled(ImVec2(x0, ty - Px(0.8f)), ImVec2(x1, ty + Px(0.8f)), Col(kInk, 0.35f));
    for (int i = 0; i <= 4; i++) {
        float x = std::floor(x0 + (x1 - x0) * i / 4);
        dl->AddRectFilled(ImVec2(x, ty - std::floor(4 * k)), ImVec2(x + Px(1.2f), ty + std::floor(4 * k)), Col(kInk, 0.4f));
    }
    float kx = std::floor(x0 + (x1 - x0) * t);
    dl->AddRectFilled(ImVec2(x0, ty - Px(1.5f)), ImVec2(kx, ty + Px(1.5f)), kInk);
    ImVec2 a(kx - kn, ty - std::floor(7 * k)), b(kx + kn, ty + std::floor(7 * k));
    if (act || hov) dl->AddRectFilled(a, b, kInk);
    else { dl->AddRectFilled(a, b, kPaper); Frame(dl, a, b, Px(2.0f), kInk); }
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + lineH + trackH));
    ImGui::Dummy(ImVec2(full, std::floor(3 * k)));
    return changed;
}
// a row of buttons sharing the width; returns the one clicked (-1 none)
template <int N> int ButtonRow(const char* const (&labels)[N], int selected, int idBase, float fontSize = kCaps * 0.88f, const bool* sel = nullptr) {
    const float k = S(), gap = 5 * k, full = ImGui::GetContentRegionAvail().x, bw = std::floor((full - gap * (N - 1)) / N);
    int hit = -1;
    for (int i = 0; i < N; i++) {
        if (i) ImGui::SameLine(0, gap);
        ImGui::PushID(idBase + i);
        bool on = sel ? sel[i] : selected == i;
        if (Button(labels[i], ImVec2(i == N - 1 ? full - (bw + gap) * (N - 1) : bw, 0), on, fontSize, std::floor(26 * k))) hit = i;
        ImGui::PopID();
    }
    return hit;
}
// keeps a window of size sz on the screen below the clip's room at the top; returns the position it got
inline ImVec2 KeepOnScreen(float clipRoom = 26.0f) {
    ImVec2 disp = ImGui::GetIO().DisplaySize, pos = ImGui::GetWindowPos(), sz = ImGui::GetWindowSize();
    float room = clipRoom * S();
    ImVec2 fix(pos.x < 0 ? 0 : pos.x + sz.x > disp.x ? disp.x - sz.x : pos.x, pos.y < room ? room : pos.y + sz.y > disp.y ? disp.y - sz.y : pos.y);
    if (fix.x != pos.x || fix.y != pos.y) ImGui::SetWindowPos(fix);
    return fix;
}
}  // namespace paper
