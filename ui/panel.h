#pragma once

namespace crs { class Instakill; }

namespace ui {
// 整个窗口就是一页面板（ImGui 全窗口绘制）
void DrawPanel(crs::Instakill& ik);
void SetPage(int page);   // 调试/截图用：直接切页
}
