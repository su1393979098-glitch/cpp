// ============================================================================
// crsed_rw.c 鈥斺€?鏈€灏忚鍐欓┍鍔紙WDM锛寈64锛?//
// 鍙仛涓や欢浜嬶細
//   IOCTL_RW_READ  : 鎸?pid 璇荤洰鏍囪繘绋嬩竴鍧楄櫄鎷熷唴瀛?//   IOCTL_RW_WRITE : 鎸?pid 鍐欑洰鏍囪繘绋嬩竴鍧楄櫄鎷熷唴瀛?//   IOCTL_RW_PING  : 鎺㈡椿锛堜笉纰颁换浣曡繘绋嬶紝瑁呭畬椹卞姩鍏堢‘璁よ澶囬€氫笉閫氾級
//
// 璁捐涓婂埢鎰忎繚鎸佲€滃共鍑€鈥濓細
//   路 涓嶆敞鍐屼换浣曞洖璋冦€佷笉 hook 浠讳綍绯荤粺鍑芥暟銆佷笉闅愯棌鑷韩
//   路 涓嶅仛 CR3 椤佃蛋鏌ワ紙閭ｆ槸鍒汉椹卞姩婕忔礊鐨勭敤娉曪級锛屽彧鍋氭瑙勭殑鎸傝繘绋嬩笂涓嬫枃鎷疯礉
//   路 鍗曟浼犺緭涓婇檺 1MB锛岄伩鍏嶆妸鍐呮牳姹犲悆鐖?//   路 鎵€鏈夊紓甯哥敤 SEH 鍏滀綇锛屽潖鍦板潃鍙細杩斿洖閿欒鐮侊紝涓嶄細钃濆睆
//   路 涓嶅紩鐢ㄤ换浣?CRT 绗﹀彿锛堣涓嬮潰 RwCopy 鐨勬敞閲婏級鈥斺€旀墜宸?cl+link 鎵嶇紪寰楀嚭鏉?//
// 璁惧鍚嶄负浜嗕笉鎾炲凡鐭ヨ澶囩殑鐗瑰緛锛岀敤甯歌缂撳瓨鏈嶅姟鐨勫悕瀛楋紙鍙敤瀹忔敼锛夈€?//
// 鎺у埗鍙颁晶 mem/crsed_drv.cpp 鐢ㄧ殑鏄?CTL_CODE 涔嬪悗鐨勫畬鏁村€硷細
//   0x801 -> 0x222004    0x802 -> 0x222008    0x803 -> 0x22200C
// ============================================================================

// ---------------------------------------------------------------- 鏋舵瀯瀹忥紙蹇呴』鍏堜簬浠讳綍澶存枃浠讹級
//
// ntdef.h 閲屾槸 `#if defined(_AMD64_) 鈥?#else #error "No Target Architecture"`銆?// 杩欎釜瀹忓钩鏃剁敱 WDK 鐨?MSBuild 浼狅紱鎵嬪伐 cl 鍙鏈変竴鐜病浼犲埌浣嶏紙rsp / CL 鐜 / 鍙傛暟杞箟锛夛紝
// 灏辨槸 C1189銆傝繖閲屽湪婧愮爜閲岃嚜宸卞畾锛岀紪璇戝櫒鏈潵灏卞畾涔?_M_AMD64/_M_X64锛屽垽瀹氬彲闈犮€?#if !defined(_AMD64_) && (defined(_M_AMD64) || defined(_M_X64))
#define _AMD64_ 1
#endif

#include <ntddk.h>

#if !defined(_AMD64_) && !defined(_M_AMD64) && !defined(_M_X64)
#error "crsed_rw.c 鍙敮鎸?x64"
#endif

// PsLookupProcessByProcessId 鍦ㄩ儴鍒?WDK 澶撮噷鍙粡鐢?ntddk.h 闂存帴鍙銆?// 杩欓噷缁欎竴浠戒笌 WDK 瀹屽叏涓€鑷寸殑澹版槑锛氬ご閲屽凡缁忔湁鐨勮瘽鏄噸澶嶄絾鍚堟硶鐨勫０鏄庯紝
// 澶撮噷娌℃湁鐨勮瘽姝ｅソ琛ヤ笂锛岄伩鍏?C2065/闅愬紡澹版槑銆?NTKERNELAPI
NTSTATUS
PsLookupProcessByProcessId(
    _In_ HANDLE ProcessId,
    _Outptr_ PEPROCESS* Process
    );

// ---------------------------------------------------------------- 鍚嶅瓧 / 鎺у埗鐮?#define CRSED_DEVICE_NAME   L"\\Device\\WinCacheMgr"
#define CRSED_SYMLINK_NAME  L"\\DosDevices\\WinCacheMgr"

#define IOCTL_RW_READ   CTL_CODE(FILE_DEVICE_UNKNOWN, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_RW_WRITE  CTL_CODE(FILE_DEVICE_UNKNOWN, 0x802, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_RW_PING   CTL_CODE(FILE_DEVICE_UNKNOWN, 0x803, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define RW_MAX_XFER     (1024 * 1024)     // 鍗曟鏈€澶?1MB
#define RW_PING_MAGIC   0x52445343UL      // 'CSDR'锛堝皬绔級
#define RW_PING_VER     1UL

#pragma pack(push, 1)
typedef struct _RW_HDR {
    ULONG     pid;      // 鐩爣杩涚▼ id
    ULONG     flags;    // 淇濈暀
    ULONGLONG va;       // 鐩爣铏氭嫙鍦板潃
    ULONGLONG size;     // 瀛楄妭鏁?} RW_HDR;               // 24 瀛楄妭锛屽悗闈㈢揣璺?size 瀛楄妭鐨勬暟鎹?
typedef struct _RW_PING {
    ULONG magic;        // 鏈熸湜 'CSDR'
    ULONG version;      // RW_PING_VER
    ULONG hdrSize;      // sizeof(RW_HDR)锛屽拰鐢ㄦ埛鎬佸榻愭鏌ョ敤
    ULONG maxXfer;      // 鍗曟涓婇檺锛岀敤鎴锋€佸埆瓒?} RW_PING;              // 16 瀛楄妭
#pragma pack(pop)

// ---------------------------------------------------------------- 鎷疯礉鍘熻
//
// 涓嶇敤 RtlCopyMemory / memcpy / memmove / intrin.h锛屼竴涓閮ㄧ鍙烽兘涓嶈锛?//   路 WDK 澶撮噷 RtlCopyMemory 鏄?memcpy 鐨勫畯锛屾墜宸ラ摼鎺?/NODEFAULTLIB 鏃?//     鍙橀暱鎷疯礉浼氬彉鎴?`call memcpy`锛岀鍙蜂竴缂哄氨鏄?LNK2019锛?//   路 __movsb 铏界劧涔熸槸鍐呭缓锛屼絾瑕佸涓€涓?intrin.h 鐨勫彲瑙佹€у亣璁俱€?// volatile 閫愬瓧鑺傚惊鐜細缂栬瘧鍣ㄤ笉浼氭妸瀹冭瘑鍒垚 memcpy 鑰屾敼鍥炲嚱鏁拌皟鐢?// 锛坴olatile 璇箟绂佹杩欑鍙樻崲锛夛紝鍥犳鍙互 100% 纭畾涓嶄骇鐢熶换浣曞簱渚濊禆銆?// 1MB 涓婇檺涓嬭繖涓惊鐜冻澶熷揩锛堟瘡娆?IOCTL 閫氬父鏄嚑鍗佸瓧鑺傚埌鍑?KB锛夈€?//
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

// ---------------------------------------------------------------- 鎸傝繘绋嬫嫹璐?static NTSTATUS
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

// ---------------------------------------------------------------- 鍒嗗彂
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

    // 鍑洪敊璺緞涔熻缁欎釜纭畾鐨?0锛屽埆璁╃敤鎴锋€佹嬁鍒板瀮鍦惧瓧鑺傛暟
    Irp->IoStatus.Information = 0;

    // ---- 鎺㈡椿锛氫笉纰拌繘绋嬶紝鍙洖涓€娈佃兘鍔涙弿杩?----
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

    // METHOD_BUFFERED锛氬唴鏍哥紦鍐叉寜 max(inLen,outLen) 鍒嗛厤锛?    // 瀹為檯鍙敤闀垮害鍙栦袱鑰呰緝灏忓€硷紙璇诲啓閮介渶瑕?24 瀛楄妭澶?+ 鏁版嵁锛?    capacity = inLen < outLen ? inLen : outLen;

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

// ---------------------------------------------------------------- 鍏ュ彛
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
