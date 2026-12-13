#include "panel.h"

#include "../crs/instakill.h"
#include "../crs/offsets.h"
#include "../crs/esp.h"
#include "../crs/itemdb.h"
#include "../crs/weapon.h"
#include "../mem/crsed_drv.h"
#include "../mem/gdrv.h"
#include "../mem/phys_mem.h"
#include "../ui_theme.h"

#include "imgui/imgui.h"

#include <cstdio>
#include <string>

namespace ui {
namespace {

using namespace Theme;

void SectionTitle(const char* text) {
    ImGui::Dummy(ImVec2(0, 4));
    ImGui::PushStyleColor(ImGuiCol_Text, V4(Theme::TextDim));
    ImGui::TextUnformatted(text);
    ImGui::PopStyleColor();
    ImGui::PushStyleColor(ImGuiCol_Separator, V4(Theme::Separator));
    ImGui::Separator();
    ImGui::PopStyleColor();
}

void Row(const char* key, const std::string& value, ImU32 color) {
    ImGui::PushStyleColor(ImGuiCol_Text, V4(Theme::TextFaint));
    ImGui::TextUnformatted(key);
    ImGui::PopStyleColor();
    ImGui::SameLine(112.0f);
    ImGui::PushStyleColor(ImGuiCol_Text, V4(color));
    ImGui::TextUnformatted(value.c_str());
    ImGui::PopStyleColor();
}

std::string Hex(uint64_t v) {
    char b[32];
    std::snprintf(b, sizeof(b), "0x%llX", (unsigned long long)v);
    return std::string(b);
}

} // namespace

// ----------------------------------------------------------------------------
void DrawPanel(crs::Instakill& ik) {
    ImGuiIO& io = ImGui::GetIO();

    ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
    ImGui::SetNextWindowSize(io.DisplaySize, ImGuiCond_Always);
    const ImGuiWindowFlags wf =
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoBringToFrontOnFocus |
        ImGuiWindowFlags_NoSavedSettings;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16, 14));
    ImGui::Begin("##root", nullptr, wf);

    // ---------------- 标题 ----------------
    ImGui::SetWindowFontScale(1.45f);
    ImGui::PushStyleColor(ImGuiCol_Text, V4(Theme::Text));
    ImGui::TextUnformatted("子弹秒杀控制台");
    ImGui::PopStyleColor();
    ImGui::SetWindowFontScale(1.0f);

    ImGui::PushStyleColor(ImGuiCol_Text, V4(Theme::TextFaint));
    ImGui::TextUnformatted("hitpoints__dmgMult 倍率注入 · R3 内核通道 · 全程不建用户态句柄");
    ImGui::PopStyleColor();

    // ---------------- 通道状态 ----------------
    SectionTitle("通道");

    const bool loaded   = phys::Loaded();
    const bool attached = phys::Attached();
    const crs::Snapshot snap = ik.Get();

    // 通道路径：驱动（内核读） / 用户态（OpenProcess）
    Row("读写通道", phys::BackendName(), attached ? Theme::Success : Theme::TextDim);
    // 注意：这一行说的是老的 R3 PhysMem 通道，不是我们自己的 crsed 驱动。
    // 走 crsd / gdrv 时它一直是"不可用"，属于正常，别再画成警告色。
    Row("R3 通道", loaded ? "可用（PhysMem 内核读）"
                          : "不可用（签名被吊销，正常）",
        loaded ? Theme::Success : Theme::TextDim);

    if (!attached) {
        ImGui::PushStyleColor(ImGuiCol_Text, V4(Theme::TextFaint));
        ImGui::TextWrapped("驱动起不来时程序会自动走用户态：游戏必须直开 win64\\cuisine_royale.exe，"
                           "经 cuisine_royale_BE.exe 启动的话 BEDaisy 会把句柄权限剥掉。");
        ImGui::PopStyleColor();
    }

    if (attached) {
        char pidbuf[96];
        std::snprintf(pidbuf, sizeof(pidbuf), "%s  (PID %lu)", crs::kExe, phys::Pid());
        Row("进程", pidbuf, Theme::Text);
        Row("模块基址", Hex(phys::Base()), Theme::Text);

        char stbuf[96];
        const bool stampOk = (phys::ClientStamp() == crs::kStamp);
        std::snprintf(stbuf, sizeof(stbuf), "0x%08X%s", phys::ClientStamp(),
                      stampOk ? "  （与偏移表一致）" : "  （与偏移表不一致！）");
        Row("客户端 stamp", stbuf, stampOk ? Theme::Success : Theme::Warning);

        // 人物基址（= 离相机最近那个实体的 transform 位置列）
        if (snap.selfPosAddr) {
            char b[160];
            std::snprintf(b, sizeof(b), "%s   (%.2f, %.2f, %.2f)",
                          Hex(snap.selfPosAddr).c_str(),
                          snap.selfPos[0], snap.selfPos[1], snap.selfPos[2]);
            Row("本机角色", b, Theme::Text);
        }

        // gdrv 通道的底层信息（排错用）
        if (phys::CurrentBackend() == phys::Backend::Gdrv) {
            const gdrv::Info gi = gdrv::GetInfo();
            char b[224];
            std::snprintf(b, sizeof(b), "nt=0x%llX  sysCR3=0x%llX  procCR3=0x%llX",
                          (unsigned long long)gi.ntoskrnl,
                          (unsigned long long)gi.sysCr3,
                          (unsigned long long)gi.procCr3);
            Row("gdrv", b, Theme::TextDim);
        }
    } else {
        Row("进程", "未附加", Theme::Warning);
        Row("说明", phys::LastError(), Theme::TextDim);
    }

    // 驱动 / 附加 两个按钮（没有通道就没法干活）
    // 只在"没附加、且 R3 也没加载"时给这个按钮：crsd/gdrv 通道下它按了也不会成功
    if (!loaded && !attached) {
        if (ImGui::Button("加载驱动", ImVec2(150, 28))) {
            if (phys::LoadDriver()) ik.Log("驱动加载成功");
            else ik.Log("驱动加载失败：%s", phys::LastError());
        }
        ImGui::SameLine();
    }
    if (!attached) {
        if (ImGui::Button("附加游戏", ImVec2(150, 28))) {
            if (phys::Attach(crs::kExe)) ik.Log("附加成功：pid=%lu base=0x%llX",
                                                phys::Pid(), (unsigned long long)phys::Base());
            else ik.Log("附加失败：%s", phys::LastError());
        }
        ImGui::SameLine();
    }
    if (attached) {
        ImGui::PushStyleColor(ImGuiCol_Text, V4(Theme::TextDim));
        ImGui::Text("目标实体 %d 个 · selfTeam %d · 扫描 archetype %d · 耗时 %d ms",
                    (int)snap.targets.size(), snap.selfTeam, snap.archetypes, snap.msElapsed);
        ImGui::PopStyleColor();
    }

    // ---------------- 大开关 ----------------
    ImGui::Dummy(ImVec2(0, 6));
    const bool on = ik.Running();
    ImGui::PushStyleColor(ImGuiCol_Button,        on ? V4(Theme::Success) : V4(Theme::SurfaceHi));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, on ? V4(Theme::Success) : V4(Theme::Border));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,  on ? V4(Theme::Success) : V4A(Theme::Accent, 0.30f));
    ImGui::PushStyleColor(ImGuiCol_Text,          on ? V4(Theme::OnAccent) : V4(Theme::Text));

    char btn[96];
    std::snprintf(btn, sizeof(btn), on ? "●  秒杀 运行中      点击关闭  (F7)"
                                      : "○  秒杀 已关闭      点击开启  (F7)");
    const ImVec2 btnSize(ImGui::GetContentRegionAvail().x, 48.0f);
    if (ImGui::Button(btn, btnSize)) ik.Toggle();
    ImGui::PopStyleColor(4);

    // ---------------- 倍率 ----------------
    static float multBuf = 1000.0f;
    static bool  multInit = false;
    if (!multInit) { multInit = true; multBuf = ik.Mult(); }

    ImGui::Dummy(ImVec2(0, 4));
    ImGui::PushStyleColor(ImGuiCol_Text, V4(Theme::TextDim));
    ImGui::TextUnformatted("倍率");
    ImGui::PopStyleColor();
    ImGui::SameLine(112.0f);

    ImGui::SetNextItemWidth(110.0f);
    ImGui::InputFloat("##mult", &multBuf, 0.0f, 0.0f, "%.0f");
    ImGui::SameLine();
    if (ImGui::Button("100", ImVec2(56, 0)))   { multBuf = 100.0f;   ik.SetMult(multBuf); }
    ImGui::SameLine();
    if (ImGui::Button("1000", ImVec2(60, 0)))  { multBuf = 1000.0f;  ik.SetMult(multBuf); }
    ImGui::SameLine();
    if (ImGui::Button("10000", ImVec2(66, 0))) { multBuf = 10000.0f; ik.SetMult(multBuf); }
    ImGui::SameLine();
    if (ImGui::Button("应用", ImVec2(66, 0)))  { ik.SetMult(multBuf); }

    // ---------------- 选项 ----------------
    ImGui::Dummy(ImVec2(0, 4));
    bool bn = ik.breakNewbie.load();
    if (ImGui::Checkbox("破新手保护", &bn)) {
        ik.breakNewbie.store(bn);
        ik.Log("破新手保护 = %s", bn ? "开" : "关");
        if (ik.Running()) ik.ForceScan();
    }
    ImGui::SameLine(150.0f);
    bool it = ik.ignoreTeam.load();
    if (ImGui::Checkbox("忽略队伍", &it)) {
        ik.ignoreTeam.store(it);
        ik.Log("忽略队伍 = %s", it ? "开" : "关");
        if (ik.Running()) ik.ForceScan();
    }
    ImGui::SameLine(272.0f);
    bool sd = ik.skipDead.load();
    if (ImGui::Checkbox("跳过已死亡", &sd)) {
        ik.skipDead.store(sd);
        ik.Log("跳过已死亡 = %s", sd ? "开" : "关");
        if (ik.Running()) ik.ForceScan();
    }

    // ---------------- 动作 ----------------
    ImGui::Dummy(ImVec2(0, 2));
    if (ImGui::Button("立即重扫  (F5)", ImVec2(140, 30))) ik.ForceScan();
    ImGui::SameLine();
    if (ImGui::Button("打印报告  (F9)", ImVec2(140, 30))) ik.DumpReport();
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, V4A(Theme::Danger, 0.28f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, V4A(Theme::Danger, 0.45f));
    if (ImGui::Button("恢复原值", ImVec2(120, 30))) ik.RestoreAll();
    ImGui::PopStyleColor(2);

    // ---------------- 目标列表 ----------------
    char hdr[96];
    std::snprintf(hdr, sizeof(hdr), "目标实体  %d 个", (int)snap.targets.size());
    SectionTitle(hdr);

    if (!snap.ok && !snap.err.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, V4(Theme::Warning));
        ImGui::TextWrapped("%s", snap.err.c_str());
        ImGui::PopStyleColor();
    }

    const ImGuiTableFlags tf = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                               ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingFixedFit;
    if (ImGui::BeginTable("##targets", 7, tf, ImVec2(0, 210))) {
        ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, 32.0f);
        ImGui::TableSetupColumn("arch", ImGuiTableColumnFlags_WidthFixed, 52.0f);
        ImGui::TableSetupColumn("row", ImGuiTableColumnFlags_WidthFixed, 40.0f);
        ImGui::TableSetupColumn("team", ImGuiTableColumnFlags_WidthFixed, 48.0f);
        ImGui::TableSetupColumn("距离", ImGuiTableColumnFlags_WidthFixed, 74.0f);
        ImGui::TableSetupColumn("dmgMult 地址", ImGuiTableColumnFlags_WidthFixed, 148.0f);
        ImGui::TableSetupColumn("当前", ImGuiTableColumnFlags_WidthFixed, 64.0f);
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableHeadersRow();

        for (int i = 0; i < (int)snap.targets.size(); ++i) {
            const crs::Target& t = snap.targets[i];
            ImGui::TableNextRow();
            ImGui::TableNextColumn(); ImGui::Text("%d", i + 1);
            ImGui::TableNextColumn(); ImGui::Text("%d", t.arch);
            ImGui::TableNextColumn(); ImGui::Text("%d", t.row);
            ImGui::TableNextColumn(); ImGui::Text("%d", t.team);
            ImGui::TableNextColumn();
            if (t.dist >= 0.0f) ImGui::Text("%.1f m", t.dist);
            else ImGui::TextUnformatted("-");
            ImGui::TableNextColumn(); ImGui::Text("%s", Hex(t.dmgAddr).c_str());
            ImGui::TableNextColumn();
            if (t.cur >= 0.0f) ImGui::Text("%.0f", t.cur);
            else ImGui::TextUnformatted("-");
        }
        ImGui::EndTable();
    }

    // ---------------- 驱动管理 ----------------
    SectionTitle("驱动管理（crsed_rw.sys）");
    {
        const crsd::Status cs = crsd::QueryStatus();
        char sb[200];

        Row("权限", cs.isAdmin ? "管理员" : "非管理员（装驱动必须管理员）",
            cs.isAdmin ? Theme::Success : Theme::Warning);

        std::snprintf(sb, sizeof(sb), "%s%s", cs.sysFound ? cs.sysName : "未找到",
                      cs.sysFound ? "" : "（放 exe 同目录）");
        Row("驱动文件", sb, cs.sysFound ? Theme::Text : Theme::Warning);

        std::snprintf(sb, sizeof(sb), "%s ｜ %s ｜ %s",
                      cs.serviceExists ? "服务已安装" : "服务未安装",
                      cs.serviceRunning ? "运行中" : "未运行",
                      cs.deviceOpen ? "设备已打开" : "设备打不开");
        Row("状态", sb, cs.deviceOpen ? Theme::Success
                                      : (cs.serviceExists ? Theme::Warning : Theme::TextDim));

        std::snprintf(sb, sizeof(sb), "安全启动 %s ｜ 内存完整性 %s ｜ 阻止列表 %s",
                      cs.secureBootOn ? "开" : "关",
                      cs.hvciOn ? "开" : "关",
                      cs.blocklistOn ? "开" : "关");
        Row("前置条件", sb, (cs.secureBootOn || cs.hvciOn) ? Theme::Warning : Theme::TextDim);

        Row("提示", cs.hint, cs.deviceOpen ? Theme::Success : Theme::TextDim);

        if (ImGui::Button("安装 / 启动驱动", ImVec2(170, 30))) {
            if (crsd::Install()) ik.Log("驱动：%s", crsd::LastError());
            else                 ik.Log("驱动安装失败：%s", crsd::LastError());
        }
        ImGui::SameLine();
        if (ImGui::Button("卸载驱动", ImVec2(110, 30))) {
            phys::Detach();                       // 先把通道放掉，否则驱动卸不掉
            if (crsd::Uninstall()) ik.Log("驱动：%s", crsd::LastError());
            else                   ik.Log("卸载失败：%s", crsd::LastError());
        }
        ImGui::SameLine();
        if (ImGui::Button("重启驱动", ImVec2(110, 30))) {
            phys::Detach();
            if (crsd::Restart()) ik.Log("驱动已重启：%s", crsd::LastError());
            else                 ik.Log("驱动重启失败：%s", crsd::LastError());
        }

        // ---- 清理历史残留 ----
        const bool gdrvPresent = gdrv::LegacyServicePresent();
        Row("gdrv 兜底驱动", gdrvPresent ? "存在（早期手工装的，可清）" : "无",
            gdrvPresent ? Theme::Warning : Theme::TextDim);

        if (ImGui::Button("清理残留服务", ImVec2(150, 28))) {
            crsd::CleanupStale();
            ik.Log("%s", crsd::LastError());
        }
        ImGui::SameLine();
        if (ImGui::Button("清理 gdrv（可再重建）", ImVec2(190, 28))) {
            if (gdrv::RemoveLegacyService()) ik.Log("已清理 gdrv 服务（真要兜底时会用内嵌 blob 重建）");
            else                             ik.Log("清理 gdrv 失败");
        }
    }

    // ---------------- ESP（人物 / 物品） ----------------
    SectionTitle("ESP（人物 / 物品）");
    {
        esp::Options o = esp::GetOptions();
        bool changed = false;

        if (ImGui::Checkbox("总开关  (F8)", &o.enabled)) changed = true;
        ImGui::SameLine();
        if (ImGui::Checkbox("人物", &o.players)) changed = true;
        ImGui::SameLine();
        if (ImGui::Checkbox("物品", &o.items)) changed = true;

        if (ImGui::Checkbox("画框", &o.showBoxes)) changed = true;
        ImGui::SameLine();
        if (ImGui::Checkbox("血条", &o.showHealth)) changed = true;
        ImGui::SameLine();
        if (ImGui::Checkbox("距离", &o.showDistance)) changed = true;

        if (ImGui::Checkbox("跳过尸体", &o.skipDead)) changed = true;
        ImGui::SameLine();
        if (ImGui::Checkbox("只画地面物品", &o.itemsOnGround)) changed = true;

        ImGui::TextUnformatted("队伍");
        ImGui::SameLine();
        if (ImGui::RadioButton("全部", &o.teamMode, 0)) changed = true;
        ImGui::SameLine();
        if (ImGui::RadioButton("只敌人", &o.teamMode, 1)) changed = true;
        ImGui::SameLine();
        if (ImGui::RadioButton("只队友", &o.teamMode, 2)) changed = true;

        // ---- 物品分类 ----
        ImGui::Dummy(ImVec2(0, 2));
        ImGui::PushStyleColor(ImGuiCol_Text, V4(Theme::TextFaint));
        ImGui::TextUnformatted("物品分类");
        ImGui::PopStyleColor();
        {
            struct CatBox { const char* label; uint32_t bit; };
            const CatBox cats[7] = {
                { "枪械", itemdb::kWeapon },
                { "弹药", itemdb::kAmmo },
                { "箱子", itemdb::kContainer },
                { "药品", itemdb::kMedical },
                { "辅助", itemdb::kUtility },
                { "buff", itemdb::kBuff },
                { "其他", itemdb::kOther },
            };
            for (int i = 0; i < 7; ++i) {
                bool on = (o.itemCats & cats[i].bit) != 0;
                if (ImGui::Checkbox(cats[i].label, &on)) {
                    if (on) o.itemCats |= cats[i].bit;
                    else    o.itemCats &= ~cats[i].bit;
                    changed = true;
                }
                if (i != 6) ImGui::SameLine();
            }
            if (ImGui::Button("全选", ImVec2(70, 0)))  { o.itemCats = itemdb::kAll; changed = true; }
            ImGui::SameLine();
            if (ImGui::Button("全不选", ImVec2(70, 0))) { o.itemCats = 0; changed = true; }
            ImGui::SameLine();
            if (ImGui::Checkbox("隐藏未知物品", &o.hideUnknown)) changed = true;
            ImGui::SameLine();
            char tb[64];
            std::snprintf(tb, sizeof(tb), "（中文名表 %d 条）", itemdb::TableSize());
            ImGui::PushStyleColor(ImGuiCol_Text, V4(Theme::TextFaint));
            ImGui::TextUnformatted(tb);
            ImGui::PopStyleColor();
        }

        if (ImGui::Checkbox("叠层自检（不读内存，只画 3 个假框）", &o.preview)) changed = true;

        ImGui::SetNextItemWidth(280);
        if (ImGui::SliderFloat("人物最远距离", &o.maxPlayerDist, 10.0f, 1000.0f, "%.0f m")) changed = true;
        ImGui::SetNextItemWidth(280);
        if (ImGui::SliderFloat("物品最远距离", &o.maxItemDist, 10.0f, 500.0f, "%.0f m")) changed = true;
        ImGui::SetNextItemWidth(280);
        if (ImGui::SliderFloat("标签最远距离（0=不限）", &o.labelMaxDist, 0.0f, 500.0f, "%.0f m")) changed = true;
        ImGui::SameLine();
        if (ImGui::Checkbox("文字底衬", &o.labelBg)) changed = true;

        if (changed) esp::SetOptions(o);

        const esp::Stats s = esp::GetStats();
        char buf[160];

        Row("叠层窗口", s.overlayReady ? "就绪" : "未启动",
            s.overlayReady ? Theme::Success : Theme::Warning);

        std::snprintf(buf, sizeof(buf), "人物 %d 个 / 物品 %d 个", s.drawnPlayers, s.drawnItems);
        Row("已画", buf, Theme::Text);

        std::snprintf(buf, sizeof(buf), "人物 arch %d / 物品 arch %d / 列总数 %u%s",
                      s.archPlayers, s.archItems, s.maxAdo, s.truncated ? "（超读窗）" : "");
        Row("archetype", buf, Theme::TextDim);

        std::snprintf(buf, sizeof(buf), "建缓存 %d ms ｜ 单帧 %.1f ms", s.buildMs, s.frameMs);
        Row("耗时", buf, (s.frameMs > 25.0f) ? Theme::Warning : Theme::TextDim);

        if (ImGui::Button("导出结构（esp-struct.txt）", ImVec2(230, 26))) {
            const bool ok = esp::DumpStructure("esp-struct.txt");
            ik.Log(ok ? "结构已导出：程序同目录的 esp-struct.txt" : "结构导出失败（未附加？）");
        }
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Text, V4(Theme::TextFaint));
        ImGui::TextUnformatted("（对局里点一次，把文件发我）");
        ImGui::PopStyleColor();

        std::snprintf(buf, sizeof(buf), "%d（自己队伍 %d）", s.entsPlayers, s.selfTeam);
        Row("人物实体", buf, Theme::TextDim);

        std::snprintf(buf, sizeof(buf), "%.0f", s.fps);
        Row("帧率", buf, Theme::TextDim);

        Row("说明", s.note[0] ? s.note : "（未运行）", Theme::TextDim);
    }

    // ---------------- 武器（无后坐力 / 无扩散） ----------------
    SectionTitle("武器（无后坐力 / 无扩散）");
    {
        weapon::Options wo = weapon::GetOptions();
        bool wch = false;
        if (ImGui::Checkbox("无后坐力  (F6)", &wo.noRecoil)) wch = true;
        ImGui::SameLine();
        if (ImGui::Checkbox("无扩散", &wo.noSpread)) wch = true;
        if (wch) weapon::SetOptions(wo);

        const weapon::Stats ws = weapon::GetStats();
        char wb[200];
        Row("状态", ws.active ? "补写中（每 400ms 一次）" : "关闭",
            ws.active ? Theme::Success : Theme::TextDim);
        std::snprintf(wb, sizeof(wb), "arch %d ｜ 列 %d ｜ 轮 %d", ws.archs, ws.cols, ws.ticks);
        Row("扫描", wb, Theme::TextDim);
        std::snprintf(wb, sizeof(wb), "上轮写入 %d ｜ 被回写 %d ｜ 已记原值 %d",
                      ws.written, ws.reverted, ws.recalled);
        Row("写入", wb, (ws.archs == 0 || ws.written == 0) ? Theme::Warning : Theme::TextDim);
    }

    // ---------------- 反截图 ----------------
    SectionTitle("反截图");
    {
        const esp::Stats es = esp::GetStats();
        if (es.captureExcluded) {
            Row("叠层排除捕获", "已启用（WDA_EXCLUDEFROMCAPTURE）", Theme::Success);
        } else {
            char cb[96];
            std::snprintf(cb, sizeof(cb), "未生效（GetLastError=%d）", es.captureErr);
            Row("叠层排除捕获", cb, Theme::Warning);
        }
        Row("控制台窗口", "已请求排除（Win10 2004+ 生效）", Theme::TextDim);
        if (ImGui::Button("立即隐身 5 秒  (F10)", ImVec2(210, 28))) esp::PanicHide(5.0f);
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Text, V4(Theme::TextFaint));
        ImGui::TextUnformatted(esp::PanicActive() ? "隐身中…" : "（临时隐藏叠层）");
        ImGui::PopStyleColor();
    }

    // ---------------- 日志 ----------------
    SectionTitle("日志");

    float logH = ImGui::GetContentRegionAvail().y - 6.0f;
    if (logH < 70.0f) logH = 70.0f;

    ImGui::PushStyleColor(ImGuiCol_ChildBg, V4(Theme::SecondaryBg));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, Theme::RadiusCard);
    ImGui::BeginChild("##log", ImVec2(0, logH), ImGuiChildFlags_Borders);

    // 到底了才跟着滚，用户翻上去看就不打断
    const bool stick = (ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 8.0f);
    const auto lines = ik.LogTail(200);
    ImGui::PushStyleColor(ImGuiCol_Text, V4(Theme::TextDim));
    for (size_t i = 0; i < lines.size(); ++i) ImGui::TextUnformatted(lines[i].c_str());
    ImGui::PopStyleColor();
    if (stick) ImGui::SetScrollHereY(1.0f);

    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    ImGui::End();
    ImGui::PopStyleVar();
}

} // namespace ui
