// ============================================================================
// panel.cpp —— 新界面（对应 design/ui-a.png）
//
// 布局：左侧导航（92px） + 顶部标题栏（72px） + 内容区
// 页面：主页 / 透视 / 功能 / 设置
// 全部用 draw list 自绘（ui/ui_widgets.h），不依赖贴图和图标字体。
// ============================================================================

#include "panel.h"

#include "ui_widgets.h"
#include "fonts.h"

#include "../crs/aim.h"
#include "../crs/esp.h"
#include "../crs/instakill.h"
#include "../crs/itemdb.h"
#include "../crs/offsets.h"
#include "../crs/weapon.h"
#include "../mem/crsed_drv.h"
#include "../mem/gdrv.h"
#include "../mem/phys_mem.h"
#include "../ui_theme.h"

#include "imgui/imgui.h"

#include <cstdarg>
#include <cstdio>
#include <string>
#include <vector>

namespace ui {
namespace {

using namespace Theme;

// ---------------------------------------------------------------- 版式常量
constexpr float kRailW = 92.0f;
constexpr float kTopH  = 72.0f;
constexpr float kPad   = 22.0f;
constexpr float kGap   = 16.0f;

enum Page { kHome = 0, kEsp = 1, kFunc = 2, kAim = 3, kSettings = 4 };
int g_page = kHome;

// ---------------------------------------------------------------- 文字助手
void T(ImFont* f, ImU32 c, const char* s) {
    if (f) ImGui::PushFont(f);
    ImGui::PushStyleColor(ImGuiCol_Text, V4(c));
    ImGui::TextUnformatted(s);
    ImGui::PopStyleColor();
    if (f) ImGui::PopFont();
}

void Tf(ImFont* f, ImU32 c, const char* fmt, ...) {
    char b[512];
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf_s(b, sizeof(b), _TRUNCATE, fmt, ap);
    va_end(ap);
    T(f, c, b);
}

void Gap(float h) { ImGui::Dummy(ImVec2(0, h)); }

// 小标题（页面内的分组名）
void GroupTitle(const char* text) {
    T(fSmall, TextFaint, text);
    ImGui::Dummy(ImVec2(0, 4));
}

// ---------------------------------------------------------------- 背景
void DrawBackdrop(ImVec2 size) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(ImVec2(0, 0), size, PrimaryBg);
    // 右上冷蓝光 + 左下紫光（叠几层低透明度大圆近似径向渐变）
    for (int i = 14; i >= 1; --i) {
        dl->AddCircleFilled(ImVec2(size.x * 0.80f, -70.0f), 70.0f + i * 34.0f,
                            A(Accent, 0.0095f), 64);
    }
    for (int i = 11; i >= 1; --i) {
        dl->AddCircleFilled(ImVec2(size.x * 0.04f, size.y * 1.06f), 60.0f + i * 32.0f,
                            A(AccentDeep, 0.012f), 64);
    }
}

// ---------------------------------------------------------------- 左导航
void DrawRail(ImVec2 origin, float height) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(origin, ImVec2(origin.x + kRailW, origin.y + height), A(SecondaryBg, 0.92f));
    dl->AddLine(ImVec2(origin.x + kRailW, origin.y), ImVec2(origin.x + kRailW, origin.y + height),
                Border, 1.0f);

    // logo
    const ImVec2 lp(origin.x + (kRailW - 46.0f) * 0.5f, origin.y + 18.0f);
    dl->AddRectFilled(ImVec2(lp.x - 3, lp.y + 4), ImVec2(lp.x + 49, lp.y + 54), A(Accent, 0.18f), 16.0f);
    dl->AddRectFilled(lp, ImVec2(lp.x + 46, lp.y + 46), Accent, 15.0f);
    dl->AddRectFilledMultiColor(lp, ImVec2(lp.x + 46, lp.y + 23),
                                A(AccentHover, 0.85f), A(AccentHover, 0.85f),
                                A(Accent, 0.0f), A(Accent, 0.0f));
    TextAtCenter(fTitle, ImVec2(lp.x + 23, lp.y + 23), IM_COL32(255, 255, 255, 255), "CR");

    const char* labels[5] = { "主页", "透视", "功能", "自瞄", "设置" };
    ImGui::SetCursorScreenPos(ImVec2(origin.x + (kRailW - 66.0f) * 0.5f, origin.y + 84.0f));
    ImGui::BeginGroup();
    for (int i = 0; i < 5; ++i) {
        ImGui::PushID(i);
        if (NavItem("##nav", labels[i], i, g_page == i, 66.0f)) g_page = i;
        ImGui::PopID();
        ImGui::Dummy(ImVec2(0, 4));
    }
    ImGui::EndGroup();

    // 底部版本
    TextAtCenter(fSmall, ImVec2(origin.x + kRailW * 0.5f, origin.y + height - 34.0f),
                 TextFaint, "v1.0");
    TextAtCenter(fSmall, ImVec2(origin.x + kRailW * 0.5f, origin.y + height - 18.0f),
                 TextFaint, "已授权");
}

// ---------------------------------------------------------------- 顶部栏
void DrawTopBar(ImVec2 origin, float width) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddLine(ImVec2(origin.x, origin.y + kTopH), ImVec2(origin.x + width, origin.y + kTopH),
                Border, 1.0f);

    ImGui::SetCursorScreenPos(ImVec2(origin.x + kPad + 4.0f, origin.y + 16.0f));
    ImGui::BeginGroup();
    T(fTitle, Text, "CRSED 助手");
    T(fSmall, TextFaint, "一键开启 · 无需配置");
    ImGui::EndGroup();

    // 右侧状态胶囊
    const bool drvOk = crsd::QueryStatus().deviceOpen;
    const bool gameOk = phys::Attached();
    ImFont* f = fSmall;
    const ImVec2 p1 = PillSize("驱动", drvOk ? "正常" : "未就绪", f);
    const ImVec2 p2 = PillSize("游戏", gameOk ? "已连接" : "未连接", f);
    const float x2 = origin.x + width - kPad - p2.x;
    const float x1 = x2 - 12.0f - p1.x;
    const float py = origin.y + (kTopH - 34.0f) * 0.5f;
    Pill(ImVec2(x1, py), drvOk ? Success : Warning, "驱动", drvOk ? "正常" : "未就绪", f);
    Pill(ImVec2(x2, py), gameOk ? Success : TextFaint, "游戏", gameOk ? "已连接" : "未连接", f);
}

// ---------------------------------------------------------------- 卡片头
void CardHeader(ImVec2 p, int icon, const char* name, const char* sub, bool lit) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    // 图标底座
    const ImVec2 ip(p.x, p.y);
    dl->AddRectFilled(ip, ImVec2(ip.x + 38, ip.y + 38), lit ? A(Accent, 0.18f) : Surface, 12.0f);
    dl->AddRect(ip, ImVec2(ip.x + 38, ip.y + 38), lit ? A(Accent, 0.40f) : Border, 12.0f, 0, 1.0f);
    const ImU32 ic = lit ? AccentText : TextDim;
    const ImVec2 c(ip.x + 19, ip.y + 19);
    if (icon == 0)      IconEye(dl, c, 18.0f, ic);
    else if (icon == 1) IconScope(dl, c, 18.0f, ic);
    else                IconBars(dl, c, 18.0f, ic);

    if (fBody) ImGui::PushFont(fBody);
    TextAt(ImVec2(ip.x + 50, ip.y + 1), Text, name);
    if (fBody) ImGui::PopFont();
    if (fSmall) ImGui::PushFont(fSmall);
    TextAt(ImVec2(ip.x + 50, ip.y + 22), TextFaint, sub);
    if (fSmall) ImGui::PopFont();
}

// 一张功能卡
bool FeatureCard(const char* id, ImVec2 p0, ImVec2 p1, int icon,
                 const char* name, const char* sub, const char* desc1, const char* desc2,
                 bool on, const char* hint) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    Card(p0, p1, on);

    // 上半部分也能点（客户更大点击区）
    ImGui::SetCursorScreenPos(ImVec2(p0.x, p0.y));
    ImGui::PushID(id);
    ImGui::InvisibleButton("##card", ImVec2(p1.x - p0.x, p1.y - p0.y - 44.0f));
    bool changed = ImGui::IsItemClicked();
    ImGui::PopID();

    CardHeader(ImVec2(p0.x + 18, p0.y + 16), icon, name, sub, on);
    if (fSmall) ImGui::PushFont(fSmall);
    TextAt(ImVec2(p0.x + 18, p0.y + 68), TextDim, desc1);
    TextAt(ImVec2(p0.x + 18, p0.y + 88), TextDim, desc2);
    if (fSmall) ImGui::PopFont();

    // 底部：状态文字 + 大开关
    const float by = p1.y - 42.0f;
    if (fSmall) ImGui::PushFont(fSmall);
    TextAt(ImVec2(p0.x + 18, by + 8), on ? Success : TextFaint, on ? "已开启" : "已关闭");
    if (fSmall) ImGui::PopFont();

    if (hint && *hint) {
        if (fSmall) ImGui::PushFont(fSmall);
        const ImVec2 hs = ImGui::CalcTextSize(hint);
        TextAt(ImVec2(p1.x - 76.0f - hs.x, by + 8), TextFaint, hint);
        if (fSmall) ImGui::PopFont();
    }

    ImGui::SetCursorScreenPos(ImVec2(p1.x - 72.0f, by + 2.0f));
    ImGui::PushID(id);
    bool v = on;
    if (ToggleSwitch("##sw", &v, 54.0f, 30.0f)) changed = true;
    ImGui::PopID();
    return changed;
}

// ---------------------------------------------------------------- 主页
void PageHome(crs::Instakill& ik) {
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float cardW = (avail.x - kGap * 2.0f) / 3.0f;
    const float cardH = 158.0f;
    const ImVec2 start = ImGui::GetCursorScreenPos();

    esp::Options eo = esp::GetOptions();
    weapon::Options wo = weapon::GetOptions();
    const esp::Stats es = esp::GetStats();
    bool espChanged = false, weaponChanged = false;

    // 三张功能卡
    char hint[64];
    std::snprintf(hint, sizeof(hint), "%d 人 · %d 件", es.drawnPlayers, es.drawnItems);
    if (FeatureCard("esp", start, ImVec2(start.x + cardW, start.y + cardH), 0,
                    "透视 ESP", "人物 · 物品",
                    "看到敌人与物资的位置", "队友绿色 · 敌人红色",
                    eo.enabled, hint)) {
        eo.enabled = !eo.enabled;
        espChanged = true;
    }

    const ImVec2 p2(start.x + cardW + kGap, start.y);
    if (FeatureCard("kill", p2, ImVec2(p2.x + cardW, p2.y + cardH), 1,
                    "一击必杀", "伤害倍率",
                    "打中一枪即倒地", "倍率 ×1000",
                    ik.Running(), "")) {
        ik.Toggle();
    }

    const ImVec2 p3(start.x + (cardW + kGap) * 2.0f, start.y);
    if (FeatureCard("recoil", p3, ImVec2(p3.x + cardW, p3.y + cardH), 2,
                    "无后坐力", "后坐力 · 扩散",
                    "连射枪口不跳", "子弹不散",
                    wo.noRecoil && wo.noSpread, "")) {
        const bool on = !(wo.noRecoil || wo.noSpread);
        wo.noRecoil = on;
        wo.noSpread = on;
        weaponChanged = true;
    }

    ImGui::SetCursorScreenPos(ImVec2(start.x, start.y + cardH + kGap));

    // 下半区两栏
    const float lowerH = ImGui::GetContentRegionAvail().y;
    const float leftW = (avail.x - kGap) * 0.52f;
    const ImVec2 lp = ImGui::GetCursorScreenPos();
    const ImVec2 lp1(lp.x + leftW, lp.y + (lowerH > 240.0f ? lowerH : 240.0f));

    Card(lp, lp1, false);
    if (fBody) ImGui::PushFont(fBody);
    TextAt(ImVec2(lp.x + 20, lp.y + 16), Text, "游戏连接");
    if (fBody) ImGui::PopFont();
    if (fSmall) ImGui::PushFont(fSmall);
    TextAt(ImVec2(lp.x + 20 + 76, lp.y + 18), TextFaint, "自动检测");
    if (fSmall) ImGui::PopFont();

    {
        const float rowW = leftW - 40.0f;
        ImVec2 rp(lp.x + 20, lp.y + 54);
        char backendFriendly[64] = "未连接";
        if (phys::CurrentBackend() == phys::Backend::Crsd)          std::snprintf(backendFriendly, sizeof(backendFriendly), "自建驱动 · 推荐");
        else if (phys::CurrentBackend() == phys::Backend::Gdrv)     std::snprintf(backendFriendly, sizeof(backendFriendly), "备用通道");
        else if (phys::CurrentBackend() == phys::Backend::UserMode) std::snprintf(backendFriendly, sizeof(backendFriendly), "用户态");

        const bool stampOk = phys::Attached() && phys::ClientStamp() == crs::kStamp;
        char stampBuf[64];
        if (phys::Attached())
            std::snprintf(stampBuf, sizeof(stampBuf), "0x%08X %s", phys::ClientStamp(), stampOk ? "匹配 ✓" : "不匹配");
        else
            std::snprintf(stampBuf, sizeof(stampBuf), "—");

        char pidBuf[64];
        if (phys::Attached()) std::snprintf(pidBuf, sizeof(pidBuf), "%s", crs::kExe);
        else                  std::snprintf(pidBuf, sizeof(pidBuf), "未连接");

        char tgtBuf[64];
        std::snprintf(tgtBuf, sizeof(tgtBuf), "%d 人 · %d 件", es.drawnPlayers, es.drawnItems);

        KeyValue(rp, rowW, "游戏", "CRSED: Cuisine Royale", Text);
        rp.y += 34.0f;
        KeyValue(rp, rowW, "进程", pidBuf, Text);
        rp.y += 34.0f;
        KeyValue(rp, rowW, "连接方式", backendFriendly, phys::Attached() ? Success : TextDim);
        rp.y += 34.0f;
        KeyValue(rp, rowW, "客户端版本", stampBuf, stampOk ? Success : Warning);
        rp.y += 34.0f;
        KeyValue(rp, rowW, "当前目标", tgtBuf, Text, false);
    }

    // 右栏：快速设置
    const ImVec2 rp0(lp.x + leftW + kGap, lp.y);
    const ImVec2 rp1(lp1.x + kGap, lp1.y);
    Card(rp0, rp1, false);
    if (fBody) ImGui::PushFont(fBody);
    TextAt(ImVec2(rp0.x + 20, rp0.y + 16), Text, "快速设置");
    if (fBody) ImGui::PopFont();
    if (fSmall) ImGui::PushFont(fSmall);
    TextAt(ImVec2(rp0.x + 20 + 76, rp0.y + 18), TextFaint, "即时生效");
    if (fSmall) ImGui::PopFont();

    ImGui::SetCursorScreenPos(ImVec2(rp0.x + 20, rp0.y + 52));
    ImGui::BeginGroup();
    if (SliderRow("人物显示距离", &eo.maxPlayerDist, 20.0f, 1000.0f, "%.0f 米")) espChanged = true;
    Gap(6);
    if (SliderRow("物品显示距离", &eo.maxItemDist, 20.0f, 500.0f, "%.0f 米")) espChanged = true;
    Gap(10);
    GroupTitle("显示物品");

    struct CatDef { const char* label; uint32_t bit; };
    static const CatDef kCats[7] = {
        { "枪械", itemdb::kWeapon },  { "弹药", itemdb::kAmmo }, { "箱子", itemdb::kContainer },
        { "药品", itemdb::kMedical }, { "辅助", itemdb::kUtility }, { "buff", itemdb::kBuff },
        { "其他", itemdb::kOther },
    };
    for (int i = 0; i < 7; ++i) {
        bool on = (eo.itemCats & kCats[i].bit) != 0;
        ImGui::PushID(i);
        if (Chip(kCats[i].label, &on)) {
            if (on) eo.itemCats |= kCats[i].bit;
            else    eo.itemCats &= ~kCats[i].bit;
            espChanged = true;
        }
        ImGui::PopID();
        if (i != 6) ImGui::SameLine(0.0f, 7.0f);
    }
    ImGui::EndGroup();

    // 日志条（贴在右栏底部）
    const float logH = 88.0f;
    const ImVec2 lg0(rp0.x + 20, rp1.y - logH - 18.0f);
    const ImVec2 lg1(rp1.x - 20, rp1.y - 18.0f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(lg0, lg1, IM_COL32(0, 0, 0, 70), 12.0f);
    dl->AddRect(lg0, lg1, Border, 12.0f, 0, 1.0f);

    const auto lines = ik.LogTail(3);
    if (fSmall) ImGui::PushFont(fSmall);
    float ly = lg0.y + 10.0f;
    for (size_t i = 0; i < lines.size(); ++i) {
        TextAt(ImVec2(lg0.x + 12, ly), TextFaint, lines[i].c_str());
        ly += 20.0f;
    }
    if (fSmall) ImGui::PopFont();

    if (espChanged) esp::SetOptions(eo);
    if (weaponChanged) weapon::SetOptions(wo);
}

// ---------------------------------------------------------------- 透视页
void PageEsp(crs::Instakill& ik) {
    esp::Options o = esp::GetOptions();
    bool changed = false;

    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float colW = (avail.x - kGap) * 0.5f;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float panelH = 460.0f;

    auto panel = [&](ImVec2 p0, const char* title) {
        const ImVec2 p1(p0.x + colW, p0.y + panelH);
        Card(p0, p1, false);
        if (fBody) ImGui::PushFont(fBody);
        TextAt(ImVec2(p0.x + 20, p0.y + 16), Text, title);
        if (fBody) ImGui::PopFont();
        ImGui::SetCursorScreenPos(ImVec2(p0.x + 20, p0.y + 48));
        ImGui::BeginGroup();
        ImGui::PushItemWidth(colW - 40.0f);
    };
    auto panelEnd = [&](ImVec2 p0) {
        ImGui::EndGroup();
        ImGui::PopItemWidth();
        ImGui::SetCursorScreenPos(ImVec2(p0.x, p0.y + panelH + kGap));
    };

    // 左栏：开关
    panel(p, "人物 · 物品");
    Gap(2);
    if (ImGui::Checkbox("总开关  (F8)", &o.enabled)) changed = true;
    if (ImGui::Checkbox("显示人物", &o.players)) changed = true;
    if (ImGui::Checkbox("显示物品", &o.items)) changed = true;
    Gap(6);
    if (ImGui::Checkbox("画框", &o.showBoxes)) changed = true;
    if (ImGui::Checkbox("血条", &o.showHealth)) changed = true;
    if (ImGui::Checkbox("距离文字", &o.showDistance)) changed = true;
    if (ImGui::Checkbox("跳过尸体", &o.skipDead)) changed = true;
    if (ImGui::Checkbox("只画地面物品", &o.itemsOnGround)) changed = true;
    if (ImGui::Checkbox("隐藏未知物品", &o.hideUnknown)) changed = true;
    if (ImGui::Checkbox("只画可见目标（不穿墙）", &o.onlyVisible)) changed = true;
    if (ImGui::Checkbox("准星基准（跟武器漂移）", &o.crossFromGun)) changed = true;
    panelEnd(p);

    // 右栏：距离/队伍/自检
    const ImVec2 p2(p.x + colW + kGap, p.y);
    panel(p2, "距离 · 队伍 · 自检");
    if (SliderRow("标签最远距离", &o.labelMaxDist, 0.0f, 500.0f, "%.0f 米")) changed = true;
    Gap(4);
    GroupTitle("队伍");
    {
        bool all = (o.teamMode == 0), enemy = (o.teamMode == 1), mate = (o.teamMode == 2);
        if (Chip("全部", &all)) { o.teamMode = 0; changed = true; }
        ImGui::SameLine(0, 8);
        if (Chip("只敌人", &enemy)) { o.teamMode = 1; changed = true; }
        ImGui::SameLine(0, 8);
        if (Chip("只队友", &mate)) { o.teamMode = 2; changed = true; }
    }
    Gap(6);
    if (ImGui::Checkbox("文字底衬", &o.labelBg)) changed = true;
    if (ImGui::Checkbox("叠层自检（不读内存）", &o.preview)) changed = true;
    Gap(6);
    if (Button("导出结构（esp-struct.txt）", ImVec2(colW - 44.0f, 30.0f), false)) {
        const bool ok = esp::DumpStructure("esp-struct.txt");
        ik.Log(ok ? "结构已导出：程序同目录 esp-struct.txt" : "结构导出失败（未附加？）");
    }
    panelEnd(p);

    // 统计条
    const esp::Stats s = esp::GetStats();
    const ImVec2 sp = ImGui::GetCursorScreenPos();
    const ImVec2 sp1(sp.x + avail.x, sp.y + 92.0f);
    Card(sp, sp1, false);
    char b1[160], b2[160];
    std::snprintf(b1, sizeof(b1), "叠层 %s ｜ 人物 arch %d ｜ 物品 arch %d ｜ 列总数 %u%s",
                  s.overlayReady ? "就绪" : "未启动", s.archPlayers, s.archItems, s.maxAdo,
                  s.truncated ? "（超读窗）" : "");
    std::snprintf(b2, sizeof(b2), "已画 %d 人 / %d 件 ｜ 自己队伍 %d ｜ 建缓存 %d ms ｜ 单帧 %.1f ms ｜ 帧率 %.0f",
                  s.drawnPlayers, s.drawnItems, s.selfTeam, s.buildMs, s.frameMs, s.fps);
    if (fSmall) ImGui::PushFont(fSmall);
    TextAt(ImVec2(sp.x + 20, sp.y + 18), TextDim, b1);
    TextAt(ImVec2(sp.x + 20, sp.y + 44), TextDim, b2);
    if (fSmall) ImGui::PopFont();

    if (changed) esp::SetOptions(o);
    ImGui::Dummy(ImVec2(0, 8));
}

// ---------------------------------------------------------------- 功能页
void PageFunc(crs::Instakill& ik) {
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float colW = (avail.x - kGap) * 0.5f;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float panelH = 380.0f;

    // ---- 左：一击必杀 ----
    const ImVec2 l1(p.x + colW, p.y + panelH);
    Card(p, l1, ik.Running());
    if (fBody) ImGui::PushFont(fBody);
    TextAt(ImVec2(p.x + 20, p.y + 16), Text, "一击必杀");
    if (fBody) ImGui::PopFont();
    if (fSmall) ImGui::PushFont(fSmall);
    TextAt(ImVec2(p.x + 20, p.y + 42), TextFaint, "把敌方实体的伤害倍率写成 1000");
    if (fSmall) ImGui::PopFont();

    ImGui::SetCursorScreenPos(ImVec2(p.x + 20, p.y + 70));
    ImGui::BeginGroup();
    ImGui::PushItemWidth(colW - 40.0f);
    {
        bool on = ik.Running();
        ImVec2 swp = ImGui::GetCursorScreenPos();
        ImGui::TextUnformatted(on ? "已开启" : "已关闭");
        ImGui::SetCursorScreenPos(ImVec2(p.x + colW - 90.0f, swp.y - 6.0f));
        if (ToggleSwitch("##kill", &on, 54.0f, 30.0f)) ik.Toggle();
        ImGui::SetCursorScreenPos(ImVec2(p.x + 20, swp.y + 34.0f));
    }
    Gap(2);
    static float multBuf = 1000.0f;
    if (SliderRow("伤害倍率", &multBuf, 10.0f, 10000.0f, "×%.0f")) ik.SetMult(multBuf);
    Gap(2);
    bool bn = ik.breakNewbie.load();
    if (ImGui::Checkbox("破新手保护", &bn)) ik.breakNewbie.store(bn);
    bool it = ik.ignoreTeam.load();
    if (ImGui::Checkbox("忽略队伍", &it)) ik.ignoreTeam.store(it);
    bool sd = ik.skipDead.load();
    if (ImGui::Checkbox("跳过已死亡", &sd)) ik.skipDead.store(sd);
    Gap(6);
    if (Button("立即重扫  (F5)", ImVec2(130, 28), false)) ik.ForceScan();
    ImGui::SameLine(0, 8);
    if (Button("打印报告  (F9)", ImVec2(130, 28), false)) ik.DumpReport();
    ImGui::EndGroup();
    ImGui::PopItemWidth();

    // ---- 右：无后坐力 ----
    weapon::Options wo = weapon::GetOptions();
    bool wch = false;
    const ImVec2 r0(p.x + colW + kGap, p.y);
    const ImVec2 r1(r0.x + colW, r0.y + panelH);
    Card(r0, r1, wo.noRecoil || wo.noSpread);
    if (fBody) ImGui::PushFont(fBody);
    TextAt(ImVec2(r0.x + 20, r0.y + 16), Text, "无后坐力");
    if (fBody) ImGui::PopFont();
    if (fSmall) ImGui::PushFont(fSmall);
    TextAt(ImVec2(r0.x + 20, r0.y + 42), TextFaint, "每 400ms 补写枪械的后坐力 / 扩散字段");
    if (fSmall) ImGui::PopFont();

    ImGui::SetCursorScreenPos(ImVec2(r0.x + 20, r0.y + 70));
    ImGui::BeginGroup();
    ImGui::PushItemWidth(colW - 40.0f);
    if (ImGui::Checkbox("无后坐力  (F6)", &wo.noRecoil)) wch = true;
    if (ImGui::Checkbox("无扩散", &wo.noSpread)) wch = true;
    Gap(6);
    {
        const weapon::Stats ws = weapon::GetStats();
        char b[200];
        std::snprintf(b, sizeof(b), "状态：%s", ws.active ? "补写中" : "关闭");
        if (fSmall) ImGui::PushFont(fSmall);
        TextAt(ImGui::GetCursorScreenPos(), ws.active ? Success : TextFaint, b);
        ImGui::Dummy(ImVec2(0, 20));
        std::snprintf(b, sizeof(b), "arch %d ｜ 列 %d ｜ 轮 %d", ws.archs, ws.cols, ws.ticks);
        TextAt(ImGui::GetCursorScreenPos(), TextDim, b);
        ImGui::Dummy(ImVec2(0, 20));
        std::snprintf(b, sizeof(b), "写入 %d ｜ 被回写 %d ｜ 原值 %d", ws.written, ws.reverted, ws.recalled);
        TextAt(ImGui::GetCursorScreenPos(), TextDim, b);
        ImGui::Dummy(ImVec2(0, 20));
        if (fSmall) ImGui::PopFont();
    }
    ImGui::EndGroup();
    ImGui::PopItemWidth();

    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + panelH + kGap));

    // 目标表
    const crs::Snapshot snap = ik.Get();
    const ImVec2 tp = ImGui::GetCursorScreenPos();
    const ImVec2 tp1(tp.x + avail.x, tp.y + (avail.y - panelH - kGap));
    Card(tp, tp1, false);
    if (fBody) ImGui::PushFont(fBody);
    TextAt(ImVec2(tp.x + 20, tp.y + 16), Text, "当前目标");
    if (fBody) ImGui::PopFont();
    char hdr[128];
    std::snprintf(hdr, sizeof(hdr), "共 %d 个 · 扫描 archetype %d · 耗时 %d ms",
                  (int)snap.targets.size(), snap.archetypes, snap.msElapsed);
    if (fSmall) ImGui::PushFont(fSmall);
    TextAt(ImVec2(tp.x + 20 + 88, tp.y + 18), TextFaint, hdr);
    float ry = tp.y + 50.0f;
    const int kMax = 6;
    for (int i = 0; i < (int)snap.targets.size() && i < kMax; ++i) {
        const crs::Target& t = snap.targets[i];
        char line[160];
        std::snprintf(line, sizeof(line), "#%-3d arch %-4d row %-3d 队伍 %-2d 距离 %5.1f m",
                      i + 1, t.arch, t.row, t.team, t.dist);
        TextAt(ImVec2(tp.x + 20, ry), TextDim, line);
        ry += 22.0f;
    }
    if (snap.targets.empty()) TextAt(ImVec2(tp.x + 20, ry), TextFaint, "（没有目标：进图后再看）");
    if (fSmall) ImGui::PopFont();

    if (wch) weapon::SetOptions(wo);
    ImGui::Dummy(ImVec2(0, 8));
}

// ---------------------------------------------------------------- 设置页
void PageSettings(crs::Instakill& ik) {
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float leftW = (avail.x - kGap) * 0.56f;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float panelH = 380.0f;

    // ---- 驱动管理 ----
    const crsd::Status cs = crsd::QueryStatus();
    const ImVec2 l1(p.x + leftW, p.y + panelH);
    Card(p, l1, false);
    if (fBody) ImGui::PushFont(fBody);
    TextAt(ImVec2(p.x + 20, p.y + 16), Text, "驱动管理");
    if (fBody) ImGui::PopFont();
    if (fSmall) ImGui::PushFont(fSmall);
    TextAt(ImVec2(p.x + 20 + 76, p.y + 18), TextFaint, "crsed_rw.sys");
    if (fSmall) ImGui::PopFont();

    {
        char sb[220];
        float ry = p.y + 52.0f;
        const float rowW = leftW - 40.0f;
        ImVec2 rp(p.x + 20, ry);

        KeyValue(rp, rowW, "权限", cs.isAdmin ? "管理员" : "非管理员（装驱动需管理员）",
                 cs.isAdmin ? Text : Warning);
        rp.y += 34;
        std::snprintf(sb, sizeof(sb), "%s%s", cs.sysFound ? cs.sysName : "未找到（放 exe 同目录）", "");
        KeyValue(rp, rowW, "驱动文件", sb, cs.sysFound ? Text : Warning);
        rp.y += 34;
        std::snprintf(sb, sizeof(sb), "%s ｜ %s ｜ %s",
                      cs.serviceExists ? "已安装" : "未安装",
                      cs.serviceRunning ? "运行中" : "未运行",
                      cs.deviceOpen ? "设备已打开" : "设备打不开");
        KeyValue(rp, rowW, "服务状态", sb, cs.deviceOpen ? Success : (cs.serviceExists ? Warning : TextDim));
        rp.y += 34;
        std::snprintf(sb, sizeof(sb), "安全启动 %s ｜ 内存完整性 %s ｜ 阻止列表 %s",
                      cs.secureBootOn ? "开" : "关", cs.hvciOn ? "开" : "关",
                      cs.blocklistOn ? "开" : "关");
        KeyValue(rp, rowW, "前置条件", sb, (cs.secureBootOn || cs.hvciOn) ? Warning : TextDim);
        rp.y += 34;
        KeyValue(rp, rowW, "结论", cs.hint, cs.deviceOpen ? Success : TextDim, false);

        ImGui::SetCursorScreenPos(ImVec2(p.x + 20, p.y + panelH - 46.0f));
        if (Button("安装 / 启动", ImVec2(112, 30), true)) {
            if (crsd::Install()) ik.Log("驱动：%s", crsd::LastError());
            else                 ik.Log("驱动安装失败：%s", crsd::LastError());
        }
        ImGui::SameLine(0, 8);
        if (Button("卸载", ImVec2(84, 30), false, true)) {
            phys::Detach();
            if (crsd::Uninstall()) ik.Log("驱动：%s", crsd::LastError());
            else                   ik.Log("卸载失败：%s", crsd::LastError());
        }
        ImGui::SameLine(0, 8);
        if (Button("重启", ImVec2(84, 30), false)) {
            phys::Detach();
            if (crsd::Restart()) ik.Log("驱动已重启");
            else                 ik.Log("驱动重启失败：%s", crsd::LastError());
        }
        ImGui::SameLine(0, 8);
        if (Button("清理残留", ImVec2(100, 30), false)) {
            crsd::CleanupStale();
            ik.Log("%s", crsd::LastError());
        }
    }

    // ---- 右：反截图 + 日志 ----
    const ImVec2 r0(p.x + leftW + kGap, p.y);
    const ImVec2 r1(r0.x + (avail.x - leftW - kGap), p.y + panelH);
    Card(r0, r1, false);
    if (fBody) ImGui::PushFont(fBody);
    TextAt(ImVec2(r0.x + 20, r0.y + 16), Text, "反截图");
    if (fBody) ImGui::PopFont();

    {
        const esp::Stats es = esp::GetStats();
        char sb[220];
        const float rowW = (r1.x - r0.x) - 40.0f;
        ImVec2 rp(r0.x + 20, r0.y + 52);
        KeyValue(rp, rowW, "叠层排除捕获",
                 es.captureExcluded ? "已启用（WDA_EXCLUDEFROMCAPTURE）" : "未生效",
                 es.captureExcluded ? Success : Warning);
        rp.y += 34;
        KeyValue(rp, rowW, "控制台窗口", "已请求排除", TextDim);
        rp.y += 34;
        KeyValue(rp, rowW, "gdrv 兜底驱动", gdrv::LegacyServicePresent() ? "存在（可清）" : "无",
                 gdrv::LegacyServicePresent() ? Warning : TextDim, false);

        ImGui::SetCursorScreenPos(ImVec2(r0.x + 20, r0.y + panelH - 46.0f));
        if (Button("立即隐身 5 秒 (F10)", ImVec2(170, 30), false)) esp::PanicHide(5.0f);
        ImGui::SameLine(0, 8);
        if (Button("清理 gdrv", ImVec2(96, 30), false)) {
            if (gdrv::RemoveLegacyService()) ik.Log("已清理 gdrv 服务");
            else                             ik.Log("清理 gdrv 失败");
        }
    }

    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + panelH + kGap));

    // ---- 日志 ----
    const ImVec2 lp = ImGui::GetCursorScreenPos();
    const ImVec2 lp1(lp.x + avail.x, lp.y + (avail.y - panelH - kGap));
    Card(lp, lp1, false);
    if (fBody) ImGui::PushFont(fBody);
    TextAt(ImVec2(lp.x + 20, lp.y + 16), Text, "日志");
    if (fBody) ImGui::PopFont();

    ImGui::SetCursorScreenPos(ImVec2(lp.x + 18, lp.y + 46));
    ImGui::BeginChild("##log", ImVec2((lp1.x - lp.x) - 36, (lp1.y - lp.y) - 62), false);
    const auto lines = ik.LogTail(200);
    if (fSmall) ImGui::PushFont(fSmall);
    for (size_t i = 0; i < lines.size(); ++i) {
        ImGui::PushStyleColor(ImGuiCol_Text, V4(TextDim));
        ImGui::TextUnformatted(lines[i].c_str());
        ImGui::PopStyleColor();
    }
    if (fSmall) ImGui::PopFont();
    if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 8.0f) ImGui::SetScrollHereY(1.0f);
    ImGui::EndChild();
    ImGui::Dummy(ImVec2(0, 8));
}


// ---------------------------------------------------------------- 自瞄页
void PageAim(crs::Instakill& ik) {
    (void)ik;
    aim::Options o = aim::GetOptions();
    bool changed = false;

    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float colW = (avail.x - kGap) * 0.5f;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float panelH = 470.0f;

    auto panel = [&](ImVec2 p0, const char* title) {
        const ImVec2 p1(p0.x + colW, p0.y + panelH);
        Card(p0, p1, false);
        if (fBody) ImGui::PushFont(fBody);
        TextAt(ImVec2(p0.x + 20, p0.y + 16), Text, title);
        if (fBody) ImGui::PopFont();
        ImGui::SetCursorScreenPos(ImVec2(p0.x + 20, p0.y + 48));
        ImGui::BeginGroup();
    };
    auto panelEnd = [&](ImVec2 p0) {
        ImGui::EndGroup();
        ImGui::SetCursorScreenPos(ImVec2(p0.x, p0.y + panelH + kGap));
    };

    // ---- 左：开关与激活方式 ----
    panel(p, "激活方式");
    {
        bool on = o.enabled;
        ImVec2 sp = ImGui::GetCursorScreenPos();
        if (fSmall) ImGui::PushFont(fSmall);
        TextAt(sp, on ? Success : TextFaint, on ? "总开关：已开启" : "总开关：已关闭");
        if (fSmall) ImGui::PopFont();
        ImGui::SetCursorScreenPos(ImVec2(p.x + colW - 92.0f, sp.y - 6.0f));
        if (ToggleSwitch("##aimOn", &on, 54.0f, 30.0f)) { o.enabled = on; changed = true; }
        ImGui::SetCursorScreenPos(ImVec2(p.x + 20, sp.y + 34.0f));

        GroupTitle("模式");
        {
            bool hold = (o.mode == aim::kModeHold), tog = (o.mode == aim::kModeToggle),
                 alw = (o.mode == aim::kModeAlways);
            if (Chip("按住", &hold)) { o.mode = aim::kModeHold; changed = true; }
            ImGui::SameLine(0, 8);
            if (Chip("切换", &tog)) { o.mode = aim::kModeToggle; changed = true; }
            ImGui::SameLine(0, 8);
            if (Chip("常开", &alw)) { o.mode = aim::kModeAlways; changed = true; }
        }
        Gap(8);
        GroupTitle("激活键（按住模式）");
        {
            const char* names[5] = { "右键", "侧键1", "侧键2", "Shift", "Alt" };
            for (int i = 0; i < 5; ++i) {
                bool sel = (o.keySel == i);
                ImGui::PushID(100 + i);
                if (Chip(names[i], &sel)) { o.keySel = i; changed = true; }
                ImGui::PopID();
                if (i != 4) ImGui::SameLine(0, 7);
            }
        }
        Gap(8);
        if (ImGui::Checkbox("只在 FOV 圈内锁定", &o.requireFov)) changed = true;
        if (ImGui::Checkbox("显示 FOV 圈", &o.drawFov)) changed = true;
        if (ImGui::Checkbox("跳过队友", &o.skipTeammates)) changed = true;
        if (ImGui::Checkbox("只瞄可见目标（隔墙不瞄）", &o.onlyVisible)) changed = true;
        if (ImGui::Checkbox("视角锁定（写相机，最准）", &o.cameraWrite)) changed = true;
        if (ImGui::Checkbox("同时写武器朝向（更准）", &o.writeGun)) changed = true;
    }
    panelEnd(p);

    // ---- 右：参数 ----
    const ImVec2 p2(p.x + colW + kGap, p.y);
    panel(p2, "瞄准参数");
    {
        if (SliderRow("FOV 半径 (像素)", &o.fovPx, 20.0f, 600.0f, "%.0f px")) changed = true;
        Gap(2);
        if (SliderRow("平滑（越小越慢）", &o.smooth, 0.05f, 1.0f, "%.2f")) changed = true;
        Gap(2);
        if (SliderRow("单次最大移动", &o.maxStep, 5.0f, 200.0f, "%.0f px")) changed = true;
        Gap(2);
        if (SliderRow("最大距离", &o.maxDist, 20.0f, 1000.0f, "%.0f 米")) changed = true;
        Gap(2);
        if (SliderRow("每步最大转角（视角锁定用）", &o.camMaxDeg, 1.0f, 60.0f, "%.0f 度")) changed = true;
        Gap(6);
        GroupTitle("瞄准部位");
        {
            bool head = o.aimHead, chest = !o.aimHead;
            if (Chip("头部", &head)) { o.aimHead = true; changed = true; }
            ImGui::SameLine(0, 8);
            if (Chip("胸部", &chest)) { o.aimHead = false; changed = true; }
        }
    }
    panelEnd(p);

    // ---- 统计 ----
    const aim::Stats st = aim::GetStats();
    const ImVec2 sp = ImGui::GetCursorScreenPos();
    const ImVec2 sp1(sp.x + avail.x, sp.y + 104.0f);
    Card(sp, sp1, st.engaged);
    char b1[220], b2[220];
    std::snprintf(b1, sizeof(b1), "线程 %s ｜ 激活键 %s ｜ %s%s ｜ 候选 %d（墙后跳过 %d）｜ 目标 %.0f 米",
                  st.running ? "运行中" : "未启动",
                  st.keyDown ? "按下" : "松开",
                  st.engaged ? "锁定中" : "未锁定",
                  st.camWriting ? "·写相机" : "", st.candidates, st.hidden, st.targetDist);
    std::snprintf(b2, sizeof(b2), "偏移 %.0f, %.0f 像素 ｜ 已发送 %d 次 ｜ 分辨率 %d×%d",
                  st.offsetX, st.offsetY, st.sends, st.screenW, st.screenH);
    if (fSmall) ImGui::PushFont(fSmall);
    TextAt(ImVec2(sp.x + 20, sp.y + 16), st.engaged ? Success : TextDim, b1);
    TextAt(ImVec2(sp.x + 20, sp.y + 42), TextDim, b2);
    TextAt(ImVec2(sp.x + 20, sp.y + 68), TextFaint, st.note);
    if (fSmall) ImGui::PopFont();

    if (changed) aim::SetOptions(o);
    ImGui::Dummy(ImVec2(0, 8));
}

} // namespace

void SetPage(int page) { if (page >= 0 && page <= 4) g_page = page; }

// ---------------------------------------------------------------- 入口
void DrawPanel(crs::Instakill& ik) {
    ImGuiIO& io = ImGui::GetIO();

    ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
    ImGui::SetNextWindowSize(io.DisplaySize, ImGuiCond_Always);
    const ImGuiWindowFlags wf =
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoBringToFrontOnFocus |
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, V4(PrimaryBg));
    ImGui::Begin("##root", nullptr, wf);
    ImGui::PopStyleColor();

    const ImVec2 size = io.DisplaySize;
    DrawBackdrop(size);
    DrawRail(ImVec2(0, 0), size.y);
    DrawTopBar(ImVec2(kRailW, 0), size.x - kRailW);

    // 内容区
    ImGui::SetCursorScreenPos(ImVec2(kRailW + kPad, kTopH + kPad));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::BeginChild("##content", ImVec2(size.x - kRailW - kPad * 2.0f, size.y - kTopH - kPad * 1.2f), false);

    switch (g_page) {
    case kHome:     PageHome(ik); break;
    case kEsp:      PageEsp(ik); break;
    case kFunc:     PageFunc(ik); break;
    case kAim:      PageAim(ik); break;
    default:        PageSettings(ik); break;
    }

    ImGui::EndChild();
    ImGui::PopStyleVar();

    ImGui::End();
    ImGui::PopStyleVar();
}

} // namespace ui
