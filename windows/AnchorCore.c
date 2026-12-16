/*
 * AnchorCore.c — Windows 内核级锚点保护 minifilter（AnchorMini 的进阶版）
 * ---------------------------------------------------------------------------
 * 在 AnchorMini 的基础上修了三处、加了两处：
 *
 *  [修1] 全路径匹配
 *         AnchorMini 只比 FinalComponent（"锚点.dat"），而且是错的：
 *         FltGetFileNameInformation 只填 Name，不调 FltParseFileNameInformation
 *         时 FinalComponent 是空的 → 永远不命中 → 保护完全无效（测试已证实）。
 *         本版直接拿 Name（规范化全路径，如
 *         \Device\HarddiskVolume3\Users\888\Documents\VaultKeeper\锚点.dat）
 *         与注册表里配置的 ProtectedPath 做大小写不敏感的全串比较。
 *         只有这一个路径被保护，其它目录下同名文件照常可删。
 *         注册表没配时回退成"最终分量=锚点.dat"，兼容老用法。
 *
 *  [修2] 拦"打开即删"
 *         IRP_MJ_CREATE 的 Create Options 带 FILE_DELETE_ON_CLOSE 时直接拒绝
 *         （STATUS_ACCESS_DENIED）。AnchorMini 只记了 FileObject 没拦。
 *
 *  [修3] 结构体布局全部按 WDK/ReactOS 真实定义修正
 *         FLT_FILE_NAME_INFORMATION: Size/NamesParsed/Format/Name/Volume/Share/
 *         Extension/Stream/FinalComponent/ParentDir（旧版字段顺序是错的）
 *         FLT_IO_PARAMETER_BLOCK  : .../TargetFileObject/TargetInstance/Parameters
 *         Parameters.Create.Options 在 Iopb+0x18+0x08 = Iopb+0x20
 *         FLT_PREOP_SUCCESS_NO_CALLBACK 是 1（旧版写成 0）
 *
 *  [加1] 统计接口
 *         设备 \Device\AnchorCore -> \DosDevices\AnchorCore，
 *         IOCTL_ANCORE_GET_STATS（METHOD_BUFFERED）返回 ANC_STATS：
 *         各回调次数 / 拒绝次数 / 最近一次看到的完整路径（排查用）。
 *
 *  [加2] 文件名取不到时的计数 NameQueryFail，方便定位。
 *
 * 编译（本机 MSYS2 UCRT64，需先 set PATH=C:\msys64\ucrt64\bin）：
 *   x86_64-w64-mingw32-gcc -m64 -shared -nostdlib
 *     -Wl,--subsystem,native -Wl,--entry,DriverEntry
 *     -Wl,--image-base,0x140000000 -Wl,--nxcompat -Wl,--dynamicbase
 *     -D_WIN32_WINNT=0x0601 -DNTDDI_VERSION=0x06010000
 *     -I C:/msys64/ucrt64/include/ddk
 *     -o AnchorCore.sys AnchorCore.c libntoskrnl.a libfltmgr.a
 *
 * 签名：osslsigncode sign -certs leaf.crt -key leaf.key -n "AnchorCore"
 *                        -in AnchorCore.sys -out AnchorCore_signed.sys
 *
 * 注册表（DriverEntry 读取一次）：
 *   HKLM\SYSTEM\CurrentControlSet\Services\AnchorCore\Parameters
 *       ProtectedPath (REG_SZ) = \Device\HarddiskVolumeN\...\锚点.dat
 *   （普通盘符路径请在用户态用 QueryDosDevice 换成 NT 设备路径后写入）
 */

#include <ntifs.h>
#include <ntddk.h>

#ifndef OBJ_CASE_INSENSITIVE
#define OBJ_CASE_INSENSITIVE 0x00000040L
#endif
#ifndef OBJ_KERNEL_HANDLE
#define OBJ_KERNEL_HANDLE    0x00000200L
#endif
#ifndef REG_SZ
#define REG_SZ               1
#endif

#define ANC_TAG   0x416E6343UL           /* 'AncC' 池标记 */
#define ANC_VERSION 0x00020000UL
#define ANC_STATS_MAGIC 0x414E4332UL   /* 'ANC2' */

#define ANC_DEVICE_NAME    L"\\Device\\AnchorCore"
#define ANC_SYMLINK_NAME   L"\\DosDevices\\AnchorCore"
#define ANC_REG_PARAMS     L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\AnchorCore\\Parameters"

#define ANC_IOCTL_GET_STATS  CTL_CODE(FILE_DEVICE_UNKNOWN, 0x800, METHOD_BUFFERED, FILE_ANY_ACCESS)

/* ===================== fltkernel 结构（x64 真实布局） ===================== */

typedef struct _FLT_FILTER FLT_FILTER, *PFLT_FILTER;
typedef struct _FLT_VOLUME FLT_VOLUME, *PFLT_VOLUME;
typedef struct _FLT_INSTANCE FLT_INSTANCE, *PFLT_INSTANCE;
typedef struct _FLT_TAG_DATA_BUFFER FLT_TAG_DATA_BUFFER, *PFLT_TAG_DATA_BUFFER;

/* FLT_IO_PARAMETER_BLOCK 里 Create 参数只需要的前两个字段 */
typedef struct _ANC_CREATE_PARAMS {
    PVOID SecurityContext;      /* +0x00 */
    ULONG Options;              /* +0x08: 高8位=CreateDisposition, 低24位=CreateOptions */
} ANC_CREATE_PARAMS;

/* FLT_IO_PARAMETER_BLOCK (x64):
 *   0x00 IrpFlags(4) / 0x04 MajorFunction / 0x05 MinorFunction /
 *   0x06 OperationFlags / 0x07 Reserved
 *   0x08 TargetFileObject
 *   0x10 TargetInstance
 *   0x18 Parameters (FLT_PARAMETERS)
 *       Create.SecurityContext +0x00
 *       Create.Options         +0x08  => Iopb + 0x20
 */
typedef struct _FLT_IO_PARAMETER_BLOCK {
    ULONG IrpFlags;
    UCHAR MajorFunction;
    UCHAR MinorFunction;
    UCHAR OperationFlags;
    UCHAR Reserved;
    PVOID TargetFileObject;
    PVOID TargetInstance;
    ANC_CREATE_PARAMS Create;
} FLT_IO_PARAMETER_BLOCK, *PFLT_IO_PARAMETER_BLOCK;

/* FLT_CALLBACK_DATA (x64): Flags 0x00 / Thread 0x08 / Iopb 0x10 /
 *                          IoStatus 0x18 / TagData 0x28 */
typedef struct _FLT_CALLBACK_DATA {
    ULONG Flags;
    PVOID Thread;
    PFLT_IO_PARAMETER_BLOCK Iopb;
    IO_STATUS_BLOCK IoStatus;
    PVOID TagData;
} FLT_CALLBACK_DATA, *PFLT_CALLBACK_DATA;

typedef struct _FLT_RELATED_OBJECTS {
    USHORT          Size;
    USHORT          TransactionContext;
    PFLT_FILTER     Filter;
    PFLT_VOLUME     Volume;
    PFLT_INSTANCE   Instance;
    PVOID           FileObject;
    PVOID           Transaction;
} FLT_RELATED_OBJECTS, *PCFLT_RELATED_OBJECTS;

/* FLT_FILE_NAME_INFORMATION (x64, 0x40 字节):
 *   0x00 Size(USHORT) / 0x02 NamesParsed(USHORT) / 0x04 Format(ULONG)
 *   0x08 Name / 0x10 Volume / 0x18 Share / 0x20 Extension /
 *   0x28 Stream / 0x30 FinalComponent / 0x38 ParentDir
 * ★ 只有 Name 是 FltGetFileNameInformation 填好的；
 *   FinalComponent 等要调 FltParseFileNameInformation 才有。 */
typedef struct _FLT_FILE_NAME_INFORMATION {
    USHORT         Size;
    USHORT         NamesParsed;
    ULONG          Format;
    UNICODE_STRING Name;
    UNICODE_STRING Volume;
    UNICODE_STRING Share;
    UNICODE_STRING Extension;
    UNICODE_STRING Stream;
    UNICODE_STRING FinalComponent;
    UNICODE_STRING ParentDir;
} FLT_FILE_NAME_INFORMATION, *PFLT_FILE_NAME_INFORMATION;

/* FLT_OPERATION_REGISTRATION (x64, 0x20):
 *   0x00 MajorFunction(UCHAR) / 0x04 Flags(ULONG) /
 *   0x08 PreOperation / 0x10 PostOperation / 0x18 Reserved1 */
typedef struct _FLT_OPERATION_REGISTRATION {
    UCHAR  MajorFunction;
    ULONG  Flags;
    PVOID  PreOperation;
    PVOID  PostOperation;
    PVOID  Reserved1;
} FLT_OPERATION_REGISTRATION, *PFLT_OPERATION_REGISTRATION;

/* FLT_REGISTRATION (x64, 0x70 = 112 字节) */
typedef struct _FLT_REGISTRATION {
    USHORT Size;
    USHORT Version;
    ULONG  Flags;
    PVOID  ContextRegistration;
    const FLT_OPERATION_REGISTRATION *OperationRegistration;
    PVOID  FilterUnloadCallback;
    PVOID  InstanceSetupCallback;
    PVOID  InstanceQueryTeardownCallback;
    PVOID  InstanceTeardownStartCallback;
    PVOID  InstanceTeardownCompleteCallback;
    PVOID  GenerateFileNameCallback;
    PVOID  NormalizeNameComponentCallback;
    PVOID  NormalizeContextCleanupCallback;
    PVOID  TransactionNotificationCallback;
    PVOID  NormalizeNameComponentExCallback;
    PVOID  SectionNotificationCallback;
} FLT_REGISTRATION, *PFLT_REGISTRATION;

#define FLT_REGISTRATION_VERSION      0x0203

/* 枚举值（fltkernel.h）：WITH_CALLBACK=0, NO_CALLBACK=1, PENDING=2,
 * DISALLOW_FASTIO=3, COMPLETE=4, SYNCHRONIZE=5 */
#define FLT_PREOP_SUCCESS_NO_CALLBACK 1
#define FLT_PREOP_COMPLETE            4

#define FLT_FILE_NAME_NORMALIZED      0x00000001
#define FLT_FILE_NAME_QUERY_DEFAULT   0x00000100

#ifndef IRP_MJ_OPERATION_END
#define IRP_MJ_OPERATION_END          0x80
#endif

/* ===================== 导入函数 ===================== */
NTSTATUS FltRegisterFilter(PDRIVER_OBJECT DriverObject, const FLT_REGISTRATION *Registration, PFLT_FILTER *RetFilter);
NTSTATUS FltStartFiltering(PFLT_FILTER Filter);
VOID     FltUnregisterFilter(PFLT_FILTER Filter);
NTSTATUS FltGetFileNameInformation(PFLT_CALLBACK_DATA CallbackData, ULONG NameOptions, PFLT_FILE_NAME_INFORMATION *FileNameInformation);
VOID     FltReleaseFileNameInformation(PFLT_FILE_NAME_INFORMATION FileNameInformation);
NTSTATUS FltParseFileNameInformation(PFLT_FILE_NAME_INFORMATION FileNameInformation);

/* ===================== 统计接口结构（anchorctl 共用） ===================== */
typedef struct _ANC_STATS {
    ULONG  Magic;          /* ANC_STATS_MAGIC */
    ULONG  Version;        /* ANC_VERSION */
    ULONG  SetInfoCount;   /* PreSetInformation 被调用次数 */
    ULONG  CreateCount;    /* PreCreate 被调用次数 */
    ULONG  DenyCount;      /* 总拒绝次数 */
    ULONG  DeleteDeny;     /* 删除/改名被拒次数 */
    ULONG  DocDeny;        /* FILE_DELETE_ON_CLOSE 被拒次数 */
    ULONG  NameQueryFail;  /* FltGetFileNameInformation 失败次数 */
    ULONG  PathMode;       /* 1=全路径模式  0=文件名回退模式 */
    ULONG  LastNameLen;    /* LastName 有效字节数（不含结尾 0） */
    WCHAR  LastName[260];  /* 最近一次看到的完整路径（UTF-16, 0 结尾） */
} ANC_STATS, *PANC_STATS;

/* ===================== 全局 ===================== */
static PFLT_FILTER   g_Filter = NULL;
static PDEVICE_OBJECT g_CtlDevice = NULL;
static UNICODE_STRING g_DeviceName;
static UNICODE_STRING g_SymLinkName;

static UNICODE_STRING g_AnchorName;      /* L"锚点.dat"（回退模式用） */
static UNICODE_STRING g_ProtectPath;     /* 全路径（Pool 分配，UTF-16） */
static BOOLEAN        g_UseFullPath = FALSE;

static volatile LONG  g_SetInfoCount = 0;
static volatile LONG  g_CreateCount = 0;
static volatile LONG  g_DenyCount = 0;
static volatile LONG  g_DeleteDeny = 0;
static volatile LONG  g_DocDeny = 0;
static volatile LONG  g_NameQueryFail = 0;

static KSPIN_LOCK     g_SeenLock;
static WCHAR          g_LastName[260];
static USHORT         g_LastNameLen = 0;

/* ===================== 小工具 ===================== */

static VOID AncInitObjectAttributes(POBJECT_ATTRIBUTES oa, PUNICODE_STRING name, ULONG attrs)
{
    oa->Length = sizeof(OBJECT_ATTRIBUTES);
    oa->RootDirectory = NULL;
    oa->ObjectName = name;
    oa->Attributes = attrs;
    oa->SecurityDescriptor = NULL;
    oa->SecurityQualityOfService = NULL;
}

/* 记录"最近一次看到的完整路径"，给 anchorctl stats 排查用 */
static VOID AncRecordName(PCUNICODE_STRING Name)
{
    KIRQL irql;
    ULONG len;

    if (!Name || !Name->Buffer || Name->Length == 0) return;

    len = Name->Length;
    if (len > (sizeof(g_LastName) - sizeof(WCHAR)))
        len = sizeof(g_LastName) - sizeof(WCHAR);
    len &= ~1u;   /* 偶数 */

    KeAcquireSpinLock(&g_SeenLock, &irql);
    RtlCopyMemory(g_LastName, Name->Buffer, len);
    g_LastName[len / sizeof(WCHAR)] = 0;
    g_LastNameLen = (USHORT)len;
    KeReleaseSpinLock(&g_SeenLock, irql);
}

/* 从注册表读 ProtectedPath（NT 设备路径，如 \Device\HarddiskVolume3\...\锚点.dat） */
static NTSTATUS AncLoadProtectedPath(VOID)
{
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING keyName, valName;
    HANDLE hKey = NULL;
    NTSTATUS st;
    UCHAR buf[1024];
    ULONG retLen = 0;
    PKEY_VALUE_PARTIAL_INFORMATION kv;
    ULONG len;

    RtlInitUnicodeString(&keyName, ANC_REG_PARAMS);
    RtlInitUnicodeString(&valName, L"ProtectedPath");
    AncInitObjectAttributes(&oa, &keyName, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE);

    st = ZwOpenKey(&hKey, KEY_READ, &oa);
    if (!NT_SUCCESS(st)) return st;

    st = ZwQueryValueKey(hKey, &valName, KeyValuePartialInformation, buf, sizeof(buf), &retLen);
    ZwClose(hKey);
    if (!NT_SUCCESS(st)) return st;

    kv = (PKEY_VALUE_PARTIAL_INFORMATION)buf;
    if (kv->Type != REG_SZ) return STATUS_OBJECT_TYPE_MISMATCH;

    len = kv->DataLength;
    while (len >= sizeof(WCHAR) && ((PWCHAR)kv->Data)[len / sizeof(WCHAR) - 1] == 0)
        len -= sizeof(WCHAR);
    if (len < sizeof(WCHAR) || (len & 1)) return STATUS_OBJECT_NAME_NOT_FOUND;

    g_ProtectPath.Buffer = (PWSTR)ExAllocatePoolWithTag(NonPagedPool, len, ANC_TAG);
    if (!g_ProtectPath.Buffer) return STATUS_INSUFFICIENT_RESOURCES;

    RtlCopyMemory(g_ProtectPath.Buffer, kv->Data, len);
    g_ProtectPath.Length = (USHORT)len;
    g_ProtectPath.MaximumLength = (USHORT)len;
    g_UseFullPath = TRUE;
    return STATUS_SUCCESS;
}

/*
 * 判断一个规范化路径（info->Name）是不是要保护的锚点。
 *  - 全路径模式：与 g_ProtectPath 做大小写不敏感比较（先去掉 :stream 后缀）
 *  - 回退模式  ：比较最后一段是否等于 "锚点.dat"（且前面是 \ 或没有前缀）
 */
static BOOLEAN AncNameIsProtected(PCUNICODE_STRING Name)
{
    UNICODE_STRING base;
    USHORT i, n;

    if (!Name || !Name->Buffer || Name->Length == 0) return FALSE;

    base = *Name;
    n = (USHORT)(base.Length / sizeof(WCHAR));
    for (i = 0; i < n; i++) {
        if (base.Buffer[i] == L':') {          /* 去掉流名 :$DATA 等 */
            base.Length = (USHORT)(i * sizeof(WCHAR));
            break;
        }
    }
    if (base.Length == 0) return FALSE;

    if (g_UseFullPath) {
        if (base.Length != g_ProtectPath.Length) return FALSE;
        return RtlEqualUnicodeString(&base, &g_ProtectPath, TRUE);
    }

    /* 回退：最终分量 == 锚点.dat */
    if (base.Length < g_AnchorName.Length) return FALSE;
    {
        USHORT start = (USHORT)(base.Length - g_AnchorName.Length);
        UNICODE_STRING tail;
        if (start > 0 && base.Buffer[start / sizeof(WCHAR) - 1] != L'\\')
            return FALSE;
        tail.Buffer = base.Buffer + start / sizeof(WCHAR);
        tail.Length = g_AnchorName.Length;
        tail.MaximumLength = g_AnchorName.Length;
        return RtlEqualUnicodeString(&tail, &g_AnchorName, TRUE);
    }
}

/* ===================== minifilter 回调 ===================== */

/* IRP_MJ_SET_INFORMATION：删除(disposition)/改名(rename) 全部走这里 */
static ULONG PreSetInformation(PFLT_CALLBACK_DATA Data, PCFLT_RELATED_OBJECTS FltObjects, PVOID *CompletionContext)
{
    PFLT_FILE_NAME_INFORMATION info = NULL;
    NTSTATUS st;
    BOOLEAN hit = FALSE;

    UNREFERENCED_PARAMETER(FltObjects);
    UNREFERENCED_PARAMETER(CompletionContext);

    if (!Data || !Data->Iopb) return FLT_PREOP_SUCCESS_NO_CALLBACK;

    InterlockedIncrement(&g_SetInfoCount);

    st = FltGetFileNameInformation(Data, FLT_FILE_NAME_NORMALIZED | FLT_FILE_NAME_QUERY_DEFAULT, &info);
    if (NT_SUCCESS(st) && info) {
        AncRecordName(&info->Name);
        hit = AncNameIsProtected(&info->Name);
        FltReleaseFileNameInformation(info);
    } else {
        InterlockedIncrement(&g_NameQueryFail);
    }

    if (hit) {
        Data->IoStatus.Status = STATUS_ACCESS_DENIED;
        Data->IoStatus.Information = 0;
        InterlockedIncrement(&g_DenyCount);
        InterlockedIncrement(&g_DeleteDeny);
        return FLT_PREOP_COMPLETE;
    }
    return FLT_PREOP_SUCCESS_NO_CALLBACK;
}

/* IRP_MJ_CREATE：只拦带 FILE_DELETE_ON_CLOSE 的"打开即删" */
static ULONG PreCreate(PFLT_CALLBACK_DATA Data, PCFLT_RELATED_OBJECTS FltObjects, PVOID *CompletionContext)
{
    PFLT_FILE_NAME_INFORMATION info = NULL;
    NTSTATUS st;
    BOOLEAN hit = FALSE;
    ULONG options;

    UNREFERENCED_PARAMETER(FltObjects);
    UNREFERENCED_PARAMETER(CompletionContext);

    if (!Data || !Data->Iopb) return FLT_PREOP_SUCCESS_NO_CALLBACK;

    InterlockedIncrement(&g_CreateCount);

    options = Data->Iopb->Create.Options;
    if (!(options & FILE_DELETE_ON_CLOSE))
        return FLT_PREOP_SUCCESS_NO_CALLBACK;

    st = FltGetFileNameInformation(Data, FLT_FILE_NAME_NORMALIZED | FLT_FILE_NAME_QUERY_DEFAULT, &info);
    if (NT_SUCCESS(st) && info) {
        AncRecordName(&info->Name);
        hit = AncNameIsProtected(&info->Name);
        FltReleaseFileNameInformation(info);
    } else {
        InterlockedIncrement(&g_NameQueryFail);
    }

    if (hit) {
        Data->IoStatus.Status = STATUS_ACCESS_DENIED;
        Data->IoStatus.Information = 0;
        InterlockedIncrement(&g_DenyCount);
        InterlockedIncrement(&g_DocDeny);
        return FLT_PREOP_COMPLETE;
    }
    return FLT_PREOP_SUCCESS_NO_CALLBACK;
}

static NTSTATUS AncFilterUnload(PFLT_FILTER Filter)
{
    UNREFERENCED_PARAMETER(Filter);

    if (g_Filter) {
        FltUnregisterFilter(g_Filter);
        g_Filter = NULL;
    }
    if (g_ProtectPath.Buffer) {
        ExFreePool(g_ProtectPath.Buffer);
        g_ProtectPath.Buffer = NULL;
        g_ProtectPath.Length = 0;
        g_ProtectPath.MaximumLength = 0;
    }
    if (g_CtlDevice) {
        IoDeleteSymbolicLink(&g_SymLinkName);
        IoDeleteDevice(g_CtlDevice);
        g_CtlDevice = NULL;
    }
    return STATUS_SUCCESS;
}

/* ===================== 控制设备（统计查询） ===================== */

static NTSTATUS AncCompleteIrp(PIRP Irp, NTSTATUS Status, ULONG_PTR Information)
{
    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = Information;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

static NTSTATUS AncDispatchCreate(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    return AncCompleteIrp(Irp, STATUS_SUCCESS, 0);
}

static NTSTATUS AncDispatchClose(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    return AncCompleteIrp(Irp, STATUS_SUCCESS, 0);
}

static NTSTATUS AncDispatchCleanup(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    return AncCompleteIrp(Irp, STATUS_SUCCESS, 0);
}

static NTSTATUS AncDispatchPassThrough(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    return AncCompleteIrp(Irp, STATUS_INVALID_DEVICE_REQUEST, 0);
}

static VOID AncFillStats(PANC_STATS s)
{
    KIRQL irql;

    s->Magic = ANC_STATS_MAGIC;
    s->Version = ANC_VERSION;
    s->SetInfoCount = (ULONG)g_SetInfoCount;
    s->CreateCount = (ULONG)g_CreateCount;
    s->DenyCount = (ULONG)g_DenyCount;
    s->DeleteDeny = (ULONG)g_DeleteDeny;
    s->DocDeny = (ULONG)g_DocDeny;
    s->NameQueryFail = (ULONG)g_NameQueryFail;
    s->PathMode = g_UseFullPath ? 1u : 0u;

    KeAcquireSpinLock(&g_SeenLock, &irql);
    s->LastNameLen = (ULONG)g_LastNameLen;
    RtlCopyMemory(s->LastName, g_LastName, sizeof(g_LastName));
    KeReleaseSpinLock(&g_SeenLock, irql);
    s->LastName[259] = 0;
}

static NTSTATUS AncDispatchControl(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PIO_STACK_LOCATION isp = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR info = 0;
    ULONG code;
    ULONG outLen;
    PVOID buffer;

    UNREFERENCED_PARAMETER(DeviceObject);

    if (!isp) return AncCompleteIrp(Irp, STATUS_INVALID_PARAMETER, 0);

    code = isp->Parameters.DeviceIoControl.IoControlCode;
    outLen = isp->Parameters.DeviceIoControl.OutputBufferLength;
    buffer = Irp->AssociatedIrp.SystemBuffer;

    if (code == ANC_IOCTL_GET_STATS) {
        if (buffer == NULL || outLen < sizeof(ANC_STATS)) {
            status = STATUS_BUFFER_TOO_SMALL;
        } else {
            AncFillStats((PANC_STATS)buffer);
            info = sizeof(ANC_STATS);
            status = STATUS_SUCCESS;
        }
    }
    return AncCompleteIrp(Irp, status, info);
}

/* ===================== 注册表 ===================== */

static const FLT_OPERATION_REGISTRATION g_Ops[] = {
    { IRP_MJ_SET_INFORMATION, 0, (PVOID)PreSetInformation, NULL, NULL },
    { IRP_MJ_CREATE,          0, (PVOID)PreCreate,         NULL, NULL },
    { IRP_MJ_OPERATION_END,   0, NULL,                     NULL, NULL }
};

static const FLT_REGISTRATION g_Reg = {
    sizeof(FLT_REGISTRATION),
    FLT_REGISTRATION_VERSION,
    0,                    /* Flags */
    NULL,                 /* ContextRegistration */
    g_Ops,                /* OperationRegistration */
    (PVOID)AncFilterUnload,
    NULL, NULL, NULL, NULL,
    NULL, NULL, NULL, NULL, NULL, NULL
};

/* ===================== 入口 ===================== */
NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    NTSTATUS st;
    ULONG i;

    UNREFERENCED_PARAMETER(RegistryPath);

    RtlInitUnicodeString(&g_AnchorName, L"锚点.dat");
    KeInitializeSpinLock(&g_SeenLock);

    /* 1. 读保护路径（失败不致命：进入文件名回退模式） */
    st = AncLoadProtectedPath();
    if (!NT_SUCCESS(st)) {
        DbgPrint("AnchorCore: no ProtectedPath in registry (0x%08X), fallback to name-only mode\n", st);
    }

    /* 2. 控制设备（统计查询） */
    RtlInitUnicodeString(&g_DeviceName, ANC_DEVICE_NAME);
    RtlInitUnicodeString(&g_SymLinkName, ANC_SYMLINK_NAME);

    st = IoCreateDevice(DriverObject, 0, &g_DeviceName, FILE_DEVICE_UNKNOWN,
                        FILE_DEVICE_SECURE_OPEN, FALSE, &g_CtlDevice);
    if (NT_SUCCESS(st)) {
        st = IoCreateSymbolicLink(&g_SymLinkName, &g_DeviceName);
        if (!NT_SUCCESS(st)) {
            IoDeleteDevice(g_CtlDevice);
            g_CtlDevice = NULL;
        }
    }
    if (g_CtlDevice) {
        for (i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++)
            DriverObject->MajorFunction[i] = AncDispatchPassThrough;
        DriverObject->MajorFunction[IRP_MJ_CREATE] = AncDispatchCreate;
        DriverObject->MajorFunction[IRP_MJ_CLOSE] = AncDispatchClose;
        DriverObject->MajorFunction[IRP_MJ_CLEANUP] = AncDispatchCleanup;
        DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = AncDispatchControl;
    } else {
        DbgPrint("AnchorCore: control device not created, stats unavailable\n");
    }

    /* 3. 注册 minifilter */
    st = FltRegisterFilter(DriverObject, &g_Reg, &g_Filter);
    if (!NT_SUCCESS(st)) {
        DbgPrint("AnchorCore: FltRegisterFilter failed 0x%08X\n", st);
        if (g_CtlDevice) {
            IoDeleteSymbolicLink(&g_SymLinkName);
            IoDeleteDevice(g_CtlDevice);
            g_CtlDevice = NULL;
        }
        return st;
    }

    st = FltStartFiltering(g_Filter);
    if (!NT_SUCCESS(st)) {
        DbgPrint("AnchorCore: FltStartFiltering failed 0x%08X\n", st);
        FltUnregisterFilter(g_Filter);
        g_Filter = NULL;
        if (g_CtlDevice) {
            IoDeleteSymbolicLink(&g_SymLinkName);
            IoDeleteDevice(g_CtlDevice);
            g_CtlDevice = NULL;
        }
        return st;
    }

    DbgPrint("AnchorCore: started. pathmode=%d len=%u\n", (int)g_UseFullPath, g_ProtectPath.Length);
    return STATUS_SUCCESS;
}