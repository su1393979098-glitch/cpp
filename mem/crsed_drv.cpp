#include "crsed_drv.h"

#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <vector>

namespace crsd {
namespace {

// CTL_CODE(FILE_DEVICE_UNKNOWN=0x22, 0x801/0x802/0x803, METHOD_BUFFERED=0, FILE_ANY_ACCESS=0)
constexpr DWORD kIoctlRead  = 0x222004;
constexpr DWORD kIoctlWrite = 0x222008;
constexpr DWORD kIoctlPing  = 0x22200C;      // 0x803锛氬彧鍥炶兘鍔涙弿杩帮紝涓嶇浠讳綍杩涚▼
constexpr DWORD kPingMagic  = 0x52445343;    // 'CSDR'

constexpr size_t kHdrSize   = 24;            // { u32 pid; u32 flags; u64 va; u64 size }
constexpr size_t kMaxXfer   = 1024 * 1024;   // 鍜岄┍鍔ㄩ噷鐨?RW_MAX_XFER 瀵归綈
constexpr const char* kDevicePath = "\\\\.\\WinCacheMgr";
constexpr const char* kSysName    = "crsed_rw.sys";

HANDLE g_dev = INVALID_HANDLE_VALUE;
bool   g_ready = false;
char   g_err[400] = "鏈垵濮嬪寲";
char   g_serviceName[64] = { 0 };
char   g_sysPath[260] = { 0 };
bool   g_installedByUs = false;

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

// 鎺㈡椿锛?x803 鍙洖鑳藉姏鎻忚堪銆傛棫椹卞姩娌℃湁杩欎釜 IOCTL锛屽け璐ヤ笉褰撹嚧鍛介敊璇€?bool PingDevice(char* detail, size_t detailSize) {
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

// 鎵撳紑璁惧 + 鎺㈡椿锛屾垚鍔熷嵆鏍囪 ready
bool OpenAndProbe() {
    if (!OpenDevice()) return false;
    g_ready = true;

    char detail[96] = {};
    if (PingDevice(detail, sizeof(detail))) {
        SetErr("crsed 椹卞姩灏辩华锛?s锛夛紝IOCTL 鎺㈡椿 OK锛?s锛?, kDevicePath, detail);
    } else {
        SetErr("crsed 椹卞姩灏辩华锛?s锛夛紝0x803 鎺㈡椿鏃犲搷搴旓紙鏃х増椹卞姩/璁惧鍚嶄笉绗︼紝璇诲啓 0x801/0x802 涓嶅彈褰卞搷锛?, kDevicePath);
    }
    return true;
}

// exe 鍚岀洰褰曚笅鎵?crsed_rw.sys
bool FindSysBesideExe() {
    char exePath[MAX_PATH] = {};
    if (!GetModuleFileNameA(nullptr, exePath, MAX_PATH)) return false;
    char* slash = strrchr(exePath, '\\');
    if (!slash) return false;
    slash[1] = 0;

    char cand[MAX_PATH] = {};
    _snprintf_s(cand, sizeof(cand), _TRUNCATE, "%s%s", exePath, kSysName);
    if (GetFileAttributesA(cand) == INVALID_FILE_ATTRIBUTES) {
        // 鍐嶈瘯涓婁竴绾э紙bin\Release\ 璺戠殑鏃跺€欙紝椹卞姩鍙兘鏀惧湪宸ョ▼鏍癸級
        _snprintf_s(cand, sizeof(cand), _TRUNCATE, "%s..\\..\\%s", exePath, kSysName);
        if (GetFileAttributesA(cand) == INVALID_FILE_ATTRIBUTES) return false;
    }
    if (!GetFullPathNameA(cand, sizeof(g_sysPath), g_sysPath, nullptr)) return false;
    return true;
}

bool InstallService() {
    if (!g_sysPath[0] && !FindSysBesideExe()) {
        SetErr("鎵撲笉寮€璁惧 %s锛屼篃娌″湪 exe 鏃佽竟鎵惧埌 %s", kDevicePath, kSysName);
        return false;
    }

    const DWORD tick = GetTickCount();
    _snprintf_s(g_serviceName, sizeof(g_serviceName), _TRUNCATE, "CrsedRw%04lX", tick & 0xFFFF);

    SC_HANDLE scm = OpenSCManagerA(nullptr, nullptr, SC_MANAGER_CREATE_SERVICE);
    if (!scm) {
        SetErr("OpenSCManager 澶辫触锛堜笉鏄鐞嗗憳锛焑rr=%lu锛?, GetLastError());
        return false;
    }

    SC_HANDLE svc = CreateServiceA(scm, g_serviceName, g_serviceName, SERVICE_ALL_ACCESS,
                                   SERVICE_KERNEL_DRIVER, SERVICE_DEMAND_START,
                                   SERVICE_ERROR_IGNORE, g_sysPath,
                                   nullptr, nullptr, nullptr, nullptr, nullptr);
    bool ok = false;
    if (svc) {
        if (StartServiceA(svc, 0, nullptr)) ok = true;
        else if (GetLastError() == ERROR_SERVICE_ALREADY_RUNNING) ok = true;
        CloseServiceHandle(svc);
    } else {
        SetErr("CreateService 澶辫触 (err=%lu)锛岄┍鍔ㄦ枃浠? %s", GetLastError(), g_sysPath);
    }
    CloseServiceHandle(scm);

    if (!ok) {
        // 璧蜂笉鏉ュ氨娓呮帀鏈嶅姟锛屽埆鐣欏瀮鍦?        SC_HANDLE scm2 = OpenSCManagerA(nullptr, nullptr, SC_MANAGER_CONNECT);
        if (scm2) {
            SC_HANDLE s2 = OpenServiceA(scm2, g_serviceName, DELETE);
            if (s2) { DeleteService(s2); CloseServiceHandle(s2); }
            CloseServiceHandle(scm2);
        }
        return false;
    }

    g_installedByUs = true;
    return true;
}

} // namespace

bool Ready() { return g_ready; }
const char* LastError() { return g_err; }

Info GetInfo() {
    Info i;
    i.deviceOpen = (g_dev != INVALID_HANDLE_VALUE);
    i.installedService = g_installedByUs;
    strncpy_s(i.serviceName, g_serviceName[0] ? g_serviceName : "CrsedRw", _TRUNCATE);
    strncpy_s(i.sysPath, g_sysPath, _TRUNCATE);
    return i;
}

bool EnsureReady() {
    if (g_ready) return true;

    char firstFail[400] = {};
    if (OpenAndProbe()) return true;
    // 淇濅綇绗竴娆″け璐ュ師鍥狅細鍚庨潰 InstallService 浼氭妸 g_err 瑕嗙洊鎺?    _snprintf_s(firstFail, sizeof(firstFail), _TRUNCATE, "%s", g_err);

    if (InstallService()) {
        for (int i = 0; i < 40; ++i) {
            if (OpenAndProbe()) {
                SetErr("crsed 椹卞姩鏈嶅姟宸插惎鍔紙%s锛夛紝璁惧 \\.\\WinCacheMgr 宸叉墦寮€", g_serviceName);
                return true;
            }
            Sleep(50);
        }
    }

    // 娉ㄦ剰锛氫笉鑳芥妸 g_err 鑷繁褰?%s 鍙傛暟锛堢紦鍐查噸鍙狅紝_vsnprintf_s 浼氬啓鍑哄瀮鍦撅級
    char lastFail[400] = {};
    _snprintf_s(lastFail, sizeof(lastFail), _TRUNCATE, "%s", g_err);
    SetErr("crsed 椹卞姩涓嶅彲鐢紙绛惧悕娌¤繃 / 娌″紑 testsigning / 鏂囦欢涓嶅湪 exe 鍚岀洰褰曪級"
           " 鈥斺€?瀹夎闃舵锛?s 锝?鎵撳紑闃舵锛?s", lastFail, firstFail);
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
    // 鏈嶅姟鏄垜浠鐨勪篃涓嶄富鍔ㄥ垹 鈥斺€?閭ｆ槸浣犵殑椹卞姩锛屼笅娆¤繕瑕佺敤锛?    // 鎯虫竻鐞嗗氨鎵嬪姩 sc stop/delete锛屾垨鑰呯敤 driver/README.md 閲岀殑鍛戒护銆?    g_ready = false;
}

} // namespace crsd
