#include "crsed_drv.h"

#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace crsd {
namespace {

// CTL_CODE(FILE_DEVICE_UNKNOWN=0x22, 0x801/0x802/0x803, METHOD_BUFFERED=0, FILE_ANY_ACCESS=0)
constexpr DWORD kIoctlRead  = 0x222004;
constexpr DWORD kIoctlWrite = 0x222008;
constexpr DWORD kIoctlPing  = 0x22200C;      // 0x803：只回能力描述，不碰任何进程
constexpr DWORD kPingMagic  = 0x52445343;    // 'CSDR'

constexpr size_t kHdrSize   = 24;            // { u32 pid; u32 flags; u64 va; u64 size }
constexpr size_t kMaxXfer   = 1024 * 1024;   // 和驱动里的 RW_MAX_XFER 对齐
constexpr const char* kDevicePath  = "\\\\.\\WinCacheMgr";
constexpr const char* kServiceName = "CrsedRw";
// 分发时驱动文件可能叫 crsed_rw_signed.sys（代签回传的原名），两个名字都找
constexpr const char* kSysCandidates[] = { "crsed_rw.sys", "crsed_rw_signed.sys" };
constexpr int kSysCandidateCount = (int)(sizeof(kSysCandidates) / sizeof(kSysCandidates[0]));

HANDLE g_dev = INVALID_HANDLE_VALUE;
bool   g_ready = false;
char   g_err[400] = "未初始化";
char   g_sysName[64] = { 0 };
char   g_sysPath[260] = { 0 };
unsigned long g_lastWin32 = 0;

// 把 Win32 错误翻成一句人话
const char* HintFor(unsigned long e) {
    switch (e) {
    case 5:    return "权限不足：请以管理员身份运行";
    case 2:
    case 3:    return "驱动文件不存在：把 .sys 放到 exe 同目录";
    case 577:  return "签名不被接受：安全启动开着 / 证书被吊销 / 需要开测试签名";
    case 1275: return "被微软的易受攻击驱动阻止列表拦住了";
    case 127:  return "驱动没有卸载入口（服务在跑但设备还占着）";
    case 1058: return "服务被禁用：用 sc config 或本界面重装";
    case 1072: return "服务被标记删除：重启后再装一次";
    default:   return "未知错误，见 Win32 错误码";
    }
}

bool RegReadDword(const char* subKey, const char* value, unsigned long& out) {
    HKEY k = nullptr;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, subKey, 0, KEY_READ, &k) != ERROR_SUCCESS) return false;
    DWORD type = 0, data = 0, len = sizeof(data);
    const bool ok = (RegQueryValueExA(k, value, nullptr, &type,
                                      (LPBYTE)&data, &len) == ERROR_SUCCESS) && type == REG_DWORD;
    RegCloseKey(k);
    if (ok) out = data;
    return ok;
}

void SetErr(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf_s(g_err, sizeof(g_err), _TRUNCATE, fmt, ap);
    va_end(ap);
    OutputDebugStringA("[crsd] ");
    OutputDebugStringA(g_err);
    OutputDebugStringA("\n");
}

bool OpenDevice() {
    if (g_dev != INVALID_HANDLE_VALUE) return true;
    g_dev = CreateFileA(kDevicePath, GENERIC_READ | GENERIC_WRITE,
                        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    return g_dev != INVALID_HANDLE_VALUE;
}

// 探活：0x803 只回能力描述。旧驱动没有这个 IOCTL，失败不当致命错误。
bool PingDevice(char* detail, size_t detailSize) {
    unsigned char out[16] = {};
    DWORD ret = 0;
    if (!DeviceIoControl(g_dev, kIoctlPing, nullptr, 0, out, (DWORD)sizeof(out), &ret, nullptr)) return false;
    if (ret < sizeof(out)) return false;

    DWORD magic = 0, ver = 0, hdr = 0, maxXfer = 0;
    memcpy(&magic,   out + 0,  4);
    memcpy(&ver,     out + 4,  4);
    memcpy(&hdr,     out + 8,  4);
    memcpy(&maxXfer, out + 12, 4);
    if (magic != kPingMagic) return false;

    if (detail && detailSize) {
        _snprintf_s(detail, detailSize, _TRUNCATE, "ver=%lu hdr=%lu maxXfer=%lu", ver, hdr, maxXfer);
    }
    return true;
}

// 打开设备 + 探活，成功即标记 ready
bool OpenAndProbe() {
    if (!OpenDevice()) return false;
    g_ready = true;

    char detail[96] = {};
    if (PingDevice(detail, sizeof(detail))) {
        SetErr("crsed 驱动就绪（%s），IOCTL 探活 OK（%s）", kDevicePath, detail);
    } else {
        SetErr("crsed 驱动就绪（%s），0x803 探活无响应（旧版驱动/设备名不符，读写 0x801/0x802 不受影响）", kDevicePath);
    }
    return true;
}

// 驱动被误删 / 只发了一个 exe 时，从内嵌资源释放 crsed_rw.sys 到 exe 同目录
bool ExtractEmbeddedDriver(const char* exeDir) {
    const HRSRC hr = FindResourceA(nullptr, MAKEINTRESOURCEA(101), RT_RCDATA);
    if (!hr) return false;
    const DWORD size = SizeofResource(nullptr, hr);
    const HGLOBAL hg = LoadResource(nullptr, hr);
    if (!hg || size == 0) return false;
    const void* data = LockResource(hg);
    if (!data) return false;

    char out[MAX_PATH] = {};
    _snprintf_s(out, sizeof(out), _TRUNCATE, "%scrsed_rw.sys", exeDir);
    HANDLE f = CreateFileA(out, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD wr = 0;
    const BOOL ok = WriteFile(f, data, size, &wr, nullptr);
    CloseHandle(f);
    return ok && wr == size;
}

// exe 同目录（或上一级）找驱动文件：crsed_rw.sys 优先，其次 crsed_rw_signed.sys
bool FindSysBesideExe() {
    g_sysPath[0] = 0;
    g_sysName[0] = 0;

    char exePath[MAX_PATH] = {};
    if (!GetModuleFileNameA(nullptr, exePath, MAX_PATH)) return false;
    char* slash = strrchr(exePath, '\\');
    if (!slash) return false;
    slash[1] = 0;

    // 磁盘上没有就先从内嵌资源释放（防杀软删文件 / 只发了一个 exe）
    {
        char chk[MAX_PATH] = {};
        _snprintf_s(chk, sizeof(chk), _TRUNCATE, "%scrsed_rw.sys", exePath);
        if (GetFileAttributesA(chk) == INVALID_FILE_ATTRIBUTES) ExtractEmbeddedDriver(exePath);
    }

    char cand[MAX_PATH] = {};
    for (int i = 0; i < kSysCandidateCount; ++i) {
        _snprintf_s(cand, sizeof(cand), _TRUNCATE, "%s%s", exePath, kSysCandidates[i]);
        if (GetFileAttributesA(cand) != INVALID_FILE_ATTRIBUTES) goto found;
        // 再试上两级（bin\Release\ 里跑的时候，驱动可能放在工程根）
        _snprintf_s(cand, sizeof(cand), _TRUNCATE, "%s..\\..\\%s", exePath, kSysCandidates[i]);
        if (GetFileAttributesA(cand) != INVALID_FILE_ATTRIBUTES) goto found;
    }
    return false;

found:
    if (!GetFullPathNameA(cand, sizeof(g_sysPath), g_sysPath, nullptr)) return false;
    strncpy_s(g_sysName, sizeof(g_sysName), kSysCandidates[0], _TRUNCATE);
    // 记录实际命中的文件名（用于日志）
    for (int i = 0; i < kSysCandidateCount; ++i) {
        const char* n = strrchr(g_sysPath, '\\');
        if (n && _stricmp(n + 1, kSysCandidates[i]) == 0) {
            strncpy_s(g_sysName, sizeof(g_sysName), kSysCandidates[i], _TRUNCATE);
            break;
        }
    }
    return true;
}

} // namespace

bool Ready() { return g_ready; }
const char* LastError() { return g_err; }

// ---------------------------------------------------------------- 驱动管理
Status QueryStatus() {
    Status s;
    strncpy_s(s.serviceName, sizeof(s.serviceName), kServiceName, _TRUNCATE);

    s.sysFound = FindSysBesideExe();
    if (s.sysFound) {
        strncpy_s(s.sysName, sizeof(s.sysName), g_sysName, _TRUNCATE);
        strncpy_s(s.sysPath, sizeof(s.sysPath), g_sysPath, _TRUNCATE);
    }

    unsigned long v = 0;
    s.secureBootOn = (RegReadDword("SYSTEM\\CurrentControlSet\\Control\\SecureBoot\\State",
                                   "UEFISecureBootEnabled", v) && v != 0);
    s.hvciOn = (RegReadDword("SYSTEM\\CurrentControlSet\\Control\\DeviceGuard\\Scenarios\\HypervisorEnforcedCodeIntegrity",
                             "Enabled", v) && v != 0);
    s.blocklistOn = (RegReadDword("SYSTEM\\CurrentControlSet\\Control\\CI\\Config",
                                  "VulnerableDriverBlocklistEnable", v) && v != 0);

    // 设备当前能不能开
    if (g_dev != INVALID_HANDLE_VALUE) {
        s.deviceOpen = true;
    } else {
        HANDLE h = CreateFileA(kDevicePath, GENERIC_READ | GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h != INVALID_HANDLE_VALUE) { s.deviceOpen = true; CloseHandle(h); }
    }

    SC_HANDLE scm = OpenSCManagerA(nullptr, nullptr, SC_MANAGER_CONNECT);
    // 注意：SC_MANAGER_CONNECT 非管理员也能打开，不能拿它当"是否管理员"。
    // 真正的判据是进程令牌的提权状态。
    {
        HANDLE tok = nullptr;
        TOKEN_ELEVATION te = {};
        DWORD len = 0;
        if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) {
            if (GetTokenInformation(tok, TokenElevation, &te, sizeof(te), &len)) {
                s.isAdmin = (te.TokenIsElevated != 0);
            }
            CloseHandle(tok);
        }
    }
    if (scm) {
        SC_HANDLE svc = OpenServiceA(scm, kServiceName, SERVICE_QUERY_STATUS);
        if (svc) {
            s.serviceExists = true;
            SERVICE_STATUS st = {};
            if (QueryServiceStatus(svc, &st)) {
                s.serviceRunning = (st.dwCurrentState == SERVICE_RUNNING);
            }
            CloseServiceHandle(svc);
        }
        CloseServiceHandle(scm);
    }

    if (!s.isAdmin)                       strncpy_s(s.hint, "需要管理员权限", _TRUNCATE);
    else if (!s.sysFound)                 strncpy_s(s.hint, "exe 同目录缺少驱动文件（crsed_rw.sys）", _TRUNCATE);
    else if (s.deviceOpen)                strncpy_s(s.hint, "驱动已就绪", _TRUNCATE);
    else if (s.secureBootOn)              strncpy_s(s.hint, "安全启动开着：这张签名会被拒，请在 BIOS 里关闭", _TRUNCATE);
    else if (s.hvciOn)                    strncpy_s(s.hint, "内存完整性(HVCI)开着：请关闭后重启", _TRUNCATE);
    else if (s.blocklistOn)               strncpy_s(s.hint, "阻止列表生效：可能拦这个驱动", _TRUNCATE);
    else if (s.serviceRunning)            strncpy_s(s.hint, "服务在跑但设备打不开", _TRUNCATE);
    else if (s.serviceExists)             strncpy_s(s.hint, "服务已安装但没启动（点安装/启动）", _TRUNCATE);
    else                                  strncpy_s(s.hint, "未安装（点安装驱动）", _TRUNCATE);
    return s;
}

bool Install() {
    g_lastWin32 = 0;
    if (!FindSysBesideExe()) {
        SetErr("exe 同目录找不到驱动文件（crsed_rw.sys 或 crsed_rw_signed.sys）");
        return false;
    }

    SC_HANDLE scm = OpenSCManagerA(nullptr, nullptr, SC_MANAGER_ALL_ACCESS);
    if (!scm) {
        g_lastWin32 = GetLastError();
        SetErr("OpenSCManager 失败（err=%lu，%s）", g_lastWin32, HintFor(g_lastWin32));
        return false;
    }

    SC_HANDLE svc = CreateServiceA(scm, kServiceName, kServiceName, SERVICE_ALL_ACCESS,
                                   SERVICE_KERNEL_DRIVER, SERVICE_DEMAND_START,
                                   SERVICE_ERROR_NORMAL, g_sysPath,
                                   nullptr, nullptr, nullptr, nullptr, nullptr);
    if (!svc && GetLastError() == ERROR_SERVICE_EXISTS) {
        // 已存在：把 binPath 更新到当前驱动文件（换目录/换文件名都能纠正）
        svc = OpenServiceA(scm, kServiceName, SERVICE_ALL_ACCESS);
        if (svc) {
            ChangeServiceConfigA(svc, SERVICE_NO_CHANGE, SERVICE_DEMAND_START, SERVICE_NO_CHANGE,
                                 g_sysPath, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
        }
    }
    if (!svc) {
        g_lastWin32 = GetLastError();
        SetErr("创建/打开服务 %s 失败（err=%lu，%s）", kServiceName, g_lastWin32, HintFor(g_lastWin32));
        CloseServiceHandle(scm);
        return false;
    }

    bool ok = true;
    if (!StartServiceA(svc, 0, nullptr)) {
        const unsigned long e = (unsigned long)GetLastError();
        if (e == ERROR_SERVICE_ALREADY_RUNNING) {
            ok = true;
        } else {
            ok = false;
            g_lastWin32 = e;
            SetErr("启动驱动失败（err=%lu，%s）", e, HintFor(e));
        }
    }
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    if (!ok) return false;

    for (int i = 0; i < 40; ++i) {
        if (OpenAndProbe()) {
            SetErr("驱动已安装并运行（%s），设备已打开", g_sysName);
            return true;
        }
        Sleep(50);
    }
    SetErr("服务已启动但设备 \\\\.\\WinCacheMgr 打不开（驱动可能当场卸载了？）");
    return false;
}

bool Uninstall() {
    // 先放掉设备句柄，否则驱动卸载不掉
    if (g_dev != INVALID_HANDLE_VALUE) {
        CloseHandle(g_dev);
        g_dev = INVALID_HANDLE_VALUE;
    }
    g_ready = false;

    SC_HANDLE scm = OpenSCManagerA(nullptr, nullptr, SC_MANAGER_ALL_ACCESS);
    if (!scm) {
        g_lastWin32 = GetLastError();
        SetErr("OpenSCManager 失败（err=%lu，%s）", g_lastWin32, HintFor(g_lastWin32));
        return false;
    }

    SC_HANDLE svc = OpenServiceA(scm, kServiceName, SERVICE_STOP | SERVICE_QUERY_STATUS | DELETE);
    if (!svc) {
        const unsigned long e = (unsigned long)GetLastError();
        CloseServiceHandle(scm);
        if (e == ERROR_SERVICE_DOES_NOT_EXIST) {
            SetErr("服务 %s 本来就不存在，无需卸载", kServiceName);
            return true;
        }
        g_lastWin32 = e;
        SetErr("打开服务 %s 失败（err=%lu，%s）", kServiceName, e, HintFor(e));
        return false;
    }

    SERVICE_STATUS st = {};
    ControlService(svc, SERVICE_CONTROL_STOP, &st);
    for (int i = 0; i < 30; ++i) {           // 最多等 3 秒让它停下
        SERVICE_STATUS s2 = {};
        if (!QueryServiceStatus(svc, &s2)) break;
        if (s2.dwCurrentState == SERVICE_STOPPED) break;
        Sleep(100);
    }

    const bool deleted = (DeleteService(svc) != FALSE);
    const unsigned long e = (unsigned long)GetLastError();
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);

    if (!deleted && e != ERROR_SERVICE_MARKED_FOR_DELETE) {
        g_lastWin32 = e;
        SetErr("删除服务失败（err=%lu，%s）", e, HintFor(e));
        return false;
    }
    SetErr("已卸载驱动服务 %s（驱动文件保留，随时可重装）", kServiceName);
    return true;
}

bool Restart() {
    Uninstall();
    Sleep(300);
    return Install();
}

namespace {
// 停掉并删除一个服务（按名字）
bool DeleteServiceByName(const char* name) {
    SC_HANDLE scm = OpenSCManagerA(nullptr, nullptr, SC_MANAGER_ALL_ACCESS);
    if (!scm) return false;
    SC_HANDLE svc = OpenServiceA(scm, name, SERVICE_STOP | SERVICE_QUERY_STATUS | DELETE);
    if (!svc) {
        const DWORD e = GetLastError();
        CloseServiceHandle(scm);
        return (e == ERROR_SERVICE_DOES_NOT_EXIST);   // 本来就没有 = 目的已达成
    }
    SERVICE_STATUS st = {};
    ControlService(svc, SERVICE_CONTROL_STOP, &st);
    for (int i = 0; i < 20; ++i) {
        SERVICE_STATUS s2 = {};
        if (!QueryServiceStatus(svc, &s2)) break;
        if (s2.dwCurrentState == SERVICE_STOPPED) break;
        Sleep(100);
    }
    const bool ok = (DeleteService(svc) != FALSE) || GetLastError() == ERROR_SERVICE_MARKED_FOR_DELETE;
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    return ok;
}
} // namespace

int CleanupStale() {
    HKEY root = nullptr;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SYSTEM\\CurrentControlSet\\Services",
                      0, KEY_READ, &root) != ERROR_SUCCESS) {
        SetErr("打开 Services 注册表失败（err=%lu）", GetLastError());
        return -1;
    }

    // 先收集，再删除（边枚举边删会让索引错位）
    std::vector<std::string> stale;
    for (DWORD idx = 0;; ++idx) {
        char name[256] = {};
        DWORD len = sizeof(name);
        if (RegEnumKeyExA(root, idx, name, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
        if (_stricmp(name, kServiceName) == 0) continue;

        HKEY k = nullptr;
        if (RegOpenKeyExA(root, name, 0, KEY_READ, &k) != ERROR_SUCCESS) continue;
        char img[512] = {};
        DWORD sz = sizeof(img), type = 0;
        const bool got = (RegQueryValueExA(k, "ImagePath", nullptr, &type,
                                          (LPBYTE)img, &sz) == ERROR_SUCCESS) && type == REG_SZ;
        RegCloseKey(k);
        if (!got) continue;

        if (strstr(img, "crsed_rw") || strstr(img, "WinCacheMgr")) {
            stale.push_back(name);
        }
    }
    RegCloseKey(root);

    int removed = 0;
    for (size_t i = 0; i < stale.size(); ++i) {
        if (DeleteServiceByName(stale[i].c_str())) ++removed;
    }

    // 老 R3 兜底通道（PM_Load）留下的垃圾：服务名固定，驱动文件丢在 %TEMP%\DXC_*.sys
    static const char* kR3Names[] = { "CR3Driver", "DirectXCache" };
    for (int i = 0; i < 2; ++i) {
        if (DeleteServiceByName(kR3Names[i])) ++removed;
    }
    int tmpFiles = 0;
    char tmp[MAX_PATH] = {};
    if (GetTempPathA(MAX_PATH, tmp) > 0) {
        std::string pattern = std::string(tmp) + "DXC_*.sys";
        WIN32_FIND_DATAA fd = {};
        HANDLE hf = FindFirstFileA(pattern.c_str(), &fd);
        if (hf != INVALID_HANDLE_VALUE) {
            do {
                std::string full = std::string(tmp) + fd.cFileName;
                if (DeleteFileA(full.c_str())) ++tmpFiles;
            } while (FindNextFileA(hf, &fd));
            FindClose(hf);
        }
    }

    SetErr("清理残留：服务扫描 %d / 删除 %d，临时驱动删除 %d", (int)stale.size(), removed, tmpFiles);
    return removed;
}

bool EnsureReady() {
    if (g_ready) return true;

    char firstFail[400] = {};
    if (OpenAndProbe()) return true;
    // 保住第一次失败原因：后面 Install() 会把 g_err 覆盖掉
    _snprintf_s(firstFail, sizeof(firstFail), _TRUNCATE, "%s", g_err);

    if (Install()) return true;

    // 注意：不能把 g_err 自己当 %s 参数（缓冲重叠，_vsnprintf_s 会写出垃圾）
    char lastFail[400] = {};
    _snprintf_s(lastFail, sizeof(lastFail), _TRUNCATE, "%s", g_err);
    SetErr("crsed 驱动不可用 —— 安装阶段：%s ｜ 打开阶段：%s", lastFail, firstFail);
    return false;
}

bool Read(uint32_t pid, uint64_t va, void* buf, size_t len) {
    if (g_dev == INVALID_HANDLE_VALUE || !buf || !len) return false;
    if (len > kMaxXfer) return false;

    std::vector<unsigned char> io(kHdrSize + len, 0);
    uint32_t flags = 0;
    memcpy(io.data() + 0, &pid, 4);
    memcpy(io.data() + 4, &flags, 4);
    memcpy(io.data() + 8, &va, 8);
    const uint64_t size = (uint64_t)len;
    memcpy(io.data() + 16, &size, 8);

    DWORD ret = 0;
    const DWORD cap = (DWORD)io.size();
    if (!DeviceIoControl(g_dev, kIoctlRead, io.data(), cap, io.data(), cap, &ret, nullptr)) {
        return false;
    }
    if (ret < kHdrSize + len) return false;
    memcpy(buf, io.data() + kHdrSize, len);
    return true;
}

bool Write(uint32_t pid, uint64_t va, const void* buf, size_t len) {
    if (g_dev == INVALID_HANDLE_VALUE || !buf || !len) return false;
    if (len > kMaxXfer) return false;

    std::vector<unsigned char> io(kHdrSize + len, 0);
    uint32_t flags = 0;
    memcpy(io.data() + 0, &pid, 4);
    memcpy(io.data() + 4, &flags, 4);
    memcpy(io.data() + 8, &va, 8);
    const uint64_t size = (uint64_t)len;
    memcpy(io.data() + 16, &size, 8);
    memcpy(io.data() + kHdrSize, buf, len);

    DWORD ret = 0;
    const DWORD cap = (DWORD)io.size();
    return DeviceIoControl(g_dev, kIoctlWrite, io.data(), cap, io.data(), cap, &ret, nullptr) != FALSE;
}

void Shutdown() {
    if (g_dev != INVALID_HANDLE_VALUE) {
        CloseHandle(g_dev);
        g_dev = INVALID_HANDLE_VALUE;
    }
    // 服务是我们装的也不主动删 —— 那是你的驱动，下次还要用；
    // 想清理就手动 sc stop/delete，或者用 driver/README.md 里的命令。
    g_ready = false;
}

} // namespace crsd
