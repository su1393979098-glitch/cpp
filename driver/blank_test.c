// ============================================================================
// blank_test.c - "blank signed test driver"
//
// Contains no memory-reading code at all. It only:
//   1) creates \Device\BlankSigTest so you can tell it really loaded
//   2) cleans up on unload
//
// Purpose: hand THIS to a code-signing seller first, to check
//   . whether Windows accepts that certificate at all (does it load)
//   . what the anti-cheat does when a new driver appears mid-match
//   . whether the AV deletes it
// Only after those three pass is it worth having the real driver signed.
//
// NOTE: keep this file ASCII-only (same reason as crsed_rw.c).
// ============================================================================

// arch macro must come before any header - see the note in crsed_rw.c
#if !defined(_AMD64_) && (defined(_M_AMD64) || defined(_M_X64))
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
