// ============================================================================
// blank_test.c 鈥斺€?鈥滅┖鐧界鍚嶆祴璇曢┍鍔ㄢ€?//
// 杩欎釜鏂囦欢閲?*娌℃湁浠讳綍璇诲啓鍐呭瓨鐨勪唬鐮?*锛屽彧鍋氾細
//   1) 寤轰竴涓澶?\Device\BlankSigTest锛屾柟渚跨‘璁ゅ畠鐪熺殑鍔犺浇浜?//   2) 鍗歌浇鏃舵竻鐞嗗共鍑€
//
// 鐢ㄩ€旓細鎷垮鏂圭殑璇佷功绛捐繖涓枃浠讹紝鍏堥獙璇?//   路 Windows 璁や笉璁よ繖寮犺瘉涔︼紙鑳戒笉鑳藉姞杞斤級
//   路 BE 鍦ㄦ瘮璧涙湡闂寸湅鍒扳€滄柊椹卞姩鍔犺浇鈥濅細鏈変粈涔堝弽搴?//   路 鏉€杞細涓嶄細鐩存帴鏉€
// 楠屽畬鍐嶅喅瀹氳涓嶈鎶婄湡姝ｇ殑 crsed_rw.sys 浜ょ粰瀵规柟绛俱€?//
// 瀵规柟绛惧畬鎶婃枃浠跺彂鍥炴潵锛屽厛瀵?SHA256 鈥斺€?鍜屼綘鍙戝嚭鍘荤殑閭ｄ唤涓嶄竴鏍峰氨鍒敤銆?// ============================================================================

// 鏋舵瀯瀹忓繀椤诲厛浜庝换浣曞ご鏂囦欢锛歯tdef.h 闈?_AMD64_ 鍒ゆ柇鐩爣鏋舵瀯锛?// 鎵嬪伐 cl 鍙鏈変竴鐜病鎶?/D_AMD64_ 浼犲埌灏辨槸 C1189銆?#if !defined(_AMD64_) && (defined(_M_AMD64) || defined(_M_X64))
#define _AMD64_ 1
#endif

#include <ntddk.h>

#define BLANK_DEVICE_NAME  L"\\Device\\BlankSigTest"
#define BLANK_SYMLINK_NAME L"\\DosDevices\\BlankSigTest"

static NTSTATUS
DispatchNothing(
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
BlankUnload(
    _In_ PDRIVER_OBJECT DriverObject
    )
{
    UNICODE_STRING symLink;

    RtlInitUnicodeString(&symLink, BLANK_SYMLINK_NAME);
    IoDeleteSymbolicLink(&symLink);

    if (DriverObject->DeviceObject) {
        IoDeleteDevice(DriverObject->DeviceObject);
    }
}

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

    RtlInitUnicodeString(&deviceName, BLANK_DEVICE_NAME);
    RtlInitUnicodeString(&symLink, BLANK_SYMLINK_NAME);

    status = IoCreateDevice(DriverObject, 0, &deviceName,
                            FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN,
                            FALSE, &deviceObject);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    deviceObject->Flags &= ~DO_DEVICE_INITIALIZING;

    status = IoCreateSymbolicLink(&symLink, &deviceName);
    if (!NT_SUCCESS(status)) {
        IoDeleteDevice(deviceObject);
        return status;
    }

    DriverObject->MajorFunction[IRP_MJ_CREATE]         = DispatchNothing;
    DriverObject->MajorFunction[IRP_MJ_CLOSE]          = DispatchNothing;
    DriverObject->MajorFunction[IRP_MJ_CLEANUP]        = DispatchNothing;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = DispatchNothing;
    DriverObject->DriverUnload                         = BlankUnload;

    return STATUS_SUCCESS;
}
