// AnchorFilter_safe.c — v6 最小安全版：只加载、不挂载、无线程
// 用途：二分定位蓝屏 —— 先确认"驱动框架本身（DriverEntry + 控制设备 + 分发）"加载不崩。
#include <ntddk.h>
#include <ntifs.h>

#define IOCTL_ANCHOR_QUERY 0x00222000UL
#define ANCHOR_MAGIC 0x48434E41UL

typedef struct _ANCHOR_STATS {
    ULONG AttachCount;
    ULONG DenyCount;
    ULONG ProtectedCount;
    ULONG TotalCreate;
    ULONG TotalSetInfo;
    ULONG Magic;
} ANCHOR_STATS, *PANCHOR_STATS;

static PDEVICE_OBJECT g_ControlDevice = NULL;

NTSTATUS FilterPassThrough(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PIO_STACK_LOCATION isp = IoGetCurrentIrpStackLocation(Irp);

    if (DeviceObject == g_ControlDevice) {
        if (isp->Parameters.DeviceIoControl.IoControlCode == IOCTL_ANCHOR_QUERY) {
            ANCHOR_STATS stats;
            stats.AttachCount = 0;
            stats.DenyCount = 0;
            stats.ProtectedCount = 0;
            stats.TotalCreate = 0;
            stats.TotalSetInfo = 0;
            stats.Magic = ANCHOR_MAGIC;
            if (isp->Parameters.DeviceIoControl.OutputBufferLength >= sizeof(ANCHOR_STATS)) {
                RtlCopyMemory(Irp->AssociatedIrp.SystemBuffer, &stats, sizeof(ANCHOR_STATS));
                Irp->IoStatus.Information = sizeof(ANCHOR_STATS);
                Irp->IoStatus.Status = STATUS_SUCCESS;
            } else {
                Irp->IoStatus.Information = 0;
                Irp->IoStatus.Status = STATUS_BUFFER_TOO_SMALL;
            }
        } else {
            Irp->IoStatus.Information = 0;
            Irp->IoStatus.Status = STATUS_INVALID_DEVICE_REQUEST;
        }
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return Irp->IoStatus.Status;
    }

    Irp->IoStatus.Status = STATUS_INVALID_DEVICE_REQUEST;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_INVALID_DEVICE_REQUEST;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    ULONG i;
    UNICODE_STRING ctrlName, ctrlSym;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(RegistryPath);

    for (i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++)
        DriverObject->MajorFunction[i] = FilterPassThrough;
    DriverObject->DriverUnload = NULL;

    RtlInitUnicodeString(&ctrlName, L"\\Device\\AnchorFilter");
    RtlInitUnicodeString(&ctrlSym, L"\\DosDevices\\AnchorFilter");
    status = IoCreateDevice(DriverObject, 0, &ctrlName,
                            FILE_DEVICE_UNKNOWN, 0, FALSE, &g_ControlDevice);
    if (NT_SUCCESS(status)) {
        IoCreateSymbolicLink(&ctrlSym, &ctrlName);
    } else {
        g_ControlDevice = NULL;
    }

    DbgPrint("[AnchorFilterSafe] loaded (no attach, no thread)\n");
    return STATUS_SUCCESS;
}
