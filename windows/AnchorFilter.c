// AnchorFilter.c — 内核级文件删除/改名拦截驱动 (v4)
// 在 IRP 层拒绝删除与重命名受保护文件（锚点.dat），连内核删除、占用删除、
// POSIX 语义删除、IO_IGNORE_SHARE_ACCESS_CHECK 都无法绕开，因为所有文件
// 删除/改名最终都要经过文件系统卷设备栈上的 IRP，而本驱动挂在卷设备栈顶部。
//
// v2 关键修复：FILE_OBJECT.FileName 只在 IRP_MJ_CREATE 期间有效，文件打开后
// 的 SET_INFORMATION（删除/改名）阶段它通常是空串。因此改为在 CREATE 时把
// 受保护文件的 FILE_OBJECT 指针缓存进表，SET_INFORMATION 时按指针查表拦截，
// 彻底绕开 FileName 在后续 IRP 中失效的经典陷阱。
//
// 构建 (MinGW-w64 + mingw ddk 头):
//   x86_64-w64-mingw32-gcc -m64 -shared -nostdlib \
//     -Wl,--subsystem,native -Wl,--entry,DriverEntry \
//     -Wl,--image-base,0x140000000 -Wl,--nxcompat -Wl,--dynamicbase \
//     -D_WIN32_WINNT=0x0601 -DNTDDI_VERSION=0x06010000 \
//     -I C:/msys64/ucrt64/include/ddk \
//     -o AnchorFilter.sys AnchorFilter.c libntoskrnl.a

#include <ntddk.h>
#include <ntifs.h>

// 受保护文件名（仅匹配最终路径分量，大小写不敏感）
#define PROTECTED_NAME L"锚点.dat"

#define POOL_TAG 'flrA'

// 受保护 FileObject 缓存表容量（同时打开该文件的句柄数上限，锚点文件远够用）
#define MAX_PROTECTED 256

// 诊断 IOCTL：查询挂载数 / 拦截数 / 缓存数
// CTL_CODE(FILE_DEVICE_UNKNOWN=0x22, 0x800, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_ANCHOR_QUERY 0x00222000UL
#define ANCHOR_MAGIC 0x48434E41UL  // 'ANCH'

typedef struct _FILTER_EXTENSION {
    PDEVICE_OBJECT  FilterDevice;   // 我们创建的过滤设备对象
    PDEVICE_OBJECT  LowerDevice;    // 下层设备（卷栈顶部）
    volatile LONG   Detached;       // 防止重复分离
} FILTER_EXTENSION, *PFILTER_EXTENSION;

typedef struct _ANCHOR_STATS {
    ULONG AttachCount;     // 成功挂接的卷数
    ULONG DenyCount;       // 成功拦截的次数
    ULONG ProtectedCount;  // 当前缓存的受保护 FileObject 数
    ULONG TotalCreate;     // IRP_MJ_CREATE 总调用次数（诊断：0=未挂上文件栈）
    ULONG TotalSetInfo;    // IRP_MJ_SET_INFORMATION 总调用次数
    ULONG Magic;           // 'ANCH'，用于校验驱动在线
} ANCHOR_STATS, *PANCHOR_STATS;

static PDRIVER_OBJECT g_DriverObject = NULL;
static UNICODE_STRING g_TargetName;    // 受保护文件名
static PDEVICE_OBJECT g_ControlDevice = NULL; // 诊断控制设备

// 受保护 FileObject 表 + 自旋锁
static PFILE_OBJECT g_Protected[MAX_PROTECTED];
static KSPIN_LOCK    g_ProtectedLock;
static volatile LONG g_ProtectedCount = 0;
static volatile LONG g_AttachCount = 0;
static volatile LONG g_DenyCount = 0;
static volatile LONG g_TotalCreate = 0;
static volatile LONG g_TotalSetInfo = 0;

// ---------- 前向声明 ----------
DRIVER_INITIALIZE DriverEntry;
VOID FsChangeCallback(PDEVICE_OBJECT DeviceObject, BOOLEAN FsActive);
NTSTATUS AttachToVolume(PDEVICE_OBJECT BaseDevice);
VOID EnumerateDriveLetterVolumes(void);

DRIVER_DISPATCH FilterCreate;
DRIVER_DISPATCH FilterSetInformation;
DRIVER_DISPATCH FilterCleanup;
DRIVER_DISPATCH FilterIoControl;
DRIVER_DISPATCH FilterPassThrough;
DRIVER_DISPATCH FilterPower;
DRIVER_DISPATCH FilterPnp;
IO_COMPLETION_ROUTINE FilterRemoveCompletion;

// ---------- 名称匹配 ----------

// 判断路径的最终分量是否等于受保护文件名（大小写不敏感）
static BOOLEAN FileNameMatchesTarget(PCUNICODE_STRING Name)
{
    LONG len, i;
    PWCHAR p;
    USHORT compChars;
    UNICODE_STRING comp;

    if (Name == NULL || Name->Length == 0 || Name->Buffer == NULL)
        return FALSE;

    p = Name->Buffer;
    len = (LONG)(Name->Length / sizeof(WCHAR));

    i = len - 1;
    while (i >= 0 && p[i] != L'\\')
        i--;

    compChars = (USHORT)(len - 1 - i);
    comp.Buffer = p + i + 1;
    comp.Length = compChars * sizeof(WCHAR);
    comp.MaximumLength = comp.Length;

    return RtlEqualUnicodeString(&comp, &g_TargetName, TRUE);
}

// 判断 FileInformationClass 是否属于删除或改名类
static BOOLEAN IsDispositionOrRename(ULONG FileInformationClass)
{
    return FileInformationClass == FileRenameInformation ||
           FileInformationClass == FileDispositionInformation ||
           FileInformationClass == FileRenameInformationBypassAccessCheck ||
           FileInformationClass == FileDispositionInformationEx ||
           FileInformationClass == FileRenameInformationEx ||
           FileInformationClass == FileRenameInformationExBypassAccessCheck;
}

// ---------- 受保护 FileObject 表 ----------

static void ProtectedAdd(PFILE_OBJECT fo)
{
    KIRQL irql;
    ULONG i;

    if (fo == NULL)
        return;

    KeAcquireSpinLock(&g_ProtectedLock, &irql);
    for (i = 0; i < MAX_PROTECTED; i++) {
        if (g_Protected[i] == fo) {
            KeReleaseSpinLock(&g_ProtectedLock, irql);
            return; // 已存在
        }
    }
    for (i = 0; i < MAX_PROTECTED; i++) {
        if (g_Protected[i] == NULL) {
            g_Protected[i] = fo;
            InterlockedIncrement(&g_ProtectedCount);
            break;
        }
    }
    KeReleaseSpinLock(&g_ProtectedLock, irql);
}

static BOOLEAN ProtectedContains(PFILE_OBJECT fo)
{
    KIRQL irql;
    ULONG i;
    BOOLEAN found = FALSE;

    if (fo == NULL)
        return FALSE;

    KeAcquireSpinLock(&g_ProtectedLock, &irql);
    for (i = 0; i < MAX_PROTECTED; i++) {
        if (g_Protected[i] == fo) {
            found = TRUE;
            break;
        }
    }
    KeReleaseSpinLock(&g_ProtectedLock, irql);
    return found;
}

static void ProtectedRemove(PFILE_OBJECT fo)
{
    KIRQL irql;
    ULONG i;

    if (fo == NULL)
        return;

    KeAcquireSpinLock(&g_ProtectedLock, &irql);
    for (i = 0; i < MAX_PROTECTED; i++) {
        if (g_Protected[i] == fo) {
            g_Protected[i] = NULL;
            InterlockedDecrement(&g_ProtectedCount);
            break;
        }
    }
    KeReleaseSpinLock(&g_ProtectedLock, irql);
}

// ---------- IRP 分发 ----------

NTSTATUS FilterCreate(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PIO_STACK_LOCATION isp = IoGetCurrentIrpStackLocation(Irp);
    PFILTER_EXTENSION ext;
    BOOLEAN matches;

    // 控制设备：允许打开，供用户态查询诊断信息
    if (DeviceObject == g_ControlDevice) {
        Irp->IoStatus.Status = STATUS_SUCCESS;
        Irp->IoStatus.Information = FILE_OPENED;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_SUCCESS;
    }

    ext = (PFILTER_EXTENSION)DeviceObject->DeviceExtension;
    if (ext == NULL || ext->LowerDevice == NULL) {
        Irp->IoStatus.Status = STATUS_INVALID_DEVICE_REQUEST;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_INVALID_DEVICE_REQUEST;
    }

    InterlockedIncrement(&g_TotalCreate);

    // CREATE 阶段 FileObject->FileName 有效，据此判断是否受保护文件。
    // 部分内核发起/特殊的 CREATE IRP 可能没有 FileObject，必须判空，
    // 否则 &NULL->FileName 是野指针，内核访问即 0xC0000005 蓝屏。
    if (isp->FileObject != NULL)
        matches = FileNameMatchesTarget(&isp->FileObject->FileName);
    else
        matches = FALSE;

    // 拒绝以 FILE_DELETE_ON_CLOSE 打开受保护文件（NtDeleteFile / CreateFile+DELETE_ON_CLOSE）
    if (matches && (isp->Parameters.Create.Options & FILE_DELETE_ON_CLOSE)) {
        InterlockedIncrement(&g_DenyCount);
        DbgPrint("[AnchorFilter] deny DELETE_ON_CLOSE: %wZ\n", &isp->FileObject->FileName);
        Irp->IoStatus.Status = STATUS_ACCESS_DENIED;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_ACCESS_DENIED;
    }

    // 缓存受保护文件的 FileObject：后续 SET_INFORMATION 按指针拦截，
    // 因为文件打开后 FileObject->FileName 已失效（为空）。
    if (matches)
        ProtectedAdd(isp->FileObject);

    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(ext->LowerDevice, Irp);
}

NTSTATUS FilterSetInformation(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PIO_STACK_LOCATION isp = IoGetCurrentIrpStackLocation(Irp);
    PFILTER_EXTENSION ext;

    if (DeviceObject == g_ControlDevice) {
        Irp->IoStatus.Status = STATUS_INVALID_DEVICE_REQUEST;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_INVALID_DEVICE_REQUEST;
    }

    ext = (PFILTER_EXTENSION)DeviceObject->DeviceExtension;
    if (ext == NULL || ext->LowerDevice == NULL) {
        Irp->IoStatus.Status = STATUS_INVALID_DEVICE_REQUEST;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_INVALID_DEVICE_REQUEST;
    }

    InterlockedIncrement(&g_TotalSetInfo);

    if (IsDispositionOrRename(isp->Parameters.SetFile.FileInformationClass)) {
        // 按 FileObject 指针查表（主要），并兜底用 FileName 判断。
        // FileObject 可能为 NULL（部分内核路径），必须先判空再解引用，
        // 否则 &NULL->FileName 是野指针，内核访问即 0xC0000005 蓝屏。
        if (isp->FileObject != NULL &&
            (ProtectedContains(isp->FileObject) ||
             FileNameMatchesTarget(&isp->FileObject->FileName))) {
            InterlockedIncrement(&g_DenyCount);
            DbgPrint("[AnchorFilter] deny disposition/rename class=%lu fileobj=%p\n",
                     (ULONG)isp->Parameters.SetFile.FileInformationClass,
                     isp->FileObject);
            Irp->IoStatus.Status = STATUS_ACCESS_DENIED;
            Irp->IoStatus.Information = 0;
            IoCompleteRequest(Irp, IO_NO_INCREMENT);
            return STATUS_ACCESS_DENIED;
        }
    }

    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(ext->LowerDevice, Irp);
}

// IRP_MJ_CLEANUP / IRP_MJ_CLOSE：从句柄关闭时移除受保护 FileObject，
// 防止 FileObject 释放/复用后留下悬垂指针导致误拦截。
NTSTATUS FilterCleanup(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PIO_STACK_LOCATION isp = IoGetCurrentIrpStackLocation(Irp);
    PFILTER_EXTENSION ext;

    if (DeviceObject == g_ControlDevice) {
        Irp->IoStatus.Status = STATUS_SUCCESS;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_SUCCESS;
    }

    ext = (PFILTER_EXTENSION)DeviceObject->DeviceExtension;
    if (ext == NULL || ext->LowerDevice == NULL) {
        Irp->IoStatus.Status = STATUS_INVALID_DEVICE_REQUEST;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_INVALID_DEVICE_REQUEST;
    }

    if (isp->FileObject != NULL)
        ProtectedRemove(isp->FileObject);

    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(ext->LowerDevice, Irp);
}

NTSTATUS FilterIoControl(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PIO_STACK_LOCATION isp = IoGetCurrentIrpStackLocation(Irp);
    PFILTER_EXTENSION ext;

    // 只处理诊断控制设备的查询 IOCTL
    if (DeviceObject == g_ControlDevice) {
        if (isp->Parameters.DeviceIoControl.IoControlCode == IOCTL_ANCHOR_QUERY) {
            ANCHOR_STATS stats;
            stats.AttachCount = (ULONG)g_AttachCount;
            stats.DenyCount = (ULONG)g_DenyCount;
            stats.ProtectedCount = (ULONG)g_ProtectedCount;
            stats.TotalCreate = (ULONG)g_TotalCreate;
            stats.TotalSetInfo = (ULONG)g_TotalSetInfo;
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

    // 过滤设备：透传
    ext = (PFILTER_EXTENSION)DeviceObject->DeviceExtension;
    if (ext == NULL || ext->LowerDevice == NULL) {
        Irp->IoStatus.Status = STATUS_INVALID_DEVICE_REQUEST;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_INVALID_DEVICE_REQUEST;
    }
    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(ext->LowerDevice, Irp);
}

NTSTATUS FilterPassThrough(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PFILTER_EXTENSION ext;

    if (DeviceObject == g_ControlDevice) {
        Irp->IoStatus.Status = STATUS_INVALID_DEVICE_REQUEST;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_INVALID_DEVICE_REQUEST;
    }

    ext = (PFILTER_EXTENSION)DeviceObject->DeviceExtension;
    if (ext == NULL || ext->LowerDevice == NULL) {
        Irp->IoStatus.Status = STATUS_INVALID_DEVICE_REQUEST;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_INVALID_DEVICE_REQUEST;
    }
    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(ext->LowerDevice, Irp);
}

NTSTATUS FilterPower(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PFILTER_EXTENSION ext;

    if (DeviceObject == g_ControlDevice) {
        PoStartNextPowerIrp(Irp);
        Irp->IoStatus.Status = STATUS_SUCCESS;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_SUCCESS;
    }

    ext = (PFILTER_EXTENSION)DeviceObject->DeviceExtension;
    if (ext == NULL || ext->LowerDevice == NULL) {
        PoStartNextPowerIrp(Irp);
        Irp->IoStatus.Status = STATUS_INVALID_DEVICE_REQUEST;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_INVALID_DEVICE_REQUEST;
    }
    PoStartNextPowerIrp(Irp);
    IoSkipCurrentIrpStackLocation(Irp);
    return PoCallDriver(ext->LowerDevice, Irp);
}

NTSTATUS FilterPnp(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PIO_STACK_LOCATION isp = IoGetCurrentIrpStackLocation(Irp);
    PFILTER_EXTENSION ext;

    if (DeviceObject == g_ControlDevice) {
        Irp->IoStatus.Status = STATUS_SUCCESS;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_SUCCESS;
    }

    ext = (PFILTER_EXTENSION)DeviceObject->DeviceExtension;
    if (ext == NULL || ext->LowerDevice == NULL) {
        Irp->IoStatus.Status = STATUS_INVALID_DEVICE_REQUEST;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_INVALID_DEVICE_REQUEST;
    }

    if (isp->MinorFunction == IRP_MN_REMOVE_DEVICE) {
        IoCopyCurrentIrpStackLocationToNext(Irp);
        IoSetCompletionRoutine(Irp, FilterRemoveCompletion, ext, TRUE, TRUE, TRUE);
        return IoCallDriver(ext->LowerDevice, Irp);
    }

    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(ext->LowerDevice, Irp);
}

NTSTATUS FilterRemoveCompletion(PDEVICE_OBJECT DeviceObject, PIRP Irp, PVOID Context)
{
    PFILTER_EXTENSION ext = (PFILTER_EXTENSION)Context;

    if (Irp->PendingReturned)
        IoMarkIrpPending(Irp);

    if (InterlockedExchange(&ext->Detached, 1) == 0) {
        if (ext->LowerDevice != NULL)
            IoDetachDevice(ext->LowerDevice);
        if (ext->FilterDevice != NULL)
            IoDeleteDevice(ext->FilterDevice);
    }
    return STATUS_SUCCESS;
}

// ---------- 挂载 / 分离 ----------

NTSTATUS AttachToVolume(PDEVICE_OBJECT BaseDevice)
{
    PDEVICE_OBJECT filter = NULL;
    PDEVICE_OBJECT lower = NULL;
    PDEVICE_OBJECT cur;
    PFILTER_EXTENSION ext;
    NTSTATUS status;

    if (BaseDevice == NULL)
        return STATUS_NO_SUCH_DEVICE;

    // 幂等检查：遍历 AttachedDevice 链，若已有本驱动设备则跳过
    for (cur = BaseDevice->AttachedDevice; cur != NULL; cur = cur->AttachedDevice) {
        if (cur->DriverObject == g_DriverObject)
            return STATUS_SUCCESS;
    }

    status = IoCreateDevice(g_DriverObject, sizeof(FILTER_EXTENSION), NULL,
                            BaseDevice->DeviceType, 0, FALSE, &filter);
    if (!NT_SUCCESS(status))
        return status;

    filter->Flags |= BaseDevice->Flags & (DO_DIRECT_IO | DO_BUFFERED_IO | DO_POWER_PAGABLE);
    // MSDN：SourceDevice 的 DO_DEVICE_INITIALIZING 必须在挂接前清除
    filter->Flags &= ~DO_DEVICE_INITIALIZING;
    filter->StackSize = BaseDevice->StackSize + 1;

    ext = (PFILTER_EXTENSION)filter->DeviceExtension;
    RtlZeroMemory(ext, sizeof(FILTER_EXTENSION));
    ext->FilterDevice = filter;
    ext->LowerDevice = NULL;
    ext->Detached = 0;

    // 关键修复(v6)：挂接到卷设备(BaseDevice)之上，而不是栈顶(top)。
    // 挂到栈顶(可能是 fltmgr frame)之上会破坏 minifilter 栈假设，
    // 系统线程的文件 IRP 经过时触发 0x7E 蓝屏。
    status = IoAttachDeviceToDeviceStackSafe(filter, BaseDevice, &lower);
    if (!NT_SUCCESS(status) || lower == NULL) {
        IoDeleteDevice(filter);
        return STATUS_UNSUCCESSFUL;
    }
    ext->LowerDevice = lower;

    InterlockedIncrement(&g_AttachCount);
    DbgPrint("[AnchorFilter] attached to device %p total=%ld\n",
             BaseDevice, (LONG)g_AttachCount);
    return STATUS_SUCCESS;
}

// ---------- 文件系统挂载通知 ----------

VOID FsChangeCallback(PDEVICE_OBJECT DeviceObject, BOOLEAN FsActive)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    if (FsActive) {
        EnumerateDriveLetterVolumes();
    }
}

// ---------- 枚举已挂载的盘符卷 ----------

VOID EnumerateDriveLetterVolumes(void)
{
    WCHAR letter;
    for (letter = L'A'; letter <= L'Z'; letter++) {
        WCHAR name[16];
        UNICODE_STRING u;
        PFILE_OBJECT fileObject = NULL;
        PDEVICE_OBJECT deviceObject = NULL;
        NTSTATUS status;

        RtlZeroMemory(name, sizeof(name));
        wcscpy(name, L"\\DosDevices\\");
        name[12] = letter;
        name[13] = L':';
        name[14] = 0;

        RtlInitUnicodeString(&u, name);

        // 必须用 FILE_READ_DATA（而非 FILE_READ_ATTRIBUTES）：
        // MSDN 明确说明 FILE_READ_ATTRIBUTES 不会触发文件系统挂载，此时
        // IoGetDeviceObjectPointer 返回的是“存储卷设备”而非“文件系统卷设备”，
        // 挂到存储栈上会漏掉所有文件 I/O（v2 失效根因）。
        status = IoGetDeviceObjectPointer(&u, FILE_READ_DATA, &fileObject, &deviceObject);
        if (NT_SUCCESS(status)) {
            AttachToVolume(deviceObject);
            ObDereferenceObject(fileObject);
        }
    }
}

// ---------- 周期重扫线程 ----------

VOID PollThread(PVOID Context)
{
    LARGE_INTEGER interval;

    UNREFERENCED_PARAMETER(Context);

    // 首次延迟 10 秒，等系统文件系统挂载稳定
    interval.QuadPart = -(10LL * 10 * 1000 * 1000);
    KeDelayExecutionThread(KernelMode, FALSE, &interval);

    interval.QuadPart = -(5LL * 10 * 1000 * 1000);
    for (;;) {
        EnumerateDriveLetterVolumes();
        KeDelayExecutionThread(KernelMode, FALSE, &interval);
    }
}

// ---------- 入口 ----------

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    ULONG i;
    UNICODE_STRING ctrlName, ctrlSym;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(RegistryPath);

    g_DriverObject = DriverObject;
    KeInitializeSpinLock(&g_ProtectedLock);

    RtlInitUnicodeString(&g_TargetName, PROTECTED_NAME);

    for (i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++)
        DriverObject->MajorFunction[i] = FilterPassThrough;

    DriverObject->MajorFunction[IRP_MJ_CREATE] = FilterCreate;
    DriverObject->MajorFunction[IRP_MJ_SET_INFORMATION] = FilterSetInformation;
    DriverObject->MajorFunction[IRP_MJ_CLEANUP] = FilterCleanup;
    DriverObject->MajorFunction[IRP_MJ_CLOSE] = FilterCleanup;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = FilterIoControl;
    DriverObject->MajorFunction[IRP_MJ_PNP] = FilterPnp;
    DriverObject->MajorFunction[IRP_MJ_POWER] = FilterPower;

    DriverObject->DriverUnload = NULL;

    // 创建诊断控制设备 + 符号链接（供用户态查询挂载/拦截统计）
    RtlInitUnicodeString(&ctrlName, L"\\Device\\AnchorFilter");
    RtlInitUnicodeString(&ctrlSym, L"\\DosDevices\\AnchorFilter");
    status = IoCreateDevice(DriverObject, 0, &ctrlName,
                            FILE_DEVICE_UNKNOWN, 0, FALSE, &g_ControlDevice);
    if (NT_SUCCESS(status)) {
        IoCreateSymbolicLink(&ctrlSym, &ctrlName);
    } else {
        g_ControlDevice = NULL;
    }

    // 不在 DriverEntry 里做任何文件系统 I/O（SCM 线程上下文里触发挂载会死锁/崩溃）。
    // 挂接全部交给下面的后台系统线程，延迟执行。

    // 后台轮询线程
    {
        HANDLE threadHandle = NULL;
        OBJECT_ATTRIBUTES oa;
        NTSTATUS threadStatus;

        InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
        threadStatus = PsCreateSystemThread(&threadHandle, THREAD_ALL_ACCESS, &oa,
                                            NULL, NULL, PollThread, NULL);
        if (NT_SUCCESS(threadStatus))
            ZwClose(threadHandle);
    }

    DbgPrint("[AnchorFilter] loaded v4, protecting \"%wZ\"\n", &g_TargetName);

    return STATUS_SUCCESS;
}
