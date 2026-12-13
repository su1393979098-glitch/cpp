// ============================================================================
// crsed_rw.c —— 最小读写驱动（WDM，x64）
//
// 只做两件事：
//   IOCTL_RW_READ  : 按 pid 读目标进程一块虚拟内存
//   IOCTL_RW_WRITE : 按 pid 写目标进程一块虚拟内存
//   IOCTL_RW_PING  : 探活（不碰任何进程，装完驱动先确认设备通不通）
//
// 设计上刻意保持“干净”：
//   · 不注册任何回调、不 hook 任何系统函数、不隐藏自身
//   · 不做 CR3 页走查（那是别人驱动漏洞的用法），只做正规的挂进程上下文拷贝
//   · 单次传输上限 1MB，避免把内核池吃爆
//   · 所有异常用 SEH 兜住，坏地址只会返回错误码，不会蓝屏
//   · 不引用任何 CRT 符号（见下面 RwCopy 的注释）——手工 cl+link 才编得出来
//
// 设备名为了不撞已知设备的特征，用常见缓存服务的名字（可用宏改）。
//
// 控制台侧 mem/crsed_drv.cpp 用的是 CTL_CODE 之后的完整值：
//   0x801 -> 0x222004    0x802 -> 0x222008    0x803 -> 0x22200C
// ============================================================================

// ---------------------------------------------------------------- 架构宏（必须先于任何头文件）
//
// ntdef.h 里是 `#if defined(_AMD64_) … #else #error "No Target Architecture"`。
// 这个宏平时由 WDK 的 MSBuild 传；手工 cl 只要有一环没传到位（rsp / CL 环境 / 参数转义），
// 就是 C1189。这里在源码里自己定，编译器本来就定义 _M_AMD64/_M_X64，判定可靠。
#if !defined(_AMD64_) && (defined(_M_AMD64) || defined(_M_X64))
#define _AMD64_ 1
#endif

#include <ntddk.h>

#if !defined(_AMD64_) && !defined(_M_AMD64) && !defined(_M_X64)
#error "crsed_rw.c 只支持 x64"
#endif

// PsLookupProcessByProcessId 在部分 WDK 头里只经由 ntddk.h 间接可见。
// 这里给一份与 WDK 完全一致的声明：头里已经有的话是重复但合法的声明，
// 头里没有的话正好补上，避免 C2065/隐式声明。
NTKERNELAPI
NTSTATUS
PsLookupProcessByProcessId(
    _In_ HANDLE ProcessId,
    _Outptr_ PEPROCESS* Process
    );

// ---------------------------------------------------------------- 名字 / 控制码
#define CRSED_DEVICE_NAME   L"\\Device\\WinCacheMgr"
#define CRSED_SYMLINK_NAME  L"\\DosDevices\\WinCacheMgr"

#define IOCTL_RW_READ   CTL_CODE(FILE_DEVICE_UNKNOWN, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_RW_WRITE  CTL_CODE(FILE_DEVICE_UNKNOWN, 0x802, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_RW_PING   CTL_CODE(FILE_DEVICE_UNKNOWN, 0x803, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define RW_MAX_XFER     (1024 * 1024)     // 单次最多 1MB
#define RW_PING_MAGIC   0x52445343UL      // 'CSDR'（小端）
#define RW_PING_VER     1UL

#pragma pack(push, 1)
typedef struct _RW_HDR {
    ULONG     pid;      // 目标进程 id
    ULONG     flags;    // 保留
    ULONGLONG va;       // 目标虚拟地址
    ULONGLONG size;     // 字节数
} RW_HDR;               // 24 字节，后面紧跟 size 字节的数据

typedef struct _RW_PING {
    ULONG magic;        // 期望 'CSDR'
    ULONG version;      // RW_PING_VER
    ULONG hdrSize;      // sizeof(RW_HDR)，和用户态对齐检查用
    ULONG maxXfer;      // 单次上限，用户态别超
} RW_PING;              // 16 字节
#pragma pack(pop)

// ---------------------------------------------------------------- 拷贝原语
//
// 不用 RtlCopyMemory / memcpy / memmove / intrin.h，一个外部符号都不要：
//   · WDK 头里 RtlCopyMemory 是 memcpy 的宏，手工链接 /NODEFAULTLIB 时
//     变长拷贝会变成 `call memcpy`，符号一缺就是 LNK2019；
//   · __movsb 虽然也是内建，但要多一个 intrin.h 的可见性假设。
// volatile 逐字节循环：编译器不会把它识别成 memcpy 而改回函数调用
// （volatile 语义禁止这种变换），因此可以 100% 确定不产生任何库依赖。
// 1MB 上限下这个循环足够快（每次 IOCTL 通常是几十字节到几 KB）。
//
static VOID
RwCopy(
    PVOID       Dst,
    const VOID* Src,
    SIZE_T      Len
    )
{
    volatile PUCHAR       d = (volatile PUCHAR)Dst;
    const volatile UCHAR* s = (const volatile UCHAR*)Src;
    SIZE_T                i;

    for (i = 0; i < Len; ++i) {
        d[i] = s[i];
    }
}

// ---------------------------------------------------------------- 挂进程拷贝
static NTSTATUS
CopyWithProcess(
    _In_ ULONG   Pid,
    _In_ PVOID   TargetVa,
    _Inout_ PVOID LocalBuf,
    _In_ SIZE_T  Size,
    _In_ BOOLEAN WriteToTarget
    )
{
    PEPROCESS     process = NULL;
    KAPC_STATE    apc;
    NTSTATUS      status;

    status = PsLookupProcessByProcessId((HANDLE)(ULONG_PTR)Pid, &process);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    KeStackAttachProcess(process, &apc);

    __try {
        if (WriteToTarget) {
            RwCopy(TargetVa, LocalBuf, Size);
        } else {
            RwCopy(LocalBuf, TargetVa, Size);
        }
        status = STATUS_SUCCESS;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        status = GetExceptionCode();
        if (NT_SUCCESS(status)) {
            status = STATUS_UNSUCCESSFUL;
        }
    }

    KeUnstackDetachProcess(&apc);
    ObDereferenceObject(process);
    return status;
}

// ---------------------------------------------------------------- 分发
static NTSTATUS
HandleIoCtrl(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP           Irp
    )
{
    PIO_STACK_LOCATION stack;
    ULONG              code;
    ULONG              inLen;
    ULONG              outLen;
    PVOID              buffer;
    ULONG              capacity;
    NTSTATUS           status = STATUS_INVALID_PARAMETER;

    UNREFERENCED_PARAMETER(DeviceObject);

    stack  = IoGetCurrentIrpStackLocation(Irp);
    code   = stack->Parameters.DeviceIoControl.IoControlCode;
    inLen  = stack->Parameters.DeviceIoControl.InputBufferLength;
    outLen = stack->Parameters.DeviceIoControl.OutputBufferLength;
    buffer = Irp->AssociatedIrp.SystemBuffer;

    // 出错路径也要给个确定的 0，别让用户态拿到垃圾字节数
    Irp->IoStatus.Information = 0;

    // ---- 探活：不碰进程，只回一段能力描述 ----
    if (code == IOCTL_RW_PING) {
        if (buffer != NULL && outLen >= sizeof(RW_PING)) {
            RW_PING* ping = (RW_PING*)buffer;
            ping->magic   = RW_PING_MAGIC;
            ping->version = RW_PING_VER;
            ping->hdrSize = (ULONG)sizeof(RW_HDR);
            ping->maxXfer = (ULONG)RW_MAX_XFER;
            Irp->IoStatus.Information = sizeof(RW_PING);
            status = STATUS_SUCCESS;
        } else {
            status = STATUS_BUFFER_TOO_SMALL;
        }
        goto Done;
    }

    if (code != IOCTL_RW_READ && code != IOCTL_RW_WRITE) {
        status = STATUS_INVALID_DEVICE_REQUEST;
        goto Done;
    }
    if (buffer == NULL) {
        status = STATUS_BUFFER_TOO_SMALL;
        goto Done;
    }

    // METHOD_BUFFERED：内核缓冲按 max(inLen,outLen) 分配，
    // 实际可用长度取两者较小值（读写都需要 24 字节头 + 数据）
    capacity = inLen < outLen ? inLen : outLen;

    {
        RW_HDR* hdr   = (RW_HDR*)buffer;
        SIZE_T  size  = (SIZE_T)hdr->size;
        PUCHAR  data  = (PUCHAR)buffer + sizeof(RW_HDR);
        PVOID   tgt   = (PVOID)(ULONG_PTR)hdr->va;

        if (size == 0 || size > RW_MAX_XFER) {
            status = STATUS_INVALID_BUFFER_SIZE;
            goto Done;
        }
        if (sizeof(RW_HDR) + size > capacity) {
            status = STATUS_BUFFER_TOO_SMALL;
            goto Done;
        }
        if (tgt == NULL) {
            status = STATUS_INVALID_ADDRESS;
            goto Done;
        }

        status = CopyWithProcess(hdr->pid, tgt, data, size,
                                 (code == IOCTL_RW_WRITE) ? TRUE : FALSE);
        if (NT_SUCCESS(status)) {
            Irp->IoStatus.Information = (ULONG_PTR)(sizeof(RW_HDR) + size);
        }
    }

Done:
    Irp->IoStatus.Status = status;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return status;
}

static NTSTATUS
PassThrough(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP           Irp
    )
{
    UNREFERENCED_PARAMETER(DeviceObject);
    Irp->IoStatus.Status      = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static VOID
DriverUnload(
    _In_ PDRIVER_OBJECT DriverObject
    )
{
    UNICODE_STRING symLink;

    RtlInitUnicodeString(&symLink, CRSED_SYMLINK_NAME);
    IoDeleteSymbolicLink(&symLink);

    if (DriverObject->DeviceObject) {
        IoDeleteDevice(DriverObject->DeviceObject);
    }
}

// ---------------------------------------------------------------- 入口
NTSTATUS
DriverEntry(
    _In_ PDRIVER_OBJECT  DriverObject,
    _In_ PUNICODE_STRING RegistryPath
    )
{
    NTSTATUS       status;
    UNICODE_STRING deviceName;
    UNICODE_STRING symLink;
    PDEVICE_OBJECT deviceObject = NULL;

    UNREFERENCED_PARAMETER(RegistryPath);

    RtlInitUnicodeString(&deviceName, CRSED_DEVICE_NAME);
    RtlInitUnicodeString(&symLink, CRSED_SYMLINK_NAME);

    status = IoCreateDevice(DriverObject, 0, &deviceName,
                            FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN,
                            FALSE, &deviceObject);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    deviceObject->Flags |= DO_BUFFERED_IO;
    deviceObject->Flags &= ~DO_DEVICE_INITIALIZING;

    status = IoCreateSymbolicLink(&symLink, &deviceName);
    if (!NT_SUCCESS(status)) {
        IoDeleteDevice(deviceObject);
        return status;
    }

    DriverObject->MajorFunction[IRP_MJ_CREATE]         = PassThrough;
    DriverObject->MajorFunction[IRP_MJ_CLOSE]          = PassThrough;
    DriverObject->MajorFunction[IRP_MJ_CLEANUP]        = PassThrough;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = HandleIoCtrl;
    DriverObject->DriverUnload                         = DriverUnload;

    return STATUS_SUCCESS;
}
