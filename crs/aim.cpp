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
float    g_camPos[3] = { 0, 0, 0 };
uint64_t g_camTf = 0;     // 相机实体 transform 的旋转区地址
uint64_t g_gunTf = 0;     // 武器实体 transform 的旋转区地址
float    g_crossX = 0.0f, g_crossY = 0.0f;
bool     g_crossValid = false;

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


// ---------------------------------------------------------------- 视角锁定
// 相机实体 transform 的第 3 行 = 前进方向（CE 实测：与本机朝向点积 0.894）
// 我们只写 3x3 旋转（+0..+36），位置行不碰。
// 游戏每帧会重写相机，所以必须高频写；实测 2ms 一次能占到 85%。
bool WriteBasisAt(uint64_t addr, float tx, float ty, float tz, float maxDeg) {
    if (!addr) return false;
    float buf[48] = {};
    if (!phys::Read(addr, buf, sizeof(buf))) return false;

    const float fw[3] = { buf[6], buf[7], buf[8] };      // 当前第 3 行
    float d[3] = { tx - g_camPos[0], ty - g_camPos[1], tz - g_camPos[2] };
    float dl = std::sqrt(d[0]*d[0] + d[1]*d[1] + d[2]*d[2]);
    if (dl < 0.01f) return false;
    d[0] /= dl; d[1] /= dl; d[2] /= dl;

    // 每 tick 转角限速：超过上限就往回插值
    const float curDot = fw[0]*d[0] + fw[1]*d[1] + fw[2]*d[2];
    float ang = std::acos(curDot < -1.0f ? -1.0f : (curDot > 1.0f ? 1.0f : curDot)) * 57.29578f;
    if (ang > maxDeg && ang > 0.001f && curDot > -0.999f) {
        const float t = maxDeg / ang;
        d[0] = fw[0] + (d[0] - fw[0]) * t;
        d[1] = fw[1] + (d[1] - fw[1]) * t;
        d[2] = fw[2] + (d[2] - fw[2]) * t;
        dl = std::sqrt(d[0]*d[0] + d[1]*d[1] + d[2]*d[2]);
        if (dl < 0.001f) return false;
        d[0] /= dl; d[1] /= dl; d[2] /= dl;
    }

    // 第 2 行 = up（世界 +Y 去掉 f 分量）
    float u[3] = { 0.0f, 1.0f, 0.0f };
    const float ud = u[0]*d[0] + u[1]*d[1] + u[2]*d[2];
    u[0] -= d[0]*ud; u[1] -= d[1]*ud; u[2] -= d[2]*ud;
    float ul = std::sqrt(u[0]*u[0] + u[1]*u[1] + u[2]*u[2]);
    if (ul < 0.001f) { u[0] = 1.0f; u[1] = 0.0f; u[2] = 0.0f; ul = 1.0f; }
    u[0] /= ul; u[1] /= ul; u[2] /= ul;

    // 第 1 行 = up × forward
    float r[3];
    r[0] = u[1]*d[2] - u[2]*d[1];
    r[1] = u[2]*d[0] - u[0]*d[2];
    r[2] = u[0]*d[1] - u[1]*d[0];

    float out[9] = { r[0], r[1], r[2], u[0], u[1], u[2], d[0], d[1], d[2] };
    return phys::Write(addr, out, sizeof(out));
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
            g_stats.camWriting = false;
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
        bool crossValid = false;
        float crossX = 0.0f, crossY = 0.0f;
        uint64_t gunTf = 0;
        {
            std::lock_guard<std::mutex> lk(g_mtx);
            list = g_cands;
            sw = g_scrW;
            sh = g_scrH;
            selfTeam = g_selfTeam;
            crossValid = g_crossValid;
            crossX = g_crossX;
            crossY = g_crossY;
            gunTf = g_gunTf;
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

        // 瞄准基准：游戏准星（会漂移）优先，没有就用屏幕中心
        const float cx = (crossValid ? crossX : sw * 0.5f);
        const float cy = (crossValid ? crossY : sh * 0.5f);
        g_stats.crossValid = crossValid;
        g_stats.crossX = cx; g_stats.crossY = cy;
        float bestScore = 1e9f, bx = 0.0f, by = 0.0f, bdist = 0.0f;
        int   bestIdx   = -1;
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
                bestIdx = (int)i;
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

        // 视角锁定模式：直接写相机旋转，不动鼠标
        if (o.cameraWrite) {
            const Candidate* tc = &list[bestIdx];
            bool camOk = WriteBasisAt(g_camTf, tc->wx, tc->wy, tc->wz, o.camMaxDeg);
            if (camOk && o.writeGun && gunTf) WriteBasisAt(gunTf, tc->wx, tc->wy, tc->wz, o.camMaxDeg);
            if (camOk) {
                ++g_stats.camWrites;
                g_stats.camWriting = true;
                g_stats.engaged = true;
                SetNote("视角锁定中（写相机，偏移 %.0f, %.0f）", dx, dy);
                Sleep(o.intervalMs > 4 ? o.intervalMs : 4);
                continue;
            }
            g_stats.camWriting = false;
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
void SubmitFrame(const Candidate* list, int n, const FrameInfo& info) {
    std::lock_guard<std::mutex> lk(g_mtx);
    g_cands.clear();
    if (list && n > 0) g_cands.assign(list, list + n);
    g_scrW = info.screenW;
    g_scrH = info.screenH;
    g_selfTeam = info.selfTeam;
    g_frameMs = GetTickCount64();
    g_camPos[0] = info.camPos[0];
    g_camPos[1] = info.camPos[1];
    g_camPos[2] = info.camPos[2];
    g_camTf = info.camTf;
    g_gunTf = info.gunTf;
    g_crossX = info.crossX;
    g_crossY = info.crossY;
    g_crossValid = info.crossValid;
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
