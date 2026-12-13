// ============================================================================
// aim.cpp —— 鼠标自瞄线程
//
// 只做三件事：拿候选 → 选目标 → SendInput 推鼠标。
// 不读游戏内存、不写游戏内存（候选是 ESP 投影后喂进来的）。
// ============================================================================

#include "aim.h"

#include <windows.h>

#include <atomic>
#include <cstdarg>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>

#include "../mem/phys_mem.h"

namespace aim {
namespace {

Options g_opt;
Stats   g_stats;
std::thread g_thread;
std::atomic<bool> g_run{ false };
std::atomic<bool> g_toggled{ false };

std::mutex g_mtx;
std::vector<Candidate> g_cands;
int  g_scrW = 0, g_scrH = 0;
int  g_selfTeam = -1;
uint64_t g_frameTick = 0;
uint64_t g_frameMs = 0;   // 最近一次提交的时间戳

int KeyVk(int sel) {
    switch (sel) {
    case kKeyX1:    return VK_XBUTTON1;
    case kKeyX2:    return VK_XBUTTON2;
    case kKeyShift: return VK_LSHIFT;
    case kKeyAlt:   return VK_LMENU;
    default:        return VK_RBUTTON;
    }
}

bool KeyDown(int sel) {
    return (GetAsyncKeyState(KeyVk(sel)) & 0x8000) != 0;
}

// 前台必须是游戏进程，否则不推鼠标（避免拖我们自己的界面）
bool GameIsForeground() {
    const HWND fg = GetForegroundWindow();
    if (!fg) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    return pid != 0 && pid == phys::Pid();
}

void SendMouseMove(float dx, float dy) {
    if (dx == 0.0f && dy == 0.0f) return;
    INPUT in = {};
    in.type = INPUT_MOUSE;
    in.mi.dx = (LONG)dx;
    in.mi.dy = (LONG)dy;
    in.mi.dwFlags = MOUSEEVENTF_MOVE;
    SendInput(1, &in, sizeof(in));
}

void SetNote(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf_s(g_stats.note, sizeof(g_stats.note), _TRUNCATE, fmt, ap);
    va_end(ap);
}

void Loop() {
    // 亚像素余量：比例控制会算出小数，攒够 1 像素再发，避免丢步
    float accX = 0.0f, accY = 0.0f;

    while (g_run.load()) {
        const Options o = g_opt;
        if (!o.enabled) {
            g_stats.engaged = false;
            g_stats.keyDown = false;
            SetNote("未启用");
            Sleep(60);
            continue;
        }
        if (!phys::Attached()) {
            g_stats.engaged = false;
            SetNote("未附加游戏");
            Sleep(120);
            continue;
        }

        // 激活键
        bool pressed = false;
        switch (o.mode) {
        case kModeAlways: pressed = true; break;
        case kModeToggle: pressed = g_toggled.load(); break;
        default:          pressed = KeyDown(o.keySel); break;
        }
        g_stats.keyDown = pressed;

        if (!pressed) {
            g_stats.engaged = false;
            accX = accY = 0.0f;
            SetNote("待机（按激活键开始）");
            Sleep(o.intervalMs > 4 ? o.intervalMs : 4);
            continue;
        }

        if (!GameIsForeground()) {
            g_stats.engaged = false;
            SetNote("游戏不在前台");
            Sleep(60);
            continue;
        }

        // 取候选
        std::vector<Candidate> list;
        int sw = 0, sh = 0, selfTeam = -1;
        {
            std::lock_guard<std::mutex> lk(g_mtx);
            list = g_cands;
            sw = g_scrW;
            sh = g_scrH;
            selfTeam = g_selfTeam;
        }
        g_stats.candidates = (int)list.size();
        g_stats.screenW = sw;
        g_stats.screenH = sh;

        // 数据过期（透视被关掉 / 采集线程停了）：绝不能拿旧坐标继续推鼠标，
        // 否则准星会一直往最后那个方向飘 —— 这就是"关掉 ESP 后往天上瞄"的原因。
        const uint64_t age = (g_frameMs && GetTickCount64() > g_frameMs)
                           ? (GetTickCount64() - g_frameMs) : 999999ull;
        g_stats.ageMs = (int)(age > 999999ull ? 999999 : age);
        if (age > 250ull) {
            g_stats.engaged = false;
            accX = accY = 0.0f;
            SetNote("候选数据过期 %llu ms（透视采集没在跑）", (unsigned long long)age);
            Sleep(o.intervalMs > 4 ? o.intervalMs : 4);
            continue;
        }

        if (sw <= 0 || sh <= 0 || list.empty()) {
            g_stats.engaged = false;
            SetNote("没有候选（透视要开着才会采集）");
            Sleep(o.intervalMs > 4 ? o.intervalMs : 4);
            continue;
        }

        const float cx = sw * 0.5f, cy = sh * 0.5f;
        float bestScore = 1e9f, bx = 0.0f, by = 0.0f, bdist = 0.0f;
        int   hiddenCount = 0;

        for (size_t i = 0; i < list.size(); ++i) {
            const Candidate& c = list[i];
            if (c.dead) continue;
            if (o.maxDist > 0.0f && c.dist > o.maxDist) continue;
            if (o.skipTeammates && selfTeam >= 0 && c.team == selfTeam) continue;
            if (o.onlyVisible && !c.visible) { ++hiddenCount; continue; }   // 隔墙不瞄：游戏没渲染它就不锁

            const float tx = o.aimHead ? c.hx : c.bx;
            const float ty = o.aimHead ? c.hy : c.by;
            const float dx = tx - cx, dy = ty - cy;
            const float d2 = dx * dx + dy * dy;

            if (o.requireFov && std::sqrt(d2) > o.fovPx) continue;

            // 屏幕距离为主，3D 距离做轻微权重，避免"远处但正好在准星上"的被近处抢走
            const float score = d2 + c.dist * 0.5f;
            if (score < bestScore) {
                bestScore = score;
                bx = tx; by = ty; bdist = c.dist;
            }
        }

        g_stats.hidden = hiddenCount;

        if (bestScore >= 1e9f) {
            g_stats.engaged = false;
            SetNote(hiddenCount > 0 ? "目标都被墙挡住（跳过 %d 个）" : (o.requireFov ? "FOV 内无目标" : "无可用目标"), hiddenCount);
            Sleep(o.intervalMs > 4 ? o.intervalMs : 4);
            continue;
        }

        const float dx = bx - cx, dy = by - cy;
        g_stats.offsetX = dx;
        g_stats.offsetY = dy;
        g_stats.targetDist = bdist;

        // 比例控制 + 单 tick 限速
        float mx = dx * o.smooth;
        float my = dy * o.smooth;
        const float mag = std::sqrt(mx * mx + my * my);
        if (mag > o.maxStep && mag > 0.0001f) {
            const float k = o.maxStep / mag;
            mx *= k; my *= k;
        }

        accX += mx;
        accY += my;
        const float sx = (accX >= 0.0f) ? std::floor(accX) : std::ceil(accX);
        const float sy = (accY >= 0.0f) ? std::floor(accY) : std::ceil(accY);
        if (sx != 0.0f || sy != 0.0f) {
            SendMouseMove(sx, sy);
            accX -= sx;
            accY -= sy;
            ++g_stats.sends;
            g_stats.engaged = true;
            SetNote("锁定中（偏移 %.0f, %.0f 像素）", dx, dy);
        } else {
            g_stats.engaged = true;
            SetNote("已对准");
        }

        Sleep(o.intervalMs > 4 ? o.intervalMs : 4);
    }
}

} // namespace

// ---------------------------------------------------------------- 对外
void SubmitFrame(const Candidate* list, int n, int screenW, int screenH, int selfTeam) {
    std::lock_guard<std::mutex> lk(g_mtx);
    g_cands.clear();
    if (list && n > 0) g_cands.assign(list, list + n);
    g_scrW = screenW;
    g_scrH = screenH;
    g_selfTeam = selfTeam;
    g_frameMs = GetTickCount64();
    ++g_frameTick;
}

bool WantsFrame() { return g_opt.enabled; }

void Start() {
    if (g_run.load()) return;
    g_run.store(true);
    g_stats.running = true;
    g_thread = std::thread(Loop);
}

void Stop() {
    if (!g_run.exchange(false)) return;
    if (g_thread.joinable()) g_thread.join();
    g_stats.running = false;
    g_stats.engaged = false;
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        g_cands.clear();
    }
}

bool Running() { return g_run.load(); }

void Toggle() {
    g_opt.enabled = !g_opt.enabled;
    if (!g_opt.enabled) g_toggled.store(false);
}

void SetOptions(const Options& o) { g_opt = o; }
Options GetOptions() { return g_opt; }
Stats GetStats() {
    Stats s = g_stats;
    s.running = g_run.load();
    return s;
}

void SetToggled(bool on) { g_toggled.store(on); }
bool Toggled() { return g_toggled.load(); }

} // namespace aim
