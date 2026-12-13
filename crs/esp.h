// ============================================================================
// esp.h — 叠层 ESP（人物 + 物品）
//
// 独立顶层透明窗口盖在游戏客户区上，自己一条线程；读内存全部走 phys::（crsed 驱动）。
// 不放 hook、不注入、不改游戏代码。
//
// 数据来源（docs/00、docs/39 已验证的锚点，stamp 0x69EF62FE）：
//   view  = base + 0x4B4E5A0 (4x4 float, 行向量)
//   proj  = base + 0x4B4E5E0 (4x4 float)
//   camPos= base + 0x4B4E620 (3 float)
//   实体识别靠组件哈希：transform 0x54CB7EBB / team 0xCA2C21CA / hp 0xFD66F24F
//   物品识别：eid@col0 + transform + item__isOnGround（名字在 item__name，24B inline 字符串）
// ============================================================================
#pragma once

#include <cstdint>

namespace esp {

// 叠层自检：不读游戏内存，只画几个假框，用来确认窗口/绘制链路正常
struct Options {
    bool  enabled       = true;
    bool  players       = true;
    bool  items         = true;
    bool  showBoxes     = true;
    bool  showHealth    = true;
    bool  showDistance  = true;
    bool  showItemName  = true;
    bool  skipDead      = true;
    bool  onlyVisible   = false;   // 只画/只喂游戏本帧渲染出来的目标
    bool  crossFromGun  = true;    // 瞄准基准用武器准星（准星会漂移）
    bool  itemsOnGround = true;    // 只画掉在地上的
    bool  itemsVisible  = true;    // item__visible != 0
    int   teamMode      = 0;       // 0=全部显示 1=只显示敌人 2=只显示队友
    float maxPlayerDist = 400.0f;
    float maxItemDist   = 150.0f;
    uint32_t itemCats   = 0x7Fu;   // 物品分类位（见 crs/itemdb.h 的 Category）
    bool  hideUnknown   = false;   // 隐藏表里没有的物品（名不全的）
    bool  labelBg       = true;    // 文字后面加深色底衬（亮背景下也能看清）
    float labelMaxDist  = 200.0f;  // 超过这个距离不画文字（0 = 不限制）
    bool  preview       = false;   // 自检模式
};

struct Stats {
    bool  overlayReady = false;
    bool  attached     = false;
    bool  captureExcluded = false;   // 叠层窗口是否已从截屏里排除
    int   captureErr   = 0;          // SetWindowDisplayAffinity 的 GetLastError
    int   archPlayers  = 0;
    int   archItems    = 0;
    int   entsPlayers  = 0;
    int   drawnPlayers = 0;
    int   drawnItems   = 0;
    int   selfTeam     = -1;
    float camX = 0.0f, camY = 0.0f, camZ = 0.0f;
    float fps  = 0.0f;
    int   buildMs = 0;           // 上一次重建 archetype 缓存耗时
    float frameMs = 0.0f;        // 单帧采集+绘制耗时（指数平滑）
    unsigned maxAdo = 0;         // 全表列索引总数（真实对局十万级）
    bool     truncated = false;  // 超出读窗（正常不该发生）
    char  note[192] = { 0 };
};

// 把当前 ECS 结构导出成文本：archetype 列表、命中的组件列、每行 team/hp/距离。
// 用来实测"对局里到底有没有玩家 archetype"，不需要 CE。
bool DumpStructure(const char* path);

// 遮挡采样：把每个玩家行所有列的前 4 字节连同 eid 写出来。
// 同一敌人在"看得见"和"墙后"各采一次，对比就能找到遮挡标志位。
bool DumpVisSample(const char* path);

void Start();                 // 起线程 + 建叠层窗口（幂等）
void Stop();                  // 停线程 + 销毁窗口
bool Running();

// 一键隐身：叠层立刻消失，seconds 秒后自动恢复（反截图/临时遮挡用）
void PanicHide(float seconds);
bool PanicActive();

void    Toggle();
void    SetEnabled(bool on);
bool    Enabled();
void    SetOptions(const Options& o);
const Options& GetOptions();

Stats GetStats();

} // namespace esp
