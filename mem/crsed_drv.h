// ============================================================================
// crsed_drv.h —— 走我们自己的驱动（crsed_rw.sys / crsed_rw_signed.sys）
//
// 驱动侧接口（见 driver/crsed_rw.c）：
//   设备  \\\\.\\WinCacheMgr
//   读    IOCTL 0x222004   { u32 pid, u32 flags, u64 va, u64 size } + size 字节输出
//   写    IOCTL 0x222008   { u32 pid, u32 flags, u64 va, u64 size } + size 字节输入
//   探活  IOCTL 0x22200C   输出 { magic 'CSDR', ver, hdrSize, maxXfer }
//
// 服务名固定为 CrsedRw：安装/卸载/重装都可重复执行，不会在系统里堆垃圾服务。
// ============================================================================
#pragma once

#include <cstdint>

namespace crsd {

// ---------------------------------------------------------------- 驱动管理
struct Status {
    bool  isAdmin        = false;   // 能不能开 SCM（等价于管理员）
    bool  serviceExists  = false;
    bool  serviceRunning = false;
    bool  deviceOpen     = false;
    bool  sysFound       = false;   // exe 旁边找到驱动文件没有
    bool  secureBootOn   = false;   // 这张过期黑签在安全启动开着时会被拒
    bool  hvciOn         = false;   // 内存完整性开着也会拒
    bool  blocklistOn    = false;   // 微软易受攻击驱动阻止列表
    unsigned long lastWin32 = 0;    // 最近一次失败的 Win32 错误码
    char  sysName[64]     = { 0 };  // 实际用的驱动文件名
    char  sysPath[260]    = { 0 };
    char  serviceName[64] = { 0 };
    char  hint[256]       = { 0 };  // 给人看的一句话结论
};

Status QueryStatus();

bool Install();     // 建/更新服务 → 启动 → 打开设备（可重复执行，失败会写 LastError）
bool Uninstall();   // 关设备句柄 → 停服务 → 删服务
bool Restart();     // Uninstall + Install

// 清理历史残留：把所有"ImagePath 指向我们驱动文件、但服务名不是 CrsedRw"的服务删掉
// （旧版每次启动会随机建 CrsedRwXXXX，换机器/换版本可能留下）
// 返回删除个数，-1 表示枚举失败
int CleanupStale();

// ---------------------------------------------------------------- 读写
bool EnsureReady();                 // 打不开就自动 Install() 一次
bool Ready();
const char* LastError();

bool Read(uint32_t pid, uint64_t va, void* buf, size_t len);
bool Write(uint32_t pid, uint64_t va, const void* buf, size_t len);

void Shutdown();   // 关句柄（服务保留，用 Uninstall() 才删）

} // namespace crsd
