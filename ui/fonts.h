// ============================================================================
// ui/fonts.h —— 全局字体句柄（在 main.cpp 的 LoadFonts() 里加载，面板里直接用）
// ============================================================================
#pragma once

struct ImFont;

namespace ui {
extern ImFont* fSmall;   // 12~13px：次要说明
extern ImFont* fBody;    // 15px：正文（默认）
extern ImFont* fTitle;   // 20px：标题
}
