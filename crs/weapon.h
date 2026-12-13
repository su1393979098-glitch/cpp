// ============================================================================
// weapon.h — 无后坐力 / 无扩散
//
// 原理（docs/37 实测生效）：
//   枪械实体上的两个组件列持续写 0
//     gun__recoilAmount  0x6695537D  float
//     gun__spreadMult    0xB298A258  float
//   游戏会把值写回去，所以必须按 ~400ms 周期补写（CE 脚本 no_recoil.lua 同款节奏）。
//
// 关掉时按"我们写进去的值"回滚：只有当前值仍是 0 才写回原值，
// 避免把游戏自己后来改的值覆盖掉。
// ============================================================================
#pragma once

namespace weapon {

struct Options {
    bool noRecoil = false;
    bool noSpread = false;
};

struct Stats {
    bool active   = false;
    int  archs    = 0;   // 命中的枪械 archetype 数
    int  cols     = 0;   // 找到的 recoil/spread 列数
    int  ticks    = 0;   // 已执行的补写轮数
    int  written  = 0;   // 上一轮写了多少个列值
    int  reverted = 0;   // 写进去又被读回非 0 的次数（游戏在回写）
    int  recalled = 0;   // 记住了多少个原值
    unsigned maxAdo = 0; // 全表列索引总数（真实对局十万级，训练场很小）
    bool truncated  = false;
};

void SetOptions(const Options& o);
Options GetOptions();
void ToggleNoRecoil();          // 热键用：后坐力 + 扩散 一起开关

void Tick();                    // 由 worker 线程周期调用（内部限流到 400ms）
void Restore();                 // 关掉时写回原值

Stats GetStats();

} // namespace weapon
