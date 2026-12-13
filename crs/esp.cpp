// ============================================================================
// esp.cpp — 叠层 ESP（人物 + 物品）
//
// 结构：
//   1. 一条自己的线程：拉实体 → 世界转屏幕 → 画到 32 位 DIB → UpdateLayeredWindow
//   2. 叠层窗口：WS_EX_LAYERED|TRANSPARENT|TOOLWINDOW|NOACTIVATE|TOPMOST，盖在游戏客户区
//   3. 读内存只走 phys::（crsed 驱动），不注入、不 hook、不改游戏代码
//
// 已验证锚点（docs/00、docs/11、docs/39，客户端 stamp 0x69EF62FE）：
//   列基址 = block + stride * capacity   （capacity = 1<<capBits，不是 count）
//   行数据 = 列基址 + row * size
//   组件哈希 = u32[hashesT + compIdx*4]，FNV-1（先乘后异或）：已验证 7/7 命中
// 投影约定：world * view * proj（行向量），不减相机参考点（实测 view(eye)≈0）。
// ============================================================================

#include "esp.h"
#include "aim.h"

#include "itemdb.h"
#include "../mem/phys_mem.h"

#include <windows.h>
#include <gdiplus.h>

#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace Gdiplus;

namespace esp {
namespace {

// ---------------------------------------------------------------- 锚点 / 哈希
constexpr uint64_t RVA_EM       = 0x4BD65D8;
constexpr uint64_t RVA_VIEW     = 0x4B4E5A0;
constexpr uint64_t RVA_PROJ     = 0x4B4E5E0;
constexpr uint64_t RVA_CAMPOS   = 0x4B4E620;

constexpr uint32_t H_TRANSFORM  = 0x54CB7EBB;
constexpr uint32_t H_TEAM       = 0xCA2C21CA;
constexpr uint32_t H_HP         = 0xFD66F24F;
constexpr uint32_t H_MAXHP      = 0x0F84FD4B;
constexpr uint32_t H_ALIVE      = 0x34CA26FC;
constexpr uint32_t H_EID        = 0x26930741;
// 游戏本帧是否渲染了该实体（bit7 = 可见）。CE 三点对比 + 视锥交叉验证确认。
constexpr uint32_t H_RENDERED   = 0x9F96A849;
constexpr uint32_t H_ITEM_NAME  = 0x1591D65F;
constexpr uint32_t H_GUN_LOC    = 0xFB37DC46;
constexpr uint32_t H_ON_GROUND  = 0xC6475D2C;
constexpr uint32_t H_VISIBLE    = 0x7037F600;
constexpr uint32_t H_LOOTED     = 0x0B6D1F77;
constexpr uint32_t H_LOOT_TYPE  = 0x341CDB60;

constexpr int      kMaxArch     = 1400;
// docs/34：真实对局里 48 个 archetype 各 1500~1610 列 → 全表 ado 十万级。
// 训练场 ado 小，所以"训练场能出框、对局里什么都找不到"就是这个窗口太小导致的。
constexpr uint32_t kAdoCap      = 400000;
constexpr int      kMaxComps    = 32768;
constexpr uint32_t kPosOffset   = 0x24;    // TMatrix 4x3：position 在 +36
constexpr float    kHeadHeight  = 1.75f;   // 脚 → 头
constexpr int      kMaxItems    = 256;

const char* kExe = "cuisine_royale.exe";

// ---------------------------------------------------------------- 全局状态（先定义，后面到处用）
std::mutex        g_optMx;
Options           g_opt;
Stats             g_stats;
std::atomic<bool> g_run{ false };
std::atomic<bool> g_stop{ false };
std::atomic<uint64_t> g_panicUntil{ 0 };
std::thread       g_thread;

// Win10 2004+ 才有；SDK 里叫 WDA_EXCLUDEFROMCAPTURE
#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif

inline bool OptEnabled()     { return g_opt.enabled; }
inline bool OptShowBoxes()   { return g_opt.showBoxes; }
inline bool OptShowHealth()  { return g_opt.showHealth; }
inline bool OptShowDist()    { return g_opt.showDistance; }

void SetNote(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf_s(g_stats.note, sizeof(g_stats.note), _TRUNCATE, fmt, ap);
    va_end(ap);
}

// ---------------------------------------------------------------- 读内存
bool ReadBlock(uint64_t a, void* dst, size_t n) {
    if (!a || !dst || !n || n > (1u << 20)) return false;
    return phys::Read(a, dst, n);
}

// 大块读容错：ECS 的列元数据表是堆上的大块，整段读只要中间有一页没映射就整体失败。
// 失败就退化成 64KB 分块读，坏块填 0 —— 这样"偶尔读失败"不会让整张缓存建不起来。
bool ReadBlockResilient(uint64_t a, void* dst, size_t n) {
    if (!a || !dst || !n) return false;
    if (ReadBlock(a, dst, n)) return true;

    unsigned char* p = (unsigned char*)dst;
    const size_t kChunk = 64 * 1024;
    bool any = false;
    for (size_t off = 0; off < n; off += kChunk) {
        const size_t len = (n - off < kChunk) ? (n - off) : kChunk;
        if (ReadBlock(a + off, p + off, len)) {
            any = true;
        } else {
            std::memset(p + off, 0, len);
        }
    }
    return any;
}

// 24 字节 inline 字符串（SSO）：buf[23] < 0 时前 8 字节是堆指针
std::string ReadEcsString(uint64_t addr) {
    unsigned char buf[24] = {};
    if (!ReadBlock(addr, buf, sizeof(buf))) return std::string();

    const signed char sso = (signed char)buf[23];
    if (sso < 0) {
        uint64_t heap = 0;
        std::memcpy(&heap, buf, 8);
        if (heap < 0x10000ULL) return std::string();

        char tmp[96] = {};
        size_t got = 0;
        bool ok = false;
        const size_t tries[3] = { 64, 32, 16 };
        for (int i = 0; i < 3; ++i) {
            if (ReadBlock(heap, tmp, tries[i])) { tmp[tries[i]] = 0; got = tries[i]; ok = true; break; }
        }
        if (!ok) return std::string();
        size_t len = 0;
        while (len < got && tmp[len]) ++len;
        return std::string(tmp, len);
    }

    size_t len = 0;
    while (len < 23 && buf[len]) ++len;
    for (size_t i = 0; i < len; ++i) {
        if (buf[i] < 0x20 || buf[i] >= 0x7F) return std::string();
    }
    return std::string((const char*)buf, len);
}

// ---------------------------------------------------------------- 列 / archetype 缓存
struct ColRef {
    int      col    = -1;
    uint32_t stride = 0;
    uint32_t size   = 0;
    bool     ok() const { return col >= 0; }
};

struct ArchInfo {
    int      arch = 0;
    uint64_t block = 0;
    uint32_t count = 0;
    uint32_t cap = 0;
    bool     isPlayer = false;
    ColRef   tf, team, hp, maxHp, alive;
    ColRef   eid;          // 实体 id（记住自己用）
    ColRef   rendered;     // 本帧是否渲染（遮挡判定）               // 人物
    ColRef   name, gunLoc, onGround, visible, looted;   // 物品
    ColRef   lootType;                                  // item__lootType（分类用）
};

struct Cache {
    bool     valid = false;
    uint64_t base = 0;
    uint64_t camTf = 0;        // 相机实体 transform 旋转区地址（写视角用）
    bool     camFound = false;
    uint64_t gunTf = 0;        // 武器/准星实体 transform 旋转区（准星基准用）
    bool     gunFound = false;
    std::vector<ArchInfo> players;
    std::vector<ArchInfo> items;
};

Cache g_cache;

bool BuildCache(uint64_t base) {
    g_cache.players.clear();
    g_cache.items.clear();
    g_cache.camTf = 0;
    g_cache.camFound = false;
    g_cache.gunTf = 0;
    g_cache.gunFound = false;
    g_cache.valid = false;
    g_cache.base = base;

    const uint64_t em = base + RVA_EM;

    uint64_t archDesc = 0, archOff = 0, compIdxT = 0, strideT = 0, sizeT = 0, hashesT = 0;
    uint32_t numComps = 0;
    if (!ReadBlock(em + 0x178, &archDesc, 8) || !ReadBlock(em + 0x180, &archOff, 8) ||
        !ReadBlock(em + 0x200, &compIdxT, 8) || !ReadBlock(em + 0x208, &strideT, 8) ||
        !ReadBlock(em + 0x210, &sizeT, 8)    || !ReadBlock(em + 0x2F8, &hashesT, 8) ||
        !ReadBlock(em + 0x320, &numComps, 4)) {
        return false;
    }
    if (!archDesc || !archOff || !compIdxT || !strideT || !sizeT || !hashesT) return false;
    if (numComps == 0 || numComps > 60000) return false;

    std::vector<unsigned char> desc((size_t)kMaxArch * 32);
    std::vector<unsigned char> offs((size_t)(kMaxArch + 1) * 4);
    if (!ReadBlockResilient(archDesc, desc.data(), desc.size())) return false;
    if (!ReadBlockResilient(archOff, offs.data(), offs.size())) return false;

    uint32_t maxAdo = 0;
    for (int a = 0; a <= kMaxArch; ++a) {
        uint32_t v = 0;
        std::memcpy(&v, offs.data() + (size_t)a * 4, 4);
        if (v > maxAdo && v <= 300000u) maxAdo = v;
    }
    if (maxAdo == 0) return false;
    const uint32_t adoSpan = (maxAdo < kAdoCap) ? maxAdo : kAdoCap;
    g_stats.maxAdo = maxAdo;
    g_stats.truncated = (maxAdo > kAdoCap);

    std::vector<unsigned char> ci((size_t)adoSpan * 2), st((size_t)adoSpan * 2), sz((size_t)adoSpan * 2);
    if (!ReadBlockResilient(compIdxT, ci.data(), ci.size())) return false;
    if (!ReadBlockResilient(strideT,  st.data(), st.size())) return false;
    if (!ReadBlockResilient(sizeT,    sz.data(), sz.size())) return false;

    const uint32_t compSpan = (numComps < (uint32_t)kMaxComps) ? numComps : (uint32_t)kMaxComps;
    std::vector<uint32_t> hashes(compSpan);
    if (!ReadBlockResilient(hashesT, hashes.data(), (size_t)compSpan * 4)) return false;


    for (int arch = 0; arch < kMaxArch; ++arch) {
        uint64_t block = 0;
        uint32_t count = 0, capBits = 0;
        std::memcpy(&block, desc.data() + (size_t)arch * 32, 8);
        std::memcpy(&count, desc.data() + (size_t)arch * 32 + 8, 4);
        std::memcpy(&capBits, desc.data() + (size_t)arch * 32 + 12, 4);

        if (block < 0x1000000000ULL || block > 0x7FFF00000000ULL) continue;
        if (count == 0 || count > 256 || capBits > 20) continue;

        uint32_t ado = 0, adoNext = 0;
        std::memcpy(&ado, offs.data() + (size_t)arch * 4, 4);
        std::memcpy(&adoNext, offs.data() + (size_t)arch * 4 + 4, 4);
        if (adoNext <= ado) continue;
        const int ncol = (int)(adoNext - ado);
        if (ncol <= 1 || ncol > 4000) continue;

        ArchInfo ai;
        ai.arch = arch;
        ai.block = block;
        ai.count = count;
        ai.cap = 1u << capBits;

        bool eidAtZero = false;
        for (int c = 0; c < ncol; ++c) {
            const uint32_t idx = ado + (uint32_t)c;
            if (idx >= adoSpan) continue;

            uint16_t compIdx = 0, stride = 0, size = 0;
            std::memcpy(&compIdx, ci.data() + (size_t)idx * 2, 2);
            std::memcpy(&stride,  st.data() + (size_t)idx * 2, 2);
            std::memcpy(&size,    sz.data() + (size_t)idx * 2, 2);
            if (compIdx >= compSpan) continue;

            ColRef cr;
            cr.col = c; cr.stride = stride; cr.size = size;
            const uint32_t h = hashes[compIdx];

            if (h == H_TRANSFORM)      ai.tf = cr;
            else if (h == H_TEAM)      ai.team = cr;
            else if (h == H_HP)        ai.hp = cr;
            else if (h == H_MAXHP)     ai.maxHp = cr;
            else if (h == H_ALIVE)     ai.alive = cr;
            else if (h == H_ITEM_NAME) ai.name = cr;
            else if (h == H_GUN_LOC)   ai.gunLoc = cr;
            else if (h == H_ON_GROUND) ai.onGround = cr;
            else if (h == H_VISIBLE)   ai.visible = cr;
            else if (h == H_LOOTED)    ai.looted = cr;
            else if (h == H_LOOT_TYPE) ai.lootType = cr;
            else if (h == H_EID && size == 4) { ai.eid = cr; if (c == 0 && stride == 0) eidAtZero = true; }
            else if (h == H_RENDERED && size == 1) ai.rendered = cr;

            // 相机实体：transform 的位置正好等于相机位置（单行、列不多）
            if (!g_cache.camFound && ai.tf.ok() && ai.tf.size == 48 && count <= 8 && ncol >= 20) {
                std::vector<unsigned char> tfb((size_t)count * 48);
                if (ReadBlock(block + (uint64_t)ai.tf.stride * ai.cap, tfb.data(), tfb.size())) {
                    float cp[3] = { 0, 0, 0 };
                    ReadBlock(base + RVA_CAMPOS, cp, 12);
                    for (uint32_t row = 0; row < count; ++row) {
                        float p[3];
                        std::memcpy(p, tfb.data() + (size_t)row * 48 + kPosOffset, 12);
                        const float dx = p[0] - cp[0], dy = p[1] - cp[1], dz = p[2] - cp[2];
                        const float dd = std::sqrt(dx*dx + dy*dy + dz*dz);
                        if (dd < 0.05f) {
                            g_cache.camTf = block + (uint64_t)ai.tf.stride * ai.cap + (uint64_t)row * 48;
                            g_cache.camFound = true;
                        } else if (!g_cache.gunFound && dd > 0.05f && dd < 0.8f && ncol <= 400) {
                            // 相机前方的武器实体：准星跟着它走
                            g_cache.gunTf = block + (uint64_t)ai.tf.stride * ai.cap + (uint64_t)row * 48;
                            g_cache.gunFound = true;
                        }
                    }
                }
            }
        }

        if (ai.tf.ok() && ai.tf.size == 48 && ai.team.ok() && ai.hp.ok()) {
            ai.isPlayer = true;
            g_cache.players.push_back(ai);
        } else if (ai.tf.ok() && ai.tf.size == 48 && eidAtZero && ai.onGround.ok()) {
            g_cache.items.push_back(ai);
        }
    }

    g_cache.valid = true;
    return true;
}

// ---------------------------------------------------------------- 投影
struct Mat4 { float m[16] = { 0 }; };

bool Project(float x, float y, float z, const Mat4& v, const Mat4& p,
             int w, int h, float& sx, float& sy) {
    const float vx = x * v.m[0] + y * v.m[4] + z * v.m[8]  + v.m[12];
    const float vy = x * v.m[1] + y * v.m[5] + z * v.m[9]  + v.m[13];
    const float vz = x * v.m[2] + y * v.m[6] + z * v.m[10] + v.m[14];
    const float vw = x * v.m[3] + y * v.m[7] + z * v.m[11] + v.m[15];
    if (!(vw > 0.01f)) return false;

    const float cx = vx * p.m[0] + vy * p.m[4] + vz * p.m[8]  + vw * p.m[12];
    const float cy = vx * p.m[1] + vy * p.m[5] + vz * p.m[9]  + vw * p.m[13];
    const float cw = vx * p.m[3] + vy * p.m[7] + vz * p.m[11] + vw * p.m[15];
    if (!(cw > 0.01f)) return false;

    sx = (cx / cw * 0.5f + 0.5f) * (float)w;
    sy = (1.0f - (cy / cw * 0.5f + 0.5f)) * (float)h;
    return sx == sx && sy == sy;   // NaN 检查
}

// ---------------------------------------------------------------- 叠层窗口
struct Overlay {
    HWND        hwnd = nullptr;
    HDC         memDC = nullptr;
    HBITMAP     dib = nullptr;
    HGDIOBJ     oldBmp = nullptr;
    void*       bits = nullptr;
    int         w = 0, h = 0;
    Bitmap*     bmp = nullptr;
    Graphics*   gfx = nullptr;
    ULONG_PTR   gdiToken = 0;
    bool        gdiReady = false;

    FontFamily* family = nullptr;
    Font*       font = nullptr;
    Pen*        penMate = nullptr;
    Pen*        penEnemy = nullptr;
    Pen*        penDead = nullptr;
    // 物品按分类上色（取自 C# ItemKinds.ColorArgb）
    Pen*        penWeapon = nullptr;
    Pen*        penAmmo = nullptr;
    Pen*        penContainer = nullptr;
    Pen*        penMedical = nullptr;
    Pen*        penUtility = nullptr;
    Pen*        penBuff = nullptr;
    Pen*        penOther = nullptr;
    // 文字：按分类上色 + 深色底衬
    SolidBrush* textWeapon = nullptr;
    SolidBrush* textAmmo = nullptr;
    SolidBrush* textContainer = nullptr;
    SolidBrush* textMedical = nullptr;
    SolidBrush* textUtility = nullptr;
    SolidBrush* textBuff = nullptr;
    SolidBrush* textOther = nullptr;
    SolidBrush* textPlayer = nullptr;
    SolidBrush* brushText = nullptr;     // 自查模式用
    SolidBrush* brushLabelBg = nullptr;  // 文字底衬
    SolidBrush* brushHpBack = nullptr;
    SolidBrush* brushHpFill = nullptr;
};

Overlay g_ov;

LRESULT CALLBACK OverlayProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    return DefWindowProcW(h, m, w, l);
}

bool OverlayCreate() {
    GdiplusStartupInput in;
    if (GdiplusStartup(&g_ov.gdiToken, &in, nullptr) != Ok) return false;
    g_ov.gdiReady = true;

    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = OverlayProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"CrsedEspOverlay";
    RegisterClassExW(&wc);   // 已注册会失败，忽略

    g_ov.hwnd = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST,
        L"CrsedEspOverlay", L"", WS_POPUP, 0, 0, 1, 1,
        nullptr, nullptr, wc.hInstance, nullptr);
    if (!g_ov.hwnd) return false;

    ShowWindow(g_ov.hwnd, SW_SHOWNOACTIVATE);

    // 反截图：把自己这个叠层从捕获里排除（DWM / PrintWindow / BitBlt / 桌面复制都拿不到它）
    SetLastError(0);
    g_stats.captureExcluded = (SetWindowDisplayAffinity(g_ov.hwnd, WDA_EXCLUDEFROMCAPTURE) != FALSE);
    if (!g_stats.captureExcluded) {
        g_stats.captureErr = (int)GetLastError();
        // 老系统退路：WDA_MONITOR 会让它在捕获里变成黑块
        if (SetWindowDisplayAffinity(g_ov.hwnd, 0x00000001)) g_stats.captureExcluded = true;
    } else {
        g_stats.captureErr = 0;
    }

    g_ov.penMate     = new Pen(Color(235, 90, 235, 120), 1.8f);
    g_ov.penEnemy    = new Pen(Color(235, 255, 80, 80), 1.8f);
    g_ov.penDead     = new Pen(Color(190, 170, 170, 170), 1.2f);
    g_ov.penWeapon    = new Pen(Color(215, 96, 165, 250), 1.5f);   // 蓝
    g_ov.penAmmo      = new Pen(Color(215, 251, 191, 36), 1.5f);   // 琥珀
    g_ov.penContainer = new Pen(Color(215, 192, 132, 252), 1.5f);  // 紫
    g_ov.penMedical   = new Pen(Color(215, 52, 211, 153), 1.5f);   // 绿
    g_ov.penUtility   = new Pen(Color(215, 229, 231, 235), 1.5f);  // 浅灰
    g_ov.penBuff      = new Pen(Color(215, 244, 114, 182), 1.5f);  // 粉
    g_ov.penOther     = new Pen(Color(190, 156, 163, 175), 1.2f);  // 灰
    g_ov.brushText    = new SolidBrush(Color(255, 240, 240, 240));
    g_ov.brushLabelBg = new SolidBrush(Color(170, 0, 0, 0));
    g_ov.brushHpBack  = new SolidBrush(Color(150, 0, 0, 0));
    g_ov.brushHpFill  = new SolidBrush(Color(255, 220, 45, 45));

    // 文字颜色跟分类走，别一律白色（亮背景下白字会直接看不见）
    g_ov.textPlayer    = new SolidBrush(Color(255, 240, 240, 240));
    g_ov.textWeapon    = new SolidBrush(Color(255, 150, 200, 255));
    g_ov.textAmmo      = new SolidBrush(Color(255, 255, 214, 120));
    g_ov.textContainer = new SolidBrush(Color(255, 222, 186, 255));
    g_ov.textMedical   = new SolidBrush(Color(255, 130, 245, 185));
    g_ov.textUtility   = new SolidBrush(Color(255, 236, 236, 236));
    g_ov.textBuff      = new SolidBrush(Color(255, 255, 155, 225));
    g_ov.textOther     = new SolidBrush(Color(255, 205, 205, 205));

    // 中文字体：Consolas 没有汉字字形，画中文会掉字/丑
    g_ov.family = new FontFamily(L"Microsoft YaHei");
    if (!g_ov.family->IsAvailable()) {
        delete g_ov.family;
        g_ov.family = new FontFamily(L"SimHei");
    }
    if (!g_ov.family->IsAvailable()) {
        delete g_ov.family;
        g_ov.family = new FontFamily(L"Microsoft JhengHei");
    }
    if (!g_ov.family->IsAvailable()) {
        delete g_ov.family;
        g_ov.family = new FontFamily(L"Arial");
    }
    g_ov.font = new Font(g_ov.family, 13.0f, FontStyleRegular, UnitPixel);

    return true;
}

void OverlayDestroy() {
    delete g_ov.font;        g_ov.font = nullptr;
    delete g_ov.family;      g_ov.family = nullptr;
    delete g_ov.penMate;     g_ov.penMate = nullptr;
    delete g_ov.penEnemy;    g_ov.penEnemy = nullptr;
    delete g_ov.penDead;     g_ov.penDead = nullptr;
    delete g_ov.penWeapon;    g_ov.penWeapon = nullptr;
    delete g_ov.penAmmo;      g_ov.penAmmo = nullptr;
    delete g_ov.penContainer; g_ov.penContainer = nullptr;
    delete g_ov.penMedical;   g_ov.penMedical = nullptr;
    delete g_ov.penUtility;   g_ov.penUtility = nullptr;
    delete g_ov.penBuff;      g_ov.penBuff = nullptr;
    delete g_ov.penOther;     g_ov.penOther = nullptr;
    delete g_ov.brushText;   g_ov.brushText = nullptr;
    delete g_ov.textPlayer;    g_ov.textPlayer = nullptr;
    delete g_ov.textWeapon;    g_ov.textWeapon = nullptr;
    delete g_ov.textAmmo;      g_ov.textAmmo = nullptr;
    delete g_ov.textContainer; g_ov.textContainer = nullptr;
    delete g_ov.textMedical;   g_ov.textMedical = nullptr;
    delete g_ov.textUtility;   g_ov.textUtility = nullptr;
    delete g_ov.textBuff;      g_ov.textBuff = nullptr;
    delete g_ov.textOther;     g_ov.textOther = nullptr;
    delete g_ov.brushLabelBg;  g_ov.brushLabelBg = nullptr;
    delete g_ov.brushHpBack; g_ov.brushHpBack = nullptr;
    delete g_ov.brushHpFill; g_ov.brushHpFill = nullptr;

    delete g_ov.gfx; g_ov.gfx = nullptr;
    delete g_ov.bmp; g_ov.bmp = nullptr;
    if (g_ov.oldBmp && g_ov.memDC) { SelectObject(g_ov.memDC, g_ov.oldBmp); g_ov.oldBmp = nullptr; }
    if (g_ov.dib)   { DeleteObject(g_ov.dib); g_ov.dib = nullptr; }
    if (g_ov.memDC) { DeleteDC(g_ov.memDC); g_ov.memDC = nullptr; }
    g_ov.bits = nullptr;
    g_ov.w = g_ov.h = 0;

    if (g_ov.hwnd) { DestroyWindow(g_ov.hwnd); g_ov.hwnd = nullptr; }
    if (g_ov.gdiReady) { GdiplusShutdown(g_ov.gdiToken); g_ov.gdiReady = false; }
}

bool OverlayResize(int w, int h) {
    if (w <= 0 || h <= 0) return false;
    if (g_ov.gfx && g_ov.w == w && g_ov.h == h) return true;

    delete g_ov.gfx; g_ov.gfx = nullptr;
    delete g_ov.bmp; g_ov.bmp = nullptr;
    if (g_ov.oldBmp && g_ov.memDC) { SelectObject(g_ov.memDC, g_ov.oldBmp); g_ov.oldBmp = nullptr; }
    if (g_ov.dib)   { DeleteObject(g_ov.dib); g_ov.dib = nullptr; }
    if (g_ov.memDC) { DeleteDC(g_ov.memDC); g_ov.memDC = nullptr; }

    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;          // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    g_ov.dib = CreateDIBSection(nullptr, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!g_ov.dib || !bits) return false;

    g_ov.memDC = CreateCompatibleDC(nullptr);
    if (!g_ov.memDC) return false;
    g_ov.oldBmp = SelectObject(g_ov.memDC, g_ov.dib);
    g_ov.bits = bits;
    g_ov.w = w;
    g_ov.h = h;

    g_ov.bmp = new Bitmap(w, h, w * 4, PixelFormat32bppPARGB, (BYTE*)bits);
    g_ov.gfx = Graphics::FromImage(g_ov.bmp);
    if (!g_ov.gfx) return false;
    g_ov.gfx->SetSmoothingMode(SmoothingModeAntiAlias);
    g_ov.gfx->SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
    return true;
}

void OverlayPresent(int x, int y) {
    if (!g_ov.hwnd || !g_ov.memDC) return;
    SetWindowPos(g_ov.hwnd, HWND_TOPMOST, x, y, g_ov.w, g_ov.h,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);

    POINT src = { 0, 0 };
    POINT dst = { x, y };
    SIZE  sz  = { g_ov.w, g_ov.h };
    BLENDFUNCTION bf = {};
    bf.BlendOp = AC_SRC_OVER;
    bf.SourceConstantAlpha = 255;
    bf.AlphaFormat = AC_SRC_ALPHA;
    UpdateLayeredWindow(g_ov.hwnd, nullptr, &dst, &sz, g_ov.memDC, &src, 0, &bf, ULW_ALPHA);
}

void OverlayHide() {
    if (g_ov.hwnd) ShowWindow(g_ov.hwnd, SW_HIDE);
}

// ---------------------------------------------------------------- 画一帧
struct Box {
    float x0, y0, x1, y1;
    float dist;
    int   team;
    float hp, maxHp;
    bool  dead;
    bool  isPlayer;
    uint32_t cat;          // 物品分类（itemdb::Category）
    char  text[128];
};

// UTF-8 → UTF-16（物品名是中文，不能按字节放宽）
void ToWide(const char* s, wchar_t* d, int n) {
    if (!s || !d || n <= 0) return;
    d[0] = 0;
    MultiByteToWideChar(CP_UTF8, 0, s, -1, d, n);
}

// 按"字符"截断（不是字节），避免把 UTF-8 多字节切开
std::string Shorten(const std::string& s, size_t maxChars) {
    size_t chars = 0, i = 0;
    while (i < s.size()) {
        const unsigned char c = (unsigned char)s[i];
        const size_t len = (c < 0x80) ? 1 : ((c >> 5) == 0x06) ? 2 : ((c >> 4) == 0x0E) ? 3 : 4;
        if (chars == maxChars) return s.substr(0, i) + "..";
        i += len;
        ++chars;
    }
    return s;
}

Pen* ItemPenFor(uint32_t cat) {
    switch (cat) {
    case itemdb::kWeapon:    return g_ov.penWeapon;
    case itemdb::kAmmo:      return g_ov.penAmmo;
    case itemdb::kContainer: return g_ov.penContainer;
    case itemdb::kMedical:   return g_ov.penMedical;
    case itemdb::kUtility:   return g_ov.penUtility;
    case itemdb::kBuff:      return g_ov.penBuff;
    default:                 return g_ov.penOther;
    }
}

SolidBrush* TextBrushFor(const Box& b) {
    if (b.isPlayer) return g_ov.textPlayer;
    switch (b.cat) {
    case itemdb::kWeapon:    return g_ov.textWeapon;
    case itemdb::kAmmo:      return g_ov.textAmmo;
    case itemdb::kContainer: return g_ov.textContainer;
    case itemdb::kMedical:   return g_ov.textMedical;
    case itemdb::kUtility:   return g_ov.textUtility;
    case itemdb::kBuff:      return g_ov.textBuff;
    default:                 return g_ov.textOther;
    }
}

void DrawFrame(const std::vector<Box>& boxes) {
    if (!g_ov.gfx) return;

    g_ov.gfx->Clear(Color(0, 0, 0, 0));

    // 自瞄 FOV 圈（即使透视绘制关掉也画，方便调参）
    {
        const aim::Options ao = aim::GetOptions();
        if (ao.enabled && ao.drawFov && ao.fovPx > 1.0f && g_ov.bmp) {
            static Pen* s_fovPen = nullptr;
            if (!s_fovPen) {
                const int a = (int)((ao.fovAlpha < 0.05f ? 0.05f : (ao.fovAlpha > 1.0f ? 1.0f : ao.fovAlpha)) * 255.0f);
                s_fovPen = new Pen(Color(a, 255, 255, 255), 1.6f);
            }
            const float w = (float)g_ov.bmp->GetWidth(), h = (float)g_ov.bmp->GetHeight();
            const float cx = w * 0.5f, cy = h * 0.5f;
            const float r = ao.fovPx;
            g_ov.gfx->DrawEllipse(s_fovPen, cx - r, cy - r, r * 2.0f, r * 2.0f);
            g_ov.gfx->DrawLine(s_fovPen, cx - 6.0f, cy, cx + 6.0f, cy);
            g_ov.gfx->DrawLine(s_fovPen, cx, cy - 6.0f, cx, cy + 6.0f);
        }
    }

    if (!OptEnabled()) return;

    wchar_t wtext[192];
    for (size_t i = 0; i < boxes.size(); ++i) {
        const Box& b = boxes[i];
        Pen* pen = b.isPlayer ? (b.dead ? g_ov.penDead
                                       : (b.team == g_stats.selfTeam ? g_ov.penMate : g_ov.penEnemy))
                              : ItemPenFor(b.cat);

        if (b.isPlayer) {
            const float bw = b.x1 - b.x0;
            const float bh = b.y1 - b.y0;
            if (OptShowBoxes()) {
                g_ov.gfx->DrawRectangle(pen, (INT)b.x0, (INT)b.y0, (INT)bw, (INT)bh);
            }
            if (OptShowHealth() && b.maxHp > 0.0f && !b.dead) {
                float pct = b.hp / b.maxHp;
                if (pct < 0.0f) pct = 0.0f;
                if (pct > 1.0f) pct = 1.0f;
                g_ov.gfx->FillRectangle(g_ov.brushHpBack, (INT)(b.x0 - 1), (INT)(b.y0 - 6), (INT)bw + 2, 4);
                g_ov.gfx->FillRectangle(g_ov.brushHpFill, (INT)b.x0, (INT)(b.y0 - 5), (INT)(bw * pct), 2);
            }
        } else {
            const float cx = (b.x0 + b.x1) * 0.5f;
            const float cy = (b.y0 + b.y1) * 0.5f;
            const float r = 6.0f;
            PointF pts[5] = {
                PointF(cx, cy - r), PointF(cx + r, cy), PointF(cx, cy + r),
                PointF(cx - r, cy), PointF(cx, cy - r)
            };
            g_ov.gfx->DrawLines(pen, pts, 5);
        }

        if (b.text[0]) {
            ToWide(b.text, wtext, 192);
            const float tx = b.x0;
            const float ty = b.y0 - 18.0f;
            if (g_opt.labelBg) {
                // 深色底衬：亮背景（雪地/阳光草地）下白字会直接看不见
                RectF m(0.0f, 0.0f, 0.0f, 0.0f);
                g_ov.gfx->MeasureString(wtext, -1, g_ov.font, PointF(0.0f, 0.0f), &m);
                g_ov.gfx->FillRectangle(g_ov.brushLabelBg,
                                        (INT)(tx - 3.0f), (INT)(ty - 1.0f),
                                        (INT)(m.Width + 6.0f), (INT)(m.Height + 2.0f));
            }
            g_ov.gfx->DrawString(wtext, -1, g_ov.font, PointF(tx, ty), TextBrushFor(b));
        }
    }
}

// ---------------------------------------------------------------- 收集实体
void CollectPlayers(const Mat4& view, const Mat4& proj, int w, int h,
                    const float cam[3], std::vector<Box>& out) {
    g_stats.entsPlayers = 0;
    std::vector<aim::Candidate> aimList;
    if (!g_cache.valid) {
        aim::FrameInfo fi;
    aim::SubmitFrame(nullptr, 0, fi);
        return;
    }

    // ---- 阶段 1：把这一帧所有玩家行读成原始记录（先不判断谁是自己）----
    struct Raw {
        float pos[3];
        int   team;
        uint32_t eid;
        bool  seen;
        float hp, maxHp;
        bool  alive;
        float dist;
    };
    std::vector<Raw> raw;
    raw.reserve(512);

    for (size_t ai = 0; ai < g_cache.players.size(); ++ai) {
        const ArchInfo& a = g_cache.players[ai];
        const size_t n = a.count;
        if (n == 0) continue;

        std::vector<unsigned char> tf(n * 48);
        if (!ReadBlock(a.block + (uint64_t)a.tf.stride * a.cap, tf.data(), tf.size())) continue;

        std::vector<unsigned char> tm(n * 4), hpv(n * 4), mxv, alv;
        if (!a.team.ok() || !ReadBlock(a.block + (uint64_t)a.team.stride * a.cap, tm.data(), tm.size())) continue;
        if (!a.hp.ok()   || !ReadBlock(a.block + (uint64_t)a.hp.stride   * a.cap, hpv.data(), hpv.size())) continue;
        if (a.maxHp.ok()) { mxv.resize(n * 4); if (!ReadBlock(a.block + (uint64_t)a.maxHp.stride * a.cap, mxv.data(), mxv.size())) mxv.clear(); }
        if (a.alive.ok()) { alv.resize(n);     if (!ReadBlock(a.block + (uint64_t)a.alive.stride * a.cap, alv.data(), alv.size())) alv.clear(); }
        std::vector<unsigned char> ev;
        if (a.eid.ok())   { ev.resize(n * 4);  if (!ReadBlock(a.block + (uint64_t)a.eid.stride * a.cap, ev.data(), ev.size())) ev.clear(); }
        std::vector<unsigned char> rv;
        if (a.rendered.ok()) { rv.resize(n); if (!ReadBlock(a.block + (uint64_t)a.rendered.stride * a.cap, rv.data(), rv.size())) rv.clear(); }

        for (size_t row = 0; row < n; ++row) {
            Raw r = {};
            std::memcpy(r.pos, tf.data() + row * 48 + kPosOffset, 12);
            if (!(r.pos[0] == r.pos[0]) || !(r.pos[1] == r.pos[1]) || !(r.pos[2] == r.pos[2])) continue;
            if (r.pos[0] == 0.0f && r.pos[1] == 0.0f && r.pos[2] == 0.0f) continue;
            if (r.pos[0] < -8000.0f || r.pos[0] > 8000.0f || r.pos[2] < -8000.0f || r.pos[2] > 8000.0f) continue;

            std::memcpy(&r.team, tm.data() + row * 4, 4);
            if (r.team < 0 || r.team > 64) continue;

            r.eid = 0xFFFFFFFFu;
            if (!ev.empty()) std::memcpy(&r.eid, ev.data() + row * 4, 4);

            // 没有这个组件时按"可见"处理，避免整批目标被误杀
            r.seen = rv.empty() ? true : ((rv[row] & 0x80) != 0);

            std::memcpy(&r.hp, hpv.data() + row * 4, 4);
            if (!(r.hp == r.hp)) continue;

            r.maxHp = -1.0f;
            if (!mxv.empty()) std::memcpy(&r.maxHp, mxv.data() + row * 4, 4);

            r.alive = (r.hp > 0.0f);
            if (!alv.empty()) r.alive = alv[row] != 0;

            const float dx = r.pos[0] - cam[0], dy = r.pos[1] - cam[1], dz = r.pos[2] - cam[2];
            r.dist = std::sqrt(dx * dx + dy * dy + dz * dz);

            ++g_stats.entsPlayers;
            raw.push_back(r);
        }
    }

    // ---- 阶段 2：谁是"自己" ----
    // 判据：离相机最近、且水平距离 < 2.5m。
    // 第三人称相机挂在身后 2.0m（docs/33），第一人称视高 1.42m（docs/34），
    // 两者水平偏移都小；用固定距离阈值会把"站得远一点的自己"漏过去（截图里 3m 的红框就是）。
    static uint32_t s_selfEid = 0xFFFFFFFFu;   // 记住自己是谁（换进程就清）
    static uint64_t s_selfBase = 0;
    const uint64_t curBase = phys::Base();
    if (curBase != s_selfBase) { s_selfBase = curBase; s_selfEid = 0xFFFFFFFFu; }

    int   selfIdx  = -1;
    float bestDist = 1e9f;
    for (size_t i = 0; i < raw.size(); ++i) {
        const float hx = raw[i].pos[0] - cam[0];
        const float hz = raw[i].pos[2] - cam[2];
        if (std::sqrt(hx * hx + hz * hz) > 2.5f) continue;
        if (raw[i].dist < bestDist) { bestDist = raw[i].dist; selfIdx = (int)i; }
    }
    // 学到 eid 就记住：之后即使相机拉远（跳伞 / 第三人称），也照样认得自己
    if (selfIdx >= 0 && raw[(size_t)selfIdx].eid != 0xFFFFFFFFu) s_selfEid = raw[(size_t)selfIdx].eid;
    if (s_selfEid != 0xFFFFFFFFu) {
        for (size_t i = 0; i < raw.size(); ++i) {
            if (raw[i].eid == s_selfEid) { selfIdx = (int)i; break; }
        }
    }
    g_stats.selfTeam = (selfIdx >= 0) ? raw[(size_t)selfIdx].team : -1;

    // ---- 阶段 3：投影 + 过滤 + 出框 ----
    for (size_t i = 0; i < raw.size(); ++i) {
        if ((int)i == selfIdx) continue;            // 自己永远不画，也不进自瞄候选
        const Raw& r = raw[i];

        if (r.dist > g_opt.maxPlayerDist) continue;
        if (g_opt.skipDead && (!r.alive || r.hp <= 0.0f)) continue;
        if (g_opt.teamMode == 1 && g_stats.selfTeam >= 0 && r.team == g_stats.selfTeam) continue;
        if (g_opt.teamMode == 2 && g_stats.selfTeam >= 0 && r.team != g_stats.selfTeam) continue;
        if (g_opt.onlyVisible && !r.seen) continue;

        float fx, fy, hx, hy;
        if (!Project(r.pos[0], r.pos[1], r.pos[2], view, proj, w, h, fx, fy)) continue;
        if (!Project(r.pos[0], r.pos[1] + kHeadHeight, r.pos[2], view, proj, w, h, hx, hy)) continue;

        const float bh = fy - hy;
        if (bh < 8.0f || bh > 4000.0f) continue;
        const float bw = bh * 0.5f;
        if (fx < -bw || fx > (float)w + bw) continue;

        Box b = {};
        b.isPlayer = true;
        b.x0 = fx - bw * 0.5f;
        b.x1 = b.x0 + bw;
        b.y0 = hy;
        b.y1 = hy + bh;
        b.dist = r.dist;
        b.team = r.team;
        b.hp = r.hp;
        b.maxHp = r.maxHp;
        b.dead = (!r.alive || r.hp <= 0.0f);
        const bool labelOk = (g_opt.labelMaxDist <= 0.0f) || (r.dist <= g_opt.labelMaxDist);
        if (g_opt.showDistance && labelOk)
            std::snprintf(b.text, sizeof(b.text), "%dm", (int)(r.dist + 0.5f));
        out.push_back(b);

        aim::Candidate ac;
        ac.hx = hx; ac.hy = hy;
        ac.bx = fx; ac.by = fy - bh * 0.5f;
        ac.dist = r.dist;
        ac.team = r.team;
        ac.dead = b.dead;
        ac.visible = r.seen;
        ac.wx = r.pos[0]; ac.wy = r.pos[1] + kHeadHeight; ac.wz = r.pos[2];
        aimList.push_back(ac);
    }

    // 瞄准基准：用武器准星（准星会随武器漂移，屏幕中心会偏）
    float crossX = 0.0f, crossY = 0.0f;
    bool  crossValid = false;
    if (g_opt.crossFromGun && g_cache.gunFound) {
        float g[12] = {};
        if (ReadBlock(g_cache.gunTf, g, sizeof(g))) {
            const float cf[3] = { -view.m[8], -view.m[9], -view.m[10] };  // 相机前向
            float f[3] = { g[6], g[7], g[8] };                            // 武器第 3 行
            const float dt = f[0]*cf[0] + f[1]*cf[1] + f[2]*cf[2];
            const float sgn = (dt < 0.0f) ? -1.0f : 1.0f;
            const float fxp = g[9]  + f[0]*sgn*100.0f;
            const float fyp = g[10] + f[1]*sgn*100.0f;
            const float fzp = g[11] + f[2]*sgn*100.0f;
            float sx = 0.0f, sy = 0.0f;
            if (Project(fxp, fyp, fzp, view, proj, w, h, sx, sy)) {
                crossX = sx; crossY = sy; crossValid = true;
            }
        }
    }

    aim::FrameInfo fi;
    fi.screenW = w; fi.screenH = h; fi.selfTeam = g_stats.selfTeam;
    fi.camPos[0] = cam[0]; fi.camPos[1] = cam[1]; fi.camPos[2] = cam[2];
    fi.camTf = g_cache.camTf;
    fi.gunTf = g_cache.gunTf;
    fi.crossX = crossX; fi.crossY = crossY; fi.crossValid = crossValid;
    aim::SubmitFrame(aimList.empty() ? nullptr : aimList.data(), (int)aimList.size(), fi);
}

void CollectItems(const Mat4& view, const Mat4& proj, int w, int h,
                  const float cam[3], std::vector<Box>& out) {
    if (!g_cache.valid || !g_opt.items) return;

    int drawn = 0;
    for (size_t ai = 0; ai < g_cache.items.size() && drawn < kMaxItems; ++ai) {
        const ArchInfo& a = g_cache.items[ai];
        const size_t n = a.count;
        if (n == 0) continue;

        std::vector<unsigned char> tf(n * 48);
        if (!ReadBlock(a.block + (uint64_t)a.tf.stride * a.cap, tf.data(), tf.size())) continue;

        std::vector<unsigned char> nm, ground, vis, looted, lt;
        if (a.name.ok())     { nm.resize(n * 24); if (!ReadBlock(a.block + (uint64_t)a.name.stride * a.cap, nm.data(), nm.size())) nm.clear(); }
        if (a.onGround.ok()) { ground.resize(n);  if (!ReadBlock(a.block + (uint64_t)a.onGround.stride * a.cap, ground.data(), ground.size())) ground.clear(); }
        if (a.visible.ok())  { vis.resize(n);     if (!ReadBlock(a.block + (uint64_t)a.visible.stride * a.cap, vis.data(), vis.size())) vis.clear(); }
        if (a.looted.ok())   { looted.resize(n);  if (!ReadBlock(a.block + (uint64_t)a.looted.stride * a.cap, looted.data(), looted.size())) looted.clear(); }
        if (a.lootType.ok()) { lt.resize(n * (size_t)a.lootType.size); if (!ReadBlock(a.block + (uint64_t)a.lootType.stride * a.cap, lt.data(), lt.size())) lt.clear(); }

        for (size_t row = 0; row < n && drawn < kMaxItems; ++row) {
            if (g_opt.itemsOnGround && !ground.empty() && ground[row] == 0) continue;
            if (g_opt.itemsVisible  && !vis.empty()    && vis[row] == 0) continue;
            if (!looted.empty() && looted[row] != 0) continue;

            float pos[3];
            std::memcpy(pos, tf.data() + row * 48 + kPosOffset, 12);
            if (!(pos[0] == pos[0]) || !(pos[2] == pos[2])) continue;
            if (pos[0] == 0.0f && pos[1] == 0.0f && pos[2] == 0.0f) continue;

            const float dx = pos[0] - cam[0], dy = pos[1] - cam[1], dz = pos[2] - cam[2];
            const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (dist > g_opt.maxItemDist || dist < 0.5f) continue;

            float sx, sy;
            if (!Project(pos[0], pos[1], pos[2], view, proj, w, h, sx, sy)) continue;
            if (sx < -32.0f || sx > (float)w + 32.0f || sy < -32.0f || sy > (float)h + 32.0f) continue;

            Box b = {};
            b.isPlayer = false;
            b.x0 = sx - 6.0f; b.x1 = sx + 6.0f;
            b.y0 = sy - 6.0f; b.y1 = sy + 6.0f;
            b.dist = dist;
            b.team = -1;

            // 名字 → 中文名 + 分类（表在 crs_itemdb_data.inc）
            std::string rawName;
            if (!nm.empty()) {
                rawName = ReadEcsString(a.block + (uint64_t)a.name.stride * a.cap + row * (uint64_t)a.name.size);
                if (rawName.empty() && a.gunLoc.ok()) {
                    rawName = ReadEcsString(a.block + (uint64_t)a.gunLoc.stride * a.cap + row * (uint64_t)a.gunLoc.size);
                }
            }

            // 游戏自己的类型字段（gun/magazine/food/regular_fridge…），分类首选
            std::string lootType;
            if (!lt.empty()) {
                lootType = ReadEcsString(a.block + (uint64_t)a.lootType.stride * a.cap + row * (uint64_t)a.lootType.size);
            }

            const itemdb::Entry ie = itemdb::Resolve(rawName, lootType, a.gunLoc.ok());
            if (ie.hide) continue;                                    // items/empty 之类
            if ((ie.cat & g_opt.itemCats) == 0) continue;              // 分类开关
            if (g_opt.hideUnknown && !ie.translated) continue;         // 表里没有的不画

            b.cat = ie.cat;
            const bool labelAllowed = (g_opt.labelMaxDist <= 0.0f) || (dist <= g_opt.labelMaxDist);
            if (labelAllowed) {
                std::string shown;
                if (g_opt.showItemName) {
                    shown = ie.name.empty() ? std::string("物品") : Shorten(ie.name, 20);
                }
                if (!shown.empty() && g_opt.showDistance)
                    std::snprintf(b.text, sizeof(b.text), "%s %dm", shown.c_str(), (int)(dist + 0.5f));
                else if (!shown.empty())
                    std::snprintf(b.text, sizeof(b.text), "%s", shown.c_str());
                else if (g_opt.showDistance)
                    std::snprintf(b.text, sizeof(b.text), "%dm", (int)(dist + 0.5f));
            }

            out.push_back(b);
            ++drawn;
        }
    }
    g_stats.drawnItems = drawn;
}

// ---------------------------------------------------------------- 找游戏窗口
struct FindCtx { DWORD pid; HWND found; };

BOOL CALLBACK FindGameProc(HWND h, LPARAM lp) {
    FindCtx* ctx = (FindCtx*)lp;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != ctx->pid || !IsWindowVisible(h)) return TRUE;
    RECT r = {};
    if (!GetClientRect(h, &r)) return TRUE;
    if ((r.right - r.left) > 640 && (r.bottom - r.top) > 360) {
        ctx->found = h;
        return FALSE;
    }
    return TRUE;
}

HWND FindGameWindow(DWORD pid) {
    FindCtx ctx = { pid, nullptr };
    EnumWindows(FindGameProc, (LPARAM)&ctx);
    return ctx.found;
}

// ---------------------------------------------------------------- 线程
void Loop() {
    if (!OverlayCreate()) {
        SetNote("叠层窗口创建失败");
        return;
    }
    g_stats.overlayReady = true;

    HWND     game = nullptr;
    uint64_t lastBuild = 0;
    uint64_t lastFpsAt = GetTickCount64();
    int      frames = 0;
    std::vector<Box> boxes;
    boxes.reserve(512);

    Mat4  view, proj;
    float cam[3] = { 0.0f, 0.0f, 0.0f };

    while (!g_stop.load()) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        // 一键隐身（F10）：期间完全不画、窗口隐藏
        if (GetTickCount64() < g_panicUntil.load()) {
            OverlayHide();
            Sleep(30);
            continue;
        }

        // 每 5 秒重申一次"排除捕获"，防止被别的东西（主题切换/分辨率变更）重置
        {
            static uint64_t lastWda = 0;
            const uint64_t nowW = GetTickCount64();
            if (g_ov.hwnd && (nowW - lastWda) > 5000) {
                lastWda = nowW;
                g_stats.captureExcluded = (SetWindowDisplayAffinity(g_ov.hwnd, WDA_EXCLUDEFROMCAPTURE) != FALSE);
            }
        }

        if (!g_opt.enabled && !g_opt.preview) {
            OverlayHide();
            Sleep(120);
            continue;
        }
        if (g_opt.preview) {
            const int sw = GetSystemMetrics(SM_CXSCREEN);
            const int sh = GetSystemMetrics(SM_CYSCREEN);
            if (!OverlayResize(sw, sh)) { Sleep(200); continue; }

            boxes.clear();
            for (int i = 0; i < 3; ++i) {
                Box b = {};
                b.isPlayer = true;
                b.x0 = 120.0f + i * 220.0f;
                b.y0 = 160.0f;
                b.x1 = b.x0 + 70.0f;
                b.y1 = b.y0 + 160.0f;
                b.team = i;
                b.hp = 50.0f + i * 20.0f;
                b.maxHp = 100.0f;
                b.dist = 30.0f + i * 10.0f;
                std::snprintf(b.text, sizeof(b.text), "self-test %dm", (int)b.dist);
                boxes.push_back(b);
            }
            DrawFrame(boxes);
            OverlayPresent(0, 0);
            g_stats.drawnPlayers = (int)boxes.size();
            SetNote("自检模式：画了 3 个假框，说明叠层与绘制链路正常");
            Sleep(16);
            continue;
        }

        if (!phys::Attached()) {
            if (!phys::EnsureAttached(kExe)) {
                OverlayHide();
                SetNote("未附加：%s", phys::LastError());
                Sleep(300);
                continue;
            }
        }

        const uint64_t base = phys::Base();
        if (!base) { Sleep(200); continue; }

        if (!game || !IsWindow(game)) {
            game = FindGameWindow((DWORD)phys::Pid());
            if (!game) {
                OverlayHide();
                SetNote("找不到游戏窗口（需要窗口化/无边框模式）");
                Sleep(400);
                continue;
            }
        }

        RECT cr = {};
        if (!GetClientRect(game, &cr)) { game = nullptr; continue; }
        const int cw = cr.right - cr.left;
        const int ch = cr.bottom - cr.top;
        if (cw <= 0 || ch <= 0) { Sleep(100); continue; }

        POINT org = { 0, 0 };
        ClientToScreen(game, &org);

        if (!OverlayResize(cw, ch)) { Sleep(200); continue; }

        unsigned char camBuf[64] = {};
        if (!ReadBlock(base + RVA_VIEW, camBuf, 64)) { Sleep(100); continue; }
        std::memcpy(view.m, camBuf, 64);
        if (!ReadBlock(base + RVA_PROJ, camBuf, 64)) { Sleep(100); continue; }
        std::memcpy(proj.m, camBuf, 64);
        ReadBlock(base + RVA_CAMPOS, cam, 12);

        const uint64_t now = GetTickCount64();
        // 缓存为空 / 还没扫到人时用 500ms 快速重建，正常 3s —— 首帧出框更快
        const bool cacheEmpty = (!g_cache.valid || g_cache.players.empty());
        const uint64_t rescanMs = cacheEmpty ? 500ull : 3000ull;
        if (!g_cache.valid || g_cache.base != base || (now - lastBuild) > rescanMs) {
            const uint64_t t0b = GetTickCount64();
            BuildCache(base);
            g_stats.buildMs = (int)(GetTickCount64() - t0b);
            lastBuild = now;
        }

        const uint64_t f0 = GetTickCount64();
        boxes.clear();
        if (g_opt.players || aim::WantsFrame()) CollectPlayers(view, proj, cw, ch, cam, boxes);
        if (g_opt.items)   CollectItems(view, proj, cw, ch, cam, boxes);

        DrawFrame(boxes);
        OverlayPresent(org.x, org.y);
        g_stats.frameMs = g_stats.frameMs * 0.9f + (float)(GetTickCount64() - f0) * 0.1f;

        g_stats.attached = true;
        g_stats.archPlayers = (int)g_cache.players.size();
        g_stats.archItems = (int)g_cache.items.size();
        int pc = 0;
        for (size_t i = 0; i < boxes.size(); ++i) if (boxes[i].isPlayer) ++pc;
        g_stats.drawnPlayers = pc;
        g_stats.camX = cam[0];
        g_stats.camY = cam[1];
        g_stats.camZ = cam[2];
        SetNote("base=0x%llX  人物arch=%d 物品arch=%d", (unsigned long long)base,
                (int)g_cache.players.size(), (int)g_cache.items.size());

        ++frames;
        if (now - lastFpsAt >= 1000) {
            g_stats.fps = (float)frames * 1000.0f / (float)(now - lastFpsAt);
            frames = 0;
            lastFpsAt = now;
        }

        Sleep(8);
    }

    OverlayDestroy();
    g_stats.overlayReady = false;
}

} // namespace

// ---------------------------------------------------------------- 公开接口
void Start() {
    if (g_run.load()) return;
    g_stop.store(false);
    g_run.store(true);
    g_thread = std::thread([]() {
        Loop();
        g_run.store(false);
    });
}

void Stop() {
    if (!g_run.load()) return;
    g_stop.store(true);
    if (g_thread.joinable()) g_thread.join();
    g_run.store(false);
    g_stats.overlayReady = false;
}

bool Running() { return g_run.load(); }

void Toggle() { std::lock_guard<std::mutex> lk(g_optMx); g_opt.enabled = !g_opt.enabled; }
void SetEnabled(bool on) { std::lock_guard<std::mutex> lk(g_optMx); g_opt.enabled = on; }
bool Enabled() { return g_opt.enabled; }

void SetOptions(const Options& o) {
    std::lock_guard<std::mutex> lk(g_optMx);
    g_opt = o;
}

const Options& GetOptions() { return g_opt; }

Stats GetStats() { return g_stats; }

void PanicHide(float seconds) {
    if (seconds < 0.1f) seconds = 0.1f;
    g_panicUntil.store(GetTickCount64() + (uint64_t)(seconds * 1000.0f));
}

bool PanicActive() { return GetTickCount64() < g_panicUntil.load(); }


// ---------------------------------------------------------------- 遮挡采样
// 输出格式（每行一条）：
//   E <arch> <row> <eid> team=<t> dist=<d> pos=<x>,<y>,<z>
//   C <col> <hash8> <size> <hex 前4字节>
// 对比两次采样里同一个 eid 的 C 行，值发生变化的列就是可疑的遮挡/可见状态。
bool DumpVisSample(const char* path) {
    if (!path || !*path) return false;
    if (!phys::Attached() && !phys::EnsureAttached(kExe)) return false;
    const uint64_t base = phys::Base();
    if (!base || !g_cache.valid) return false;

    FILE* f = nullptr;
    if (fopen_s(&f, path, "wb") != 0 || !f) return false;

    const uint64_t em = base + RVA_EM;
    uint64_t archDesc = 0, archOff = 0, compIdxT = 0, strideT = 0, sizeT = 0, hashesT = 0;
    uint32_t numComps = 0;
    ReadBlock(em + 0x178, &archDesc, 8); ReadBlock(em + 0x180, &archOff, 8);
    ReadBlock(em + 0x200, &compIdxT, 8); ReadBlock(em + 0x208, &strideT, 8);
    ReadBlock(em + 0x210, &sizeT, 8);    ReadBlock(em + 0x2F8, &hashesT, 8);
    ReadBlock(em + 0x320, &numComps, 4);
    if (!compIdxT || !strideT || !sizeT || !numComps || numComps > 60000) { fclose(f); return false; }

    const uint32_t compSpan = (numComps < (uint32_t)kMaxComps) ? numComps : (uint32_t)kMaxComps;
    std::vector<uint32_t> hashes(compSpan);
    if (!ReadBlock(hashesT, hashes.data(), (size_t)compSpan * 4)) { fclose(f); return false; }

    uint64_t offsArr = 0;
    std::vector<unsigned char> offs((size_t)(kMaxArch + 1) * 4);
    if (!ReadBlock(archOff, offs.data(), offs.size())) { fclose(f); return false; }

    float cam[3] = { 0, 0, 0 };
    ReadBlock(base + RVA_CAMPOS, cam, 12);
    fprintf(f, "# cam=%.2f,%.2f,%.2f\n", cam[0], cam[1], cam[2]);

    int ents = 0;
    for (size_t ai = 0; ai < g_cache.players.size(); ++ai) {
        const ArchInfo& a = g_cache.players[ai];
        if (a.count == 0) continue;

        uint32_t ado = 0, adoNext = 0;
        std::memcpy(&ado, offs.data() + (size_t)a.arch * 4, 4);
        std::memcpy(&adoNext, offs.data() + (size_t)a.arch * 4 + 4, 4);
        if (adoNext <= ado) continue;
        const uint32_t ncol = adoNext - ado;
        if (ncol == 0 || ncol > 4000) continue;

        std::vector<unsigned char> ci((size_t)ncol * 2), st((size_t)ncol * 2), sz((size_t)ncol * 2);
        if (!ReadBlockResilient(compIdxT + (uint64_t)ado * 2, ci.data(), ci.size())) continue;
        if (!ReadBlockResilient(strideT  + (uint64_t)ado * 2, st.data(), st.size())) continue;
        if (!ReadBlockResilient(sizeT    + (uint64_t)ado * 2, sz.data(), sz.size())) continue;

        // eid / transform 列
        int cEid = -1, cTf = -1; uint32_t sEid = 0, sTf = 0;
        for (uint32_t c = 0; c < ncol; ++c) {
            uint16_t idx = 0, stride = 0, size = 0;
            std::memcpy(&idx, ci.data() + (size_t)c * 2, 2);
            std::memcpy(&stride, st.data() + (size_t)c * 2, 2);
            std::memcpy(&size, sz.data() + (size_t)c * 2, 2);
            if (idx >= compSpan) continue;
            const uint32_t h = hashes[idx];
            if (h == H_EID && size == 4) { cEid = (int)c; sEid = stride; }
            else if (h == H_TRANSFORM && size == 48) { cTf = (int)c; sTf = stride; }
        }

        for (uint32_t row = 0; row < a.count; ++row) {
            uint32_t eid = 0xFFFFFFFFu;
            float pos[3] = { 0, 0, 0 };
            if (cEid >= 0) ReadBlock(a.block + (uint64_t)sEid * a.cap + (uint64_t)row * 4, &eid, 4);
            if (cTf >= 0)  ReadBlock(a.block + (uint64_t)sTf * a.cap + (uint64_t)row * 48 + kPosOffset, pos, 12);
            const float dx = pos[0] - cam[0], dy = pos[1] - cam[1], dz = pos[2] - cam[2];
            const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (dist < 1.0f || dist > 800.0f) continue;

            int team = -1;
            if (a.team.ok()) ReadBlock(a.block + (uint64_t)a.team.stride * a.cap + (uint64_t)row * 4, &team, 4);

            fprintf(f, "E %d %u %08X team=%d dist=%.1f pos=%.2f,%.2f,%.2f\n",
                    a.arch, row, eid, team, dist, pos[0], pos[1], pos[2]);
            ++ents;

            // 只输出长度 <= 8 的列（标志/计数类），整型列才可能有可见性标志
            for (uint32_t c = 0; c < ncol; ++c) {
                uint16_t idx = 0, stride = 0, size = 0;
                std::memcpy(&idx, ci.data() + (size_t)c * 2, 2);
                std::memcpy(&stride, st.data() + (size_t)c * 2, 2);
                std::memcpy(&size, sz.data() + (size_t)c * 2, 2);
                if (idx >= compSpan || size == 0 || size > 8) continue;
                unsigned char b[8] = {};
                if (!ReadBlock(a.block + (uint64_t)stride * a.cap + (uint64_t)row * size, b, size)) continue;
                fprintf(f, "C %u %08X %u %02X%02X%02X%02X\n", c, hashes[idx], size,
                        b[0], b[1], b[2], b[3]);
            }
        }
    }
    fprintf(f, "# entities=%d\n", ents);
    fclose(f);
    return true;
}

// ---------------------------------------------------------------- 结构导出
// 一次性把当前 ECS 结构写成文本：不扫未知内存，只按已知锚点逐 archetype 读它自己的切片。
bool DumpStructure(const char* path) {
    if (!path || !*path) return false;
    if (!phys::Attached() && !phys::EnsureAttached(kExe)) return false;
    const uint64_t base = phys::Base();
    if (!base) return false;

    FILE* f = nullptr;
    if (fopen_s(&f, path, "wb") != 0 || !f) return false;

    const uint64_t em = base + RVA_EM;
    uint64_t archDesc = 0, archOff = 0, compIdxT = 0, strideT = 0, sizeT = 0, hashesT = 0;
    uint32_t numComps = 0;
    ReadBlock(em + 0x178, &archDesc, 8); ReadBlock(em + 0x180, &archOff, 8);
    ReadBlock(em + 0x200, &compIdxT, 8); ReadBlock(em + 0x208, &strideT, 8);
    ReadBlock(em + 0x210, &sizeT, 8);    ReadBlock(em + 0x2F8, &hashesT, 8);
    ReadBlock(em + 0x320, &numComps, 4);

    fprintf(f, "crsed esp structure dump\n");
    fprintf(f, "base=0x%llX em=0x%llX\n", (unsigned long long)base, (unsigned long long)em);
    fprintf(f, "archDesc=0x%llX archOff=0x%llX compIdx=0x%llX stride=0x%llX size=0x%llX hashes=0x%llX numComps=%u\n",
            (unsigned long long)archDesc, (unsigned long long)archOff, (unsigned long long)compIdxT,
            (unsigned long long)strideT, (unsigned long long)sizeT, (unsigned long long)hashesT, numComps);

    if (!archDesc || !archOff || !compIdxT || !strideT || !sizeT || !hashesT || numComps == 0 || numComps > 60000) {
        fprintf(f, "bad anchors\n");
        fclose(f);
        return true;
    }

    unsigned char camBuf[64] = {};
    float cam[3] = { 0, 0, 0 };
    ReadBlock(base + RVA_CAMPOS, cam, 12);

    std::vector<unsigned char> desc((size_t)kMaxArch * 32), offs((size_t)(kMaxArch + 1) * 4);
    if (!ReadBlock(archDesc, desc.data(), desc.size()) || !ReadBlock(archOff, offs.data(), offs.size())) {
        fprintf(f, "read desc/offs failed\n");
        fclose(f);
        return true;
    }

    const uint32_t compSpan = (numComps < (uint32_t)kMaxComps) ? numComps : (uint32_t)kMaxComps;
    std::vector<uint32_t> hashes(compSpan);
    if (!ReadBlock(hashesT, hashes.data(), (size_t)compSpan * 4)) {
        fprintf(f, "read hashes failed\n");
        fclose(f);
        return true;
    }

    // ================= 组件探针 =================
    // 哈希 = FNV-1（先乘 0x01000193 再异或），对组件名直接算，已用 gun__recoilAmount /
    // gun__spreadMult / transform / team / eid 五个已知值验证过。
    struct Watch { const char* name; uint32_t hash; };
    static const Watch kW[] = {
        { "human_net_phys",      0x3AA0769B },  // 枪口方向/后坐力（参考项目 gunDir=+0x66C）
        { "human_phys",          0x71A313EB },
        { "camera_look_at",      0x260B3452 },
        { "camera_accurate_pos", 0xCB3D6666 },
        { "camera_active",       0x5D78CBAD },
        { "camera_target",       0xE05B36A0 },
        { "animchar_node_wtm",   0x568A6D8E },  // 骨骼世界矩阵（瞄头用）
        { "animchar_bbox",       0x9DD388D8 },
        { "animchar",            0x3A42F0AE },
        { "player_name",         0x2222C908 },
        { "gun__recoilAmount",   0x6695537D },
        { "gun__spreadMult",     0xB298A258 },
        { "shooter",             0x9A2DDD0F },
        { "gun_shoot",           0xD080F3A9 },
        // 可见性候选（外置进程没法调游戏射线函数，只能找游戏自己的可见性标志）
        { "animchar_visible", 0x89316681 },
        { "visible", 0x706CF471 },
        { "occluded", 0x071FD3C2 },
        { "is_visible", 0x51B493F2 },
        { "visibility", 0xCE96DD39 },
        { "rendered", 0x668B41A6 },
        { "animchar_rendered", 0x9D9C4116 },
        { "dynmodel_visible", 0x11E94FE6 },
        { "gameprops", 0xE09976FB },
        { "rendinst_visible", 0x18125B3F },
        { "animchar_occluded", 0xD6660712 },
        { "camera_visible", 0x51D24743 },
    };
    const int kWatchCount = (int)(sizeof(kW) / sizeof(kW[0]));

    fprintf(f, "\n=== component probe (numComps=%u) ===\n", numComps);
    int watchIdx[64];
    for (int w = 0; w < kWatchCount && w < 64; ++w) {
        watchIdx[w] = -1;
        for (uint32_t i = 0; i < compSpan; ++i) {
            if (hashes[i] == kW[w].hash) { watchIdx[w] = (int)i; break; }
        }
        fprintf(f, "  %-20s 0x%08X  %s", kW[w].name, kW[w].hash,
                watchIdx[w] >= 0 ? "存在 compIdx=" : "不存在");
        if (watchIdx[w] >= 0) fprintf(f, "%d\n", watchIdx[w]);
        else                  fprintf(f, "\n");
    }

    int total = 0, withTf = 0, players = 0, items = 0, big = 0;
    for (int arch = 0; arch < kMaxArch; ++arch) {
        uint64_t block = 0;
        uint32_t count = 0, capBits = 0;
        std::memcpy(&block, desc.data() + (size_t)arch * 32, 8);
        std::memcpy(&count, desc.data() + (size_t)arch * 32 + 8, 4);
        std::memcpy(&capBits, desc.data() + (size_t)arch * 32 + 12, 4);
        if (block < 0x1000000000ULL || block > 0x7FFF00000000ULL) continue;
        if (count == 0 || capBits > 20) continue;

        uint32_t ado = 0, adoNext = 0;
        std::memcpy(&ado, offs.data() + (size_t)arch * 4, 4);
        std::memcpy(&adoNext, offs.data() + (size_t)arch * 4 + 4, 4);
        if (adoNext <= ado) continue;
        const int ncol = (int)(adoNext - ado);
        if (ncol <= 1 || ncol > 4000) continue;
        ++total;
        if (ncol >= 800) ++big;

        // 只读这个 archetype 自己的切片（不扫内存、不逐个试值）
        std::vector<unsigned char> ci((size_t)ncol * 2), st((size_t)ncol * 2), sz((size_t)ncol * 2);
        if (!ReadBlock(compIdxT + (uint64_t)ado * 2, ci.data(), ci.size())) continue;
        if (!ReadBlock(strideT  + (uint64_t)ado * 2, st.data(), st.size())) continue;
        if (!ReadBlock(sizeT    + (uint64_t)ado * 2, sz.data(), sz.size())) continue;

        int cTf = -1, cTeam = -1, cHp = -1, cMax = -1, cAlive = -1, cName = -1, cLoot = -1;
        uint32_t sTf = 0, sTeam = 0, sHp = 0;
        int      wcol[64];
        uint32_t wstr[64], wsz[64];
        for (int i = 0; i < kWatchCount && i < 64; ++i) { wcol[i] = -1; wstr[i] = 0; wsz[i] = 0; }
        for (int c = 0; c < ncol; ++c) {
            uint16_t compIdx = 0, stride = 0, size = 0;
            std::memcpy(&compIdx, ci.data() + (size_t)c * 2, 2);
            std::memcpy(&stride,  st.data() + (size_t)c * 2, 2);
            std::memcpy(&size,    sz.data() + (size_t)c * 2, 2);
            if (compIdx >= compSpan) continue;
            const uint32_t h = hashes[compIdx];
            for (int i = 0; i < kWatchCount && i < 64; ++i) {
                if (watchIdx[i] >= 0 && (int)compIdx == watchIdx[i] && wcol[i] < 0) {
                    wcol[i] = c; wstr[i] = stride; wsz[i] = size;
                }
            }
            if (h == H_TRANSFORM && size == 48) { cTf = c; sTf = stride; }
            else if (h == H_TEAM)  { cTeam = c; sTeam = stride; }
            else if (h == H_HP)    { cHp = c; sHp = stride; }
            else if (h == H_MAXHP) { cMax = c; }
            else if (h == H_ALIVE) { cAlive = c; }
            else if (h == H_ITEM_NAME && size == 24) { cName = c; }
            else if (h == H_LOOT_TYPE) { cLoot = c; }
        }
        if (cTf >= 0) ++withTf;

        const bool isPlayer = (cTf >= 0 && cTeam >= 0 && cHp >= 0);
        const bool isItem = (cTf >= 0 && cName >= 0);
        if (isPlayer) ++players;
        if (isItem) ++items;

        if (!isPlayer && !isItem && ncol < 800) continue;   // 只打有意义的

        fprintf(f, "\n[arch %d] count=%u cap=%u ncol=%d block=0x%llX%s%s%s\n",
                arch, count, 1u << capBits, ncol, (unsigned long long)block,
                isPlayer ? " PLAYER" : "", isItem ? " ITEM" : "", (ncol >= 800) ? " BIG" : "");
        fprintf(f, "   cols: transform=%d team=%d hp=%d maxHp=%d alive=%d itemName=%d lootType=%d\n",
                cTf, cTeam, cHp, cMax, cAlive, cName, cLoot);
        for (int i = 0; i < kWatchCount && i < 64; ++i) {
            if (wcol[i] >= 0) {
                fprintf(f, "   watch: %-20s col=%-4d stride=0x%-4X size=%u\n",
                        kW[i].name, wcol[i], wstr[i], wsz[i]);
            }
        }

        if (isPlayer) {
            const uint64_t cap = 1ull << capBits;
            std::vector<unsigned char> tf((size_t)count * 48), tm((size_t)count * 4), hpv((size_t)count * 4);
            if (ReadBlock(block + (uint64_t)sTf * cap, tf.data(), tf.size()) &&
                ReadBlock(block + (uint64_t)sTeam * cap, tm.data(), tm.size()) &&
                ReadBlock(block + (uint64_t)sHp * cap, hpv.data(), hpv.size())) {
                const uint32_t show = (count > 8) ? 8 : count;
                for (uint32_t row = 0; row < show; ++row) {
                    float pos[3];
                    std::memcpy(pos, tf.data() + (size_t)row * 48 + kPosOffset, 12);
                    int team = 0; float hp = 0.0f;
                    std::memcpy(&team, tm.data() + (size_t)row * 4, 4);
                    std::memcpy(&hp, hpv.data() + (size_t)row * 4, 4);
                    const float dx = pos[0] - cam[0], dy = pos[1] - cam[1], dz = pos[2] - cam[2];
                    fprintf(f, "   row %u: pos=(%.2f, %.2f, %.2f) dist=%.2f team=%d hp=%.1f\n",
                            row, pos[0], pos[1], pos[2], std::sqrt(dx*dx + dy*dy + dz*dz), team, hp);
                }
            } else {
                fprintf(f, "   (read rows failed)\n");
            }
        }
    }

    fprintf(f, "\nsummary: archetypes=%d withTransform=%d players=%d items=%d big(ncol>=800)=%d\n",
            total, withTf, players, items, big);
    fclose(f);
    return true;
}

} // namespace esp
