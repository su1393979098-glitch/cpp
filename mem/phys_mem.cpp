#include "phys_mem.h"

#include "PhysMem.h"

#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace phys {
namespace {

std::recursive_mutex g_mx;
bool      g_loaded   = false;
bool      g_attached = false;
DWORD     g_pid      = 0;
uint64_t  g_base     = 0;
uint32_t  g_stamp    = 0;
uint64_t  g_lastAttachTry = 0;

char g_err[320] = "未初始化";

void SetErr(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf_s(g_err, sizeof(g_err), _TRUNCATE, fmt, ap);
    va_end(ap);
    OutputDebugStringA("[phys] ");
    OutputDebugStringA(g_err);
    OutputDebugStringA("\n");
}

uint64_t NowMs() {
    return (uint64_t)GetTickCount64();
}

// PE TimeDateStamp：base+0x3C → e_lfanew → +0x08
uint32_t ReadStampLocked(uint64_t base) {
    unsigned char hdr[0x400] = {};
    if (!PM_Read(base, hdr, sizeof(hdr))) return 0;
    if (hdr[0] != 'M' || hdr[1] != 'Z') return 0;
    uint32_t lfanew = 0;
    memcpy(&lfanew, hdr + 0x3C, 4);
    // 注意用减法，不要写 lfanew + 12 > sizeof(hdr)：lfanew 极大时加法回绕会放过越界
    if (lfanew < 0x40 || lfanew > sizeof(hdr) - 12) return 0;
    if (hdr[lfanew] != 'P' || hdr[lfanew + 1] != 'E') return 0;
    uint32_t stamp = 0;
    memcpy(&stamp, hdr + lfanew + 8, 4);
    return stamp;
}

} // namespace

bool Loaded() { return g_loaded; }
bool Attached() { return g_attached; }
unsigned long Pid() { return g_pid; }
uint64_t Base() { return g_base; }
uint32_t ClientStamp() { return g_stamp; }
const char* LastError() { return g_err; }

bool LoadDriver(const char* service) {
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    if (g_loaded) return true;

    PM_SetQuiet(true);
    if (!PM_Load(service)) {
        SetErr("PM_Load(%s) 失败：驱动没加载起来（要管理员权限 / 驱动签名策略挡了）", service);
        return false;
    }
    g_loaded = true;
    SetErr("驱动通道就绪（service=%s）", service);
    return true;
}

void Detach() {
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    g_attached = false;
    g_pid = 0;
    g_base = 0;
    g_stamp = 0;
}

bool Attach(const char* exe) {
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    g_lastAttachTry = NowMs();

    if (!g_loaded) {
        SetErr("驱动没加载，先点“加载驱动”");
        return false;
    }

    DWORD pid = PM_GetPid(exe);
    if (!pid) {
        g_attached = false;
        SetErr("找不到 %s（游戏没起？）", exe);
        return false;
    }

    if (!PM_Attach(pid)) {
        g_attached = false;
        SetErr("PM_Attach(%lu) 失败", pid);
        return false;
    }

    uint64_t base = PM_GetMainModuleBase(pid);
    if (!base) {
        g_attached = false;
        SetErr("PM_GetMainModuleBase 取不到基址");
        return false;
    }

    unsigned char mz[2] = {};
    if (!PM_Read(base, mz, 2) || mz[0] != 'M' || mz[1] != 'Z') {
        g_attached = false;
        SetErr("基址 0x%llX 读不到 MZ —— 通道不通（驱动没生效？）",
               (unsigned long long)base);
        return false;
    }

    g_pid = pid;
    g_base = base;
    g_stamp = ReadStampLocked(base);
    g_attached = true;
    SetErr("已附加 pid=%lu base=0x%llX stamp=0x%08X（内核读，无用户态句柄）",
           pid, (unsigned long long)base, g_stamp);
    return true;
}

bool EnsureAttached(const char* exe) {
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    if (!g_loaded) return false;

    if (g_attached) {
        // 轻量校验：游戏重启 / 退局换进程都会让旧 pid 失效
        DWORD cur = PM_GetPid(exe);
        if (cur && cur == g_pid) return true;
        g_attached = false;
        SetErr("进程变了（pid %lu → %lu），重新附加", g_pid, cur);
    }

    if (NowMs() - g_lastAttachTry < 1500) return false;
    return Attach(exe);
}

bool Read(uint64_t addr, void* buf, size_t size) {
    if (!addr || !buf || !size) return false;
    // 取锁：保证不会读着读着被 Attach() 换掉 pid（那会读到另一个进程的地址）
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    if (!g_attached) return false;
    return PM_Read((DWORD64)addr, buf, size) ? true : false;
}

bool Write(uint64_t addr, const void* buf, size_t size) {
    if (!addr || !buf || !size) return false;
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    if (!g_attached) return false;
    // PM_Write 的入参是非 const，这里只是转手，不改内容
    return PM_Write((DWORD64)addr, const_cast<void*>(buf), size) ? true : false;
}

void ReadBatch(std::vector<BatchItem>& items) {
    if (items.empty()) return;
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    if (!g_attached) return;

    const size_t kChunk = 64;
    std::vector<DWORD64> addrs;
    std::vector<SIZE_T>  sizes;
    std::vector<void*>   bufs;
    addrs.reserve(kChunk);
    sizes.reserve(kChunk);
    bufs.reserve(kChunk);

    size_t i = 0;
    while (i < items.size()) {
        const size_t n = (items.size() - i < kChunk) ? (items.size() - i) : kChunk;
        addrs.clear();
        sizes.clear();
        bufs.clear();
        for (size_t k = 0; k < n; ++k) {
            addrs.push_back((DWORD64)items[i + k].addr);
            sizes.push_back((SIZE_T)items[i + k].size);
            bufs.push_back(items[i + k].buf);
        }

        bool ok = false;
        if (PM_ReadBatch(addrs.data(), sizes.data(), bufs.data(), (int)n)) {
            ok = true;
        } else {
            // 批量接口挂了就逐条来，保证扫描还能跑
            for (size_t k = 0; k < n; ++k) {
                items[i + k].ok = PM_Read(addrs[k], bufs[k], sizes[k]) ? true : false;
            }
            i += n;
            continue;
        }

        for (size_t k = 0; k < n; ++k) items[i + k].ok = ok;
        i += n;
    }
}

} // namespace phys
