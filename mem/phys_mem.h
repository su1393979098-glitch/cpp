// ============================================================================
// phys_mem.h —— R3 / PhysMem 读写通道封装
//
// 为什么要这一层：
//   游戏带 BattlEye。BEDaisy.sys 用 ObRegisterCallbacks 把新句柄的 VM_READ /
//   VM_WRITE 全剥掉（docs/02 §2），所以 OpenProcess / ReadProcessMemory 这条路
//   在对局内是死的，CE 甚至会被直接收走（docs/34 §6）。
//   R3.lib 走的是内核物理内存（MmCopyMemory / CR3 页走查），全程不创建用户态句柄，
//   所以 BE 的句柄回调看不到我们。
//
// 本层只做三件事：加载驱动 → 附加进程 + 取模块基址 → 带缓存的读写。
// 所有游戏访问必须走这里，程序里不要出现 OpenProcess / ReadProcessMemory。
// ============================================================================
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace phys {

// 加载内嵌驱动（服务名可改；需要管理员权限）
bool LoadDriver(const char* service = "DirectXCache");
bool Loaded();

// 附加：PM_GetPid → PM_Attach → PM_GetMainModuleBase → MZ 自检
bool Attach(const char* exe = "cuisine_royale.exe");
// 掉线自动重连（游戏重启 pid 会变）；内部 2 秒节流
bool EnsureAttached(const char* exe = "cuisine_royale.exe");
void Detach();

bool          Attached();
unsigned long Pid();
uint64_t      Base();
// PE TimeDateStamp，用来核对客户端版本（本工程按 0x69EF62FE 的偏移写的）
uint32_t      ClientStamp();

bool Read(uint64_t addr, void* buf, size_t size);
bool Write(uint64_t addr, const void* buf, size_t size);

template <class T>
inline T ReadT(uint64_t addr, T def = T{}) {
    T v{};
    return Read(addr, &v, sizeof(T)) ? v : def;
}

template <class T>
inline bool WriteT(uint64_t addr, T v) {
    return Write(addr, &v, sizeof(T));
}

// 批量读：一次驱动往返读多段，按 64 条一组提交，失败时自动退化成逐条读。
// 地址数上百时这是必须的（docs/34 §5：7 万次单值读会把调用方堵死）。
struct BatchItem {
    uint64_t addr = 0;
    void*    buf  = nullptr;
    size_t   size = 0;
    bool     ok   = false;

    BatchItem() = default;
    BatchItem(uint64_t a, void* b, size_t s, bool o = false) : addr(a), buf(b), size(s), ok(o) {}
};
void ReadBatch(std::vector<BatchItem>& items);

// 最近一次失败的说明（给 UI 显示）
const char* LastError();

} // namespace phys
