// ============================================================================
// aim.h —— 鼠标自瞄（阶段 1：纯输入模拟，零内存写入）
//
// 思路：ESP 每帧把敌人的"头部/胸部屏幕坐标"喂进来（它本来就算了），
// 自瞄线程按 FOV 选目标，把鼠标按「屏幕中心 → 目标」的比例增量推过去。
// 屏幕空间比例控制是自校正的：不需要知道游戏灵敏度/DPI，几帧就收敛。
// ============================================================================
#pragma once

#include <cstdint>

namespace aim {

enum Mode { kModeHold = 0, kModeToggle = 1, kModeAlways = 2 };
enum Key  { kKeyRButton = 0, kKeyX1 = 1, kKeyX2 = 2, kKeyShift = 3, kKeyAlt = 4 };

struct Options {
    bool  enabled      = false;
    int   mode         = kModeHold;    // 按住 / 切换 / 常开
    int   keySel       = kKeyRButton;  // 激活键
    bool  requireFov   = true;         // 只在 FOV 圈内锁
    float fovPx        = 220.0f;       // FOV 半径（屏幕像素）
    float smooth       = 0.35f;        // 每 tick 收敛比例（0.05~1）
    float maxStep      = 45.0f;        // 单 tick 最大移动像素（防瞬移）
    float maxDist      = 400.0f;       // 目标最大 3D 距离
    bool  aimHead      = true;         // true=瞄头 false=瞄胸
    bool  skipTeammates = true;
    bool  onlyVisible   = true;    // 只锁游戏本帧渲染出来的目标（隔墙不瞄）
    bool  cameraWrite   = false;   // 视角锁定：直接写相机旋转（比鼠标更准）
    bool  writeGun      = true;    // 视角锁定时同时写武器旋转（子弹跟武器时代价更小）
    float camMaxDeg     = 12.0f;   // 每 tick 最大转角（度）
    int   intervalMs   = 12;           // 鼠标发送间隔
    bool  drawFov      = true;         // 叠层上画 FOV 圈
    float fovAlpha     = 0.35f;
};

struct Stats {
    bool  running    = false;
    bool  keyDown    = false;
    bool  engaged    = false;      // 这一 tick 正在推鼠标
    int   candidates = 0;          // 收到的候选数
    float offsetX    = 0.0f;       // 目标相对准星
    float offsetY    = 0.0f;
    float targetDist = 0.0f;
    int   sends      = 0;          // 累计发送次数
    int   screenW    = 0;
    int   ageMs      = 0;          // 候选数据的年龄（毫秒）
    int   hidden     = 0;          // 因被遮挡（游戏没画）而跳过的目标数
    bool  camWriting = false;      // 本 tick 是否写了相机
    int   camWrites  = 0;
    bool  camFound   = false;      // 是否已定位相机实体
    bool  crossValid = false;      // 本帧准星坐标是否可用
    float crossX = 0.0f, crossY = 0.0f;
    int   screenH    = 0;
    char  note[160]  = { 0 };
};

// ESP 每帧提交的候选（屏幕坐标，已由它投影好）
struct Candidate {
    float hx = 0.0f, hy = 0.0f;    // 头部屏幕坐标
    float bx = 0.0f, by = 0.0f;    // 胸部屏幕坐标
    float dist = 0.0f;
    int   team = 0;
    bool  dead = false;
    bool  visible = true;      // 游戏本帧是否渲染（=没被墙挡住）
    float wx = 0.0f, wy = 0.0f, wz = 0.0f;   // 瞄准点的世界坐标（写相机用）
};

// ESP 每帧提交的环境信息
struct FrameInfo {
    int      screenW    = 0;
    int      screenH    = 0;
    int      selfTeam   = -1;
    float    camPos[3]  = { 0.0f, 0.0f, 0.0f };
    uint64_t camTf      = 0;      // 相机实体 transform 旋转区
    uint64_t gunTf      = 0;      // 武器实体 transform 旋转区
    float    crossX     = 0.0f;   // 游戏准星的屏幕坐标
    float    crossY     = 0.0f;
    bool     crossValid = false;  // 准星是否有效（否则用屏幕中心）
};

void SubmitFrame(const Candidate* list, int n, const FrameInfo& info);
bool WantsFrame();               // ESP 用：自瞄开着就强制采集

void Start();
void Stop();
bool Running();
void Toggle();
void SetOptions(const Options& o);
Options GetOptions();
Stats GetStats();

void SetToggled(bool on);        // 切换模式用
bool Toggled();

} // namespace aim
