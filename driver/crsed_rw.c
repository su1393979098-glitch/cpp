// ============================================================================
// crsed_rw.c - minimal read/write driver (WDM, x64)
//
// Two IOCTLs do the real work:
//   IOCTL_RW_READ  : read a block of virtual memory in a target process
//   IOCTL_RW_WRITE : write a block of virtual memory in a target process
//   IOCTL_RW_PING  : liveness probe (touches no process; use it right after load)
//
// Deliberately boring:
//   . no callbacks, no hooks, no hiding
//   . no CR3 page walking - just attach to the process and copy
//   . 1 MB cap per request so the kernel pool cannot be blown up
//   . every copy wrapped in SEH: a bad address returns an error, never a bugcheck
//   . zero CRT symbols (see RwCopy) so a hand-rolled cl+link can build it
//
// Console side (mem/crsed_drv.cpp) uses the full CTL_CODE values:
//   0x801 -> 0x222004    0x802 -> 0x222008    0x803 -> 0x22200C
//
// NOTE: keep this file ASCII-only. It is built on a runner whose ANSI code page
// is not UTF-8; non-ASCII bytes in comments have already bitten us once.
// ============================================================================

// ---------------------------------------------------------------- arch macro
//
// ntdef.h is:  #if defined(_AMD64_) ... #else #error "No Target Architecture"
// The WDK's MSBuild passes that macro; a hand-rolled cl invocation can lose it
// somewhere (response file, CL env var, quoting). Defining it in the source
// before any include makes C1189 impossible. _M_AMD64 / _M_X64 always exist.
#if !defined(_AMD64_) && (defined(_M_AMD64) || defined(_M_X64))
#define _AMD64_ 1
#endif

#include <ntddk.h>

#if !defined(_AMD64_) && !defined(_M_AMD64) && !defined(_M_X64)
#error "crsed_rw.c is x64 only"
#endif

// Some WDK header sets only expose this through an indirect include. A matching
// redundant declaration is legal C and saves a C2065 / implicit declaration.
NTKERNELAPI
NTSTATUS
PsLookupProcessByProcessId(
    _In_ HANDLE ProcessId,
    _Outptr_ PEPROCESS* Process
    );

// ---------------------------------------------------------------- names/codes
#define CRSED_DEVICE_NAME   L"\\Device\\WinCacheMgr"
#define CRSED_SYMLINK_NAME  L"\\DosDevices\\WinCacheMgr"

#define IOCTL_RW_READ   CTL_CODE(FILE_DEVICE_UNKNOWN, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_RW_WRITE  CTL_CODE(FILE_DEVICE_UNKNOWN, 0x802, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_RW_PING   CTL_CODE(FILE_DEVICE_UNKNOWN, 0x803, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define RW_MAX_XFER     (1024 * 1024)
#define RW_PING_MAGIC   0x52445343UL      // 'CSDR' little endian
#define RW_PING_VER     1UL

#pragma pack(push, 1)
typedef struct _RW_HDR {
    ULONG     pid;      // target process id
    ULONG     flags;    // reserved
    ULONGLONG va;       // target virtual address
    ULONGLONG size;     // byte count
} RW_HDR;               // 24 bytes, data follows

typedef struct _RW_PING {
    ULONG magic;        // expect 'CSDR'
    ULONG version;      // RW_PING_VER
    ULONG hdrSize;      // sizeof(RW_HDR) - user side must agree
    ULONG maxXfer;      // per-request cap
} RW_PING;              // 16 bytes
#pragma pack(pop)

// ---------------------------------------------------------------- apc storage
//
// KAPC_STATE is declared in <ntifs.h>, not in <ntddk.h>. But <ntddk.h> declares
// KeStackAttachProcess(PRKPROCESS, PVOID ApcState) / KeUnstackDetachProcess(PVOID)
// - the second parameter is an opaque out-buffer. KAPC_STATE is 56 bytes on x64,
// so an over-sized opaque block is enough and this file needs no ntifs.h at all.
typedef struct _RW_APC_STATE {
    ULONG_PTR Opaque[16];   // 128 bytes, comfortably >= sizeof(KAPC_STATE)
} RW_APC_STATE;

// ---------------------------------------------------------------- copy helper
//
// No RtlCopyMemory / memcpy / memmove / intrin.h:
//   . in the WDK headers RtlCopyMemory is a macro over memcpy, and a hand-rolled
//     /NODEFAULTLIB link has nothing supplying that symbol -> LNK2019;
//   . __movsb would need intrin.h;
//   . a volatile byte loop cannot be folded back into a memcpy call (volatile
//     forbids the transform), so this has exactly zero library dependencies.
// 1 MB worst case, typically a few hundred bytes per IOCTL - fast enough.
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

// ---------------------------------------------------------------- attach+copy
static NTSTATUS
CopyWithProcess(
    _In_ ULONG   Pid,
    _In_ PVOID   TargetVa,
    _Inout_ PVOID LocalBuf,
    _In_ SIZE_T  Size,
    _In_ BOOLEAN WriteToTarget
    )
{
    PEPROCESS      process = NULL;
    RW_APC_STATE   apc;
    NTSTATUS       status;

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

// ---------------------------------------------------------------- dispatch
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

    // always report a deterministic byte count, even on the error paths
    Irp->IoStatus.Information = 0;

    // ---- ping: touches no process, just reports capabilities ----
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

    // METHOD_BUFFERED: the system buffer is max(inLen,outLen); the usable length
    // is the smaller of the two (header + payload must fit in both directions).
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

// ---------------------------------------------------------------- entry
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
