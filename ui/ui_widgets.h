// ============================================================================
// ui_widgets.h —— 整套自绘控件（只依赖 ImGui 的 draw list，不需要贴图/图标字体）
//
// 设计对应 design/ui-a.html：
//   卡片（圆角 + 边框 + 开启时外发光）、大开关、状态胶囊、距离滑条、
//   分类 chip、左侧导航项、键值行、几何图标
// ============================================================================
#pragma once

#include "imgui/imgui.h"
#include "ui_theme.h"

#include <cmath>
#include <cstdio>

namespace ui {

// ---------------------------------------------------------------- 基础
inline ImU32 A(ImU32 c, float alpha) {
    const ImU32 a = (ImU32)((c >> IM_COL32_A_SHIFT) & 0xFF);
    const ImU32 na = (ImU32)(a * (alpha < 0.f ? 0.f : (alpha > 1.f ? 1.f : alpha)));
    return (c & ~IM_COL32_A_MASK) | (na << IM_COL32_A_SHIFT);
}

inline ImU32 Lerp(ImU32 a, ImU32 b, float t) {
    if (t < 0.f) t = 0.f;
    if (t > 1.f) t = 1.f;
    const float ar = (float)((a >> IM_COL32_R_SHIFT) & 0xFF);
    const float ag = (float)((a >> IM_COL32_G_SHIFT) & 0xFF);
    const float ab = (float)((a >> IM_COL32_B_SHIFT) & 0xFF);
    const float aa = (float)((a >> IM_COL32_A_SHIFT) & 0xFF);
    const float br = (float)((b >> IM_COL32_R_SHIFT) & 0xFF);
    const float bg = (float)((b >> IM_COL32_G_SHIFT) & 0xFF);
    const float bb = (float)((b >> IM_COL32_B_SHIFT) & 0xFF);
    const float ba = (float)((b >> IM_COL32_A_SHIFT) & 0xFF);
    auto mix = [&](float x, float y) { return (ImU32)(x + (y - x) * t + 0.5f); };
    return IM_COL32(mix(ar, br), mix(ag, bg), mix(ab, bb), mix(aa, ba));
}

inline ImVec2 Add(ImVec2 a, ImVec2 b) { return ImVec2(a.x + b.x, a.y + b.y); }
inline ImVec2 Sub(ImVec2 a, ImVec2 b) { return ImVec2(a.x - b.x, a.y - b.y); }
inline ImVec2 Mul(ImVec2 a, float k) { return ImVec2(a.x * k, a.y * k); }

// 文字（带字体/颜色，位置由 cursor 决定；不改 cursor）
inline void TextAt(ImVec2 pos, ImU32 col, const char* text) {
    // 注意：AddText(pos, col, text) 用的是 ImDrawListSharedData 里的"默认字体大小"，
    // 不是 PushFont 之后的大小 —— 会导致"量出来 13px、画出来 15px"的文字压到别的控件上。
    // 所以这里必须显式把当前字体和字号传进去。
    ImFont* f = ImGui::GetFont();
    ImGui::GetWindowDrawList()->AddText(f, f ? f->FontSize : ImGui::GetFontSize(), pos, col, text);
}
inline void TextAt(ImFont* font, ImVec2 pos, ImU32 col, const char* text) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (!font) font = ImGui::GetFont();
    dl->AddText(font, font ? font->FontSize : ImGui::GetFontSize(), pos, col, text);
}
inline void TextAtCenter(ImFont* font, ImVec2 center, ImU32 col, const char* text) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (!font) font = ImGui::GetFont();
    const float fs = font ? font->FontSize : ImGui::GetFontSize();
    const ImVec2 sz = font ? font->CalcTextSizeA(fs, FLT_MAX, 0.f, text) : ImGui::CalcTextSize(text);
    dl->AddText(font, fs, ImVec2(center.x - sz.x * 0.5f, center.y - sz.y * 0.5f), col, text);
}

// ---------------------------------------------------------------- 卡片
// 圆角卡片：本体 + 顶部高光 + 1px 边框；lit 时加外发光和强调边框
inline void Card(ImVec2 p0, ImVec2 p1, bool lit, float radius = 18.0f) {
    ImDrawList* dl = ImGui::GetWindowDrawList();

    if (lit) {
        for (int i = 4; i >= 1; --i) {
            const float k = (float)i;
            dl->AddRect(ImVec2(p0.x - k * 2, p0.y - k * 2), ImVec2(p1.x + k * 2, p1.y + k * 2),
                        A(Theme::Accent, 0.05f), radius + k * 2, 0, 1.5f);
        }
    }

    dl->AddRectFilled(p0, p1, Theme::CardBg, radius);
    // 顶部一层很淡的高光，模拟垂直渐变
    const float hi = (p1.y - p0.y) * 0.42f;
    dl->AddRectFilledMultiColor(ImVec2(p0.x + 1, p0.y + 1), ImVec2(p1.x - 1, p0.y + hi),
                                A(Theme::CardTop, 1.0f), A(Theme::CardTop, 1.0f),
                                A(Theme::CardTop, 0.0f), A(Theme::CardTop, 0.0f));
    dl->AddRect(p0, p1, lit ? A(Theme::Accent, 0.55f) : Theme::Border, radius, 0, 1.0f);
}

// ---------------------------------------------------------------- 大开关
inline bool ToggleSwitch(const char* id, bool* v, float w = 54.0f, float h = 30.0f) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton(id, ImVec2(w, h));
    bool changed = false;
    if (ImGui::IsItemClicked()) { *v = !*v; changed = true; }

    const bool hovered = ImGui::IsItemHovered();
    const ImU32 trackOff = Theme::SwitchOff;
    const ImU32 trackOn  = Theme::Accent;
    const ImU32 track = *v ? Lerp(trackOn, Theme::AccentHover, hovered ? 0.35f : 0.0f) : trackOff;

    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), track, h * 0.5f);
    if (*v) {
        // 开：整条轨道再叠一层更亮的渐变感（左亮右淡）
        dl->AddRectFilledMultiColor(ImVec2(p.x, p.y), ImVec2(p.x + w * 0.62f, p.y + h),
                                    A(Theme::AccentHover, 0.85f), A(Theme::AccentHover, 0.0f),
                                    A(Theme::AccentHover, 0.0f), A(Theme::AccentHover, 0.85f));
        dl->AddRect(p, ImVec2(p.x + w, p.y + h), A(Theme::AccentHover, 0.5f), h * 0.5f, 0, 1.0f);
    }

    const float r = h * 0.5f - 3.0f;
    const float cx = *v ? (p.x + w - 3.0f - r) : (p.x + 3.0f + r);
    dl->AddCircleFilled(ImVec2(cx, p.y + h * 0.5f), r, *v ? IM_COL32(255,255,255,255)
                                                          : IM_COL32(130,138,156,255), 24);
    return changed;
}

// ---------------------------------------------------------------- 状态胶囊
inline ImVec2 PillSize(const char* label, const char* value, ImFont* f) {
    const float fs = f ? f->FontSize : ImGui::GetFontSize();
    const float tw = (f ? f->CalcTextSizeA(fs, FLT_MAX, 0, label).x : ImGui::CalcTextSize(label).x) +
                     (f ? f->CalcTextSizeA(fs, FLT_MAX, 0, value).x : ImGui::CalcTextSize(value).x);
    return ImVec2(tw + 46.0f, 34.0f);
}

inline void Pill(ImVec2 p, ImU32 dotColor, const char* label, const char* value, ImFont* f) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 sz = PillSize(label, value, f);
    dl->AddRectFilled(p, ImVec2(p.x + sz.x, p.y + sz.y), Theme::Surface, sz.y * 0.5f);
    dl->AddRect(p, ImVec2(p.x + sz.x, p.y + sz.y), Theme::Border, sz.y * 0.5f, 0, 1.0f);

    const ImVec2 c(p.x + 15.0f, p.y + sz.y * 0.5f);
    dl->AddCircleFilled(c, 7.0f, A(dotColor, 0.18f), 20);
    dl->AddCircleFilled(c, 3.5f, dotColor, 16);

    const float fs = f ? f->FontSize : ImGui::GetFontSize();
    ImVec2 tp(p.x + 26.0f, p.y + (sz.y - fs) * 0.5f);
    dl->AddText(f, fs, tp, Theme::TextDim, label);
    tp.x += (f ? f->CalcTextSizeA(fs, FLT_MAX, 0, label).x : ImGui::CalcTextSize(label).x) + 6.0f;
    dl->AddText(f, fs, tp, Theme::Text, value);
}

// ---------------------------------------------------------------- 距离滑条
inline bool SliderRow(const char* label, float* v, float lo, float hi, const char* fmt) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float width = ImGui::GetContentRegionAvail().x;
    const float fs = ImGui::GetFontSize();

    char val[64];
    std::snprintf(val, sizeof(val), fmt, *v);

    const ImVec2 p = ImGui::GetCursorScreenPos();
    TextAt(p, Theme::TextDim, label);
    const float vw = ImGui::CalcTextSize(val).x;
    TextAt(ImVec2(p.x + width - vw, p.y), Theme::Text, val);

    ImGui::Dummy(ImVec2(width, fs + 6.0f));

    const ImVec2 tp = ImGui::GetCursorScreenPos();
    const float th = 6.0f;
    const float knob = 14.0f;
    ImGui::InvisibleButton(label, ImVec2(width, knob + 6.0f));
    bool changed = false;
    if (ImGui::IsItemActive()) {
        const float mx = ImGui::GetIO().MousePos.x - tp.x;
        float t = mx / (width > 1.0f ? width : 1.0f);
        t = t < 0.f ? 0.f : (t > 1.f ? 1.f : t);
        *v = lo + (hi - lo) * t;
        changed = true;
    }
    float t = (*v - lo) / (hi - lo > 0.0001f ? (hi - lo) : 1.0f);
    t = t < 0.f ? 0.f : (t > 1.f ? 1.f : t);

    const float cy = tp.y + (knob + 6.0f) * 0.5f;
    const ImVec2 t0(tp.x, cy - th * 0.5f), t1(tp.x + width, cy + th * 0.5f);
    dl->AddRectFilled(t0, t1, Theme::TrackBg, th * 0.5f);
    dl->AddRectFilled(t0, ImVec2(tp.x + width * t, t1.y), Theme::Accent, th * 0.5f);
    dl->AddCircleFilled(ImVec2(tp.x + width * t, cy), knob * 0.5f, IM_COL32(255,255,255,255), 24);
    return changed;
}

// ---------------------------------------------------------------- 分类 chip
inline bool Chip(const char* label, bool* on) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 ts = ImGui::CalcTextSize(label);
    const ImVec2 sz(ts.x + 22.0f, 26.0f);
    const ImVec2 p = ImGui::GetCursorScreenPos();

    ImGui::InvisibleButton(label, sz);
    bool changed = false;
    if (ImGui::IsItemClicked()) { *on = !*on; changed = true; }
    const bool hovered = ImGui::IsItemHovered();

    const ImU32 bg = *on ? A(Theme::Accent, hovered ? 0.26f : 0.17f)
                         : (hovered ? Theme::SurfaceHi : Theme::Surface);
    dl->AddRectFilled(p, ImVec2(p.x + sz.x, p.y + sz.y), bg, sz.y * 0.5f);
    dl->AddRect(p, ImVec2(p.x + sz.x, p.y + sz.y),
                *on ? A(Theme::Accent, 0.55f) : Theme::Border, sz.y * 0.5f, 0, 1.0f);
    TextAtCenter(nullptr, ImVec2(p.x + sz.x * 0.5f, p.y + sz.y * 0.5f),
                 *on ? Theme::AccentText : Theme::TextDim, label);
    return changed;
}

// ---------------------------------------------------------------- 按钮
inline bool Button(const char* label, ImVec2 size, bool primary, bool danger = false) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton(label, size);
    const bool clicked = ImGui::IsItemClicked();
    const bool hovered = ImGui::IsItemHovered();

    ImU32 bg, border, fg;
    if (primary) {
        bg = hovered ? Theme::AccentHover : Theme::Accent;
        border = A(bg, 0.9f);
        fg = IM_COL32(12, 14, 20, 255);
    } else if (danger) {
        bg = hovered ? A(Theme::Danger, 0.30f) : A(Theme::Danger, 0.16f);
        border = A(Theme::Danger, 0.55f);
        fg = Theme::Danger;
    } else {
        bg = hovered ? Theme::SurfaceHi : Theme::Surface;
        border = Theme::Border;
        fg = Theme::Text;
    }
    dl->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y), bg, 10.0f);
    dl->AddRect(p, ImVec2(p.x + size.x, p.y + size.y), border, 10.0f, 0, 1.0f);
    TextAtCenter(nullptr, ImVec2(p.x + size.x * 0.5f, p.y + size.y * 0.5f), fg, label);
    return clicked;
}

// ---------------------------------------------------------------- 键值行
inline void KeyValue(ImVec2 p, float width, const char* k, const char* v, ImU32 vcol, bool dashed = true) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float fs = ImGui::GetFontSize();
    TextAt(p, Theme::TextFaint, k);
    const float vw = ImGui::CalcTextSize(v).x;
    TextAt(ImVec2(p.x + width - vw, p.y), vcol, v);
    if (dashed) {
        const float y = p.y + fs + 8.0f;
        const ImU32 c = A(Theme::Border, 0.6f);
        for (float x = p.x; x < p.x + width; x += 7.0f) {
            dl->AddLine(ImVec2(x, y), ImVec2(x + 3.0f > p.x + width ? p.x + width : x + 3.0f, y), c, 1.0f);
        }
    }
}

// ---------------------------------------------------------------- 图标（几何）
inline void IconEye(ImDrawList* dl, ImVec2 c, float s, ImU32 col) {
    dl->AddCircle(c, s * 0.52f, col, 24, 1.8f);
    dl->AddCircleFilled(c, s * 0.22f, col, 16);
}
inline void IconScope(ImDrawList* dl, ImVec2 c, float s, ImU32 col) {
    dl->AddCircle(c, s * 0.46f, col, 24, 1.8f);
    dl->AddLine(ImVec2(c.x - s * 0.66f, c.y), ImVec2(c.x + s * 0.66f, c.y), col, 1.6f);
    dl->AddLine(ImVec2(c.x, c.y - s * 0.66f), ImVec2(c.x, c.y + s * 0.66f), col, 1.6f);
}
inline void IconBars(ImDrawList* dl, ImVec2 c, float s, ImU32 col) {
    for (int i = -1; i <= 1; ++i) {
        dl->AddLine(ImVec2(c.x - s * 0.55f, c.y + i * s * 0.36f),
                    ImVec2(c.x + s * 0.55f, c.y + i * s * 0.36f), col, 1.8f);
    }
}
inline void IconGear(ImDrawList* dl, ImVec2 c, float s, ImU32 col) {
    dl->AddCircle(c, s * 0.36f, col, 24, 1.8f);
    dl->AddCircle(c, s * 0.12f, col, 12, 1.6f);
    for (int i = 0; i < 6; ++i) {
        const float a = (float)i * 3.14159265f / 3.0f;
        dl->AddLine(ImVec2(c.x + cosf(a) * s * 0.46f, c.y + sinf(a) * s * 0.46f),
                    ImVec2(c.x + cosf(a) * s * 0.62f, c.y + sinf(a) * s * 0.62f), col, 1.8f);
    }
}
inline void IconHome(ImDrawList* dl, ImVec2 c, float s, ImU32 col) {
    dl->AddTriangleFilled(ImVec2(c.x, c.y - s * 0.62f),
                          ImVec2(c.x - s * 0.62f, c.y + s * 0.02f),
                          ImVec2(c.x + s * 0.62f, c.y + s * 0.02f), col);
    dl->AddRectFilled(ImVec2(c.x - s * 0.38f, c.y + s * 0.02f),
                      ImVec2(c.x + s * 0.38f, c.y + s * 0.58f), col, 2.0f);
}

// ---------------------------------------------------------------- 导航项
inline bool NavItem(const char* id, const char* label, int icon, bool active, float width) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const ImVec2 sz(width, 62.0f);
    ImGui::InvisibleButton(id, sz);
    const bool clicked = ImGui::IsItemClicked();
    const bool hovered = ImGui::IsItemHovered();

    if (active || hovered) {
        dl->AddRectFilled(p, ImVec2(p.x + sz.x, p.y + sz.y),
                          active ? A(Theme::Accent, 0.14f) : Theme::Surface, 12.0f);
    }
    const ImU32 fg = active ? Theme::AccentText : (hovered ? Theme::Text : Theme::TextFaint);
    const ImVec2 c(p.x + sz.x * 0.5f, p.y + 22.0f);
    switch (icon) {
    case 0: IconHome(dl, c, 18.0f, fg); break;
    case 1: IconEye(dl, c, 18.0f, fg); break;
    case 2: IconBars(dl, c, 18.0f, fg); break;
    default: IconGear(dl, c, 18.0f, fg); break;
    }
    TextAtCenter(nullptr, ImVec2(c.x, p.y + 46.0f), fg, label);
    return clicked;
}

// ---------------------------------------------------------------- 小圆点
inline void Dot(ImDrawList* dl, ImVec2 c, float r, ImU32 col) {
    dl->AddCircleFilled(c, r * 2.2f, A(col, 0.16f), 20);
    dl->AddCircleFilled(c, r, col, 16);
}

} // namespace ui
