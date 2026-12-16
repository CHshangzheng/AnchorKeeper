/*
 * AnchorMini.c — 内核 minifilter 防删除驱动（MinGW 手动定义 fltkernel 结构）
 * 作用：拦截 IRP_MJ_SET_INFORMATION（删除/改名），对"锚点.dat"返回 STATUS_ACCESS_DENIED。
 * 编译：x86_64-w64-mingw32-gcc -m64 -shared -nostdlib -Wl,--subsystem,native ...
 * 链接：libntoskrnl.a + libfltmgr.a（从 fltmgr.sys 导出表生成）
 */
#include <ntifs.h>
#include <ntddk.h>

/* ===================== fltkernel 结构（Win10 x64 公开定义） ===================== */
typedef struct _FLT_FILTER FLT_FILTER, *PFLT_FILTER;
typedef struct _FLT_VOLUME FLT_VOLUME, *PFLT_VOLUME;
typedef struct _FLT_INSTANCE FLT_INSTANCE, *PFLT_INSTANCE;
typedef struct _FLT_FILE_OBJECT FLT_FILE_OBJECT, *PFLT_FILE_OBJECT;
typedef struct _FLT_TAG_DATA_BUFFER FLT_TAG_DATA_BUFFER, *PFLT_TAG_DATA_BUFFER;

typedef ULONG FLT_CALLBACK_DATA_FLAGS;
typedef struct _FLT_IO_PARAMETER_BLOCK FLT_IO_PARAMETER_BLOCK, *PFLT_IO_PARAMETER_BLOCK;

/* 真实布局由 fltmgr.sys 反汇编确认（FltGetFileNameInformation @ RVA 0x4110）：
 *   mov r9,[rcx+0x10]        ; r9 = Data->Iopb
 *   movzx r12d,BYTE [r9+4]   ; Iopb->MajorFunction（索引用）
 *   mov rbx,[r9+8]           ; Iopb->TargetFileObject（判空）
 * 因此 Flags(0x00) / Thread(0x08) / Iopb(0x10) / IoStatus(0x18) / TagData(0x28)。
 * 之前漏了 Iopb，导致 IoStatus 被当成 0x10 写入 → 实际写坏 Iopb 指针、
 * 又把真实 IoStatus.Status(0x18) 清零(=STATUS_SUCCESS)，所以删除"成功"。
 * ★ 这是"加载成功但完全不拦"的根因。 */
typedef struct _FLT_CALLBACK_DATA {
    FLT_CALLBACK_DATA_FLAGS Flags;      /* +0x00 */
    PVOID                   Thread;     /* +0x08 (PETHREAD) */
    PFLT_IO_PARAMETER_BLOCK Iopb;       /* +0x10 */
    IO_STATUS_BLOCK         IoStatus;   /* +0x18: Status 4, 填充 4, Information 8 */
    PFLT_TAG_DATA_BUFFER    TagData;    /* +0x28 */
} FLT_CALLBACK_DATA, *PFLT_CALLBACK_DATA;

typedef struct _FLT_RELATED_OBJECTS {
    USHORT          Size;               /* +0x00 */
    USHORT          TransactionContext; /* +0x02 */
    PFLT_FILTER     Filter;             /* +0x08 */
    PFLT_VOLUME     Volume;             /* +0x10 */
    PFLT_INSTANCE   Instance;           /* +0x18 */
    PFLT_FILE_OBJECT FileObject;        /* +0x20 */
    PVOID           Transaction;        /* +0x28 */
} FLT_RELATED_OBJECTS, *PCFLT_RELATED_OBJECTS;

/* 微软文档：Size / Format / NameOptions / Name / Extension / Stream / FinalComponent / ParentDir / Volume */
typedef struct _FLT_FILE_NAME_INFORMATION {
    USHORT       Size;
    USHORT       Format;
    USHORT       NameOptions;
    UNICODE_STRING Name;
    UNICODE_STRING Extension;
    UNICODE_STRING Stream;
    UNICODE_STRING FinalComponent;
    UNICODE_STRING ParentDir;
    UNICODE_STRING Volume;
} FLT_FILE_NAME_INFORMATION, *PFLT_FILE_NAME_INFORMATION;

typedef ULONG FLT_PREOP_CALLBACK_STATUS;
typedef ULONG FLT_POSTOP_CALLBACK_STATUS;
typedef ULONG FLT_FILE_NAME_OPTIONS;

typedef FLT_PREOP_CALLBACK_STATUS (*PFLT_PRE_OPERATION_CALLBACK)(PFLT_CALLBACK_DATA Data, PCFLT_RELATED_OBJECTS FltObjects, PVOID *CompletionContext);
typedef FLT_POSTOP_CALLBACK_STATUS (*PFLT_POST_OPERATION_CALLBACK)(PFLT_CALLBACK_DATA Data, PCFLT_RELATED_OBJECTS FltObjects, PVOID CompletionContext, ULONG Flags);

/* 32 字节（0x20）：MajorFunction 4 字节 + PreOperation 8 + PostOperation 8 + Reserved2 4 + 填充 4 */
typedef struct _FLT_OPERATION_REGISTRATION {
    UCHAR                        MajorFunction;
    UCHAR                        Reserved1[3];
    PFLT_PRE_OPERATION_CALLBACK  PreOperation;
    PFLT_POST_OPERATION_CALLBACK PostOperation;
    ULONG                        Reserved2;
} FLT_OPERATION_REGISTRATION;

/* 112 字节（0x70）：Size/Version/Flags 8 + 13 个指针 */
typedef struct _FLT_REGISTRATION {
    USHORT                           Size;
    USHORT                           Version;
    ULONG                            Flags;
    PVOID                            ContextRegistration;
    const FLT_OPERATION_REGISTRATION *OperationRegistration;
    PVOID                            FilterUnloadCallback;
    PVOID                            InstanceSetupCallback;
    PVOID                            InstanceQueryTeardownCallback;
    PVOID                            InstanceTeardownStartCallback;
    PVOID                            InstanceTeardownCompleteCallback;
    PVOID                            GenerateFileNameCallback;
    PVOID                            NormalizeNameComponentCallback;
    PVOID                            NormalizeContextCleanupCallback;
    PVOID                            TransactionNotificationCallback;
    PVOID                            NormalizeNameComponentExCallback;
    PVOID                            SectionNotificationCallback;
} FLT_REGISTRATION, *PFLT_REGISTRATION;

/* ===================== 常量 ===================== */
#define FLT_REGISTRATION_VERSION      0x0203
#define FLT_PREOP_SUCCESS_NO_CALLBACK 0
#define FLT_PREOP_COMPLETE            4
#define FLT_FILE_NAME_NORMALIZED      0x00000001
#define FLT_FILE_NAME_QUERY_DEFAULT   0x00000100
#define IRP_MJ_OPERATION_END          0x80
#define IRP_MJ_CLEANUP                0x12
#define IRP_MJ_CREATE_OPT_FILE_DELETE_ON_CLOSE 0x1000

/* ===================== 导入函数 ===================== */
NTSTATUS FltRegisterFilter(PDRIVER_OBJECT DriverObject, const FLT_REGISTRATION *Registration, PFLT_FILTER *RetFilter);
NTSTATUS FltStartFiltering(PFLT_FILTER Filter);
VOID     FltUnregisterFilter(PFLT_FILTER Filter);
NTSTATUS FltGetFileNameInformation(PFLT_CALLBACK_DATA CallbackData, FLT_FILE_NAME_OPTIONS NameOptions, PFLT_FILE_NAME_INFORMATION *FileNameInformation);
VOID     FltReleaseFileNameInformation(PFLT_FILE_NAME_INFORMATION FileNameInformation);

/* ===================== 全局 ===================== */
static PFLT_FILTER     g_Filter = NULL;
static UNICODE_STRING  g_Anchor;
static volatile LONG   g_DenyCount = 0;
static volatile LONG   g_StatCount = 0;
static volatile LONG   g_CreateCount = 0;
static PVOID           g_AnchorFileObject = NULL;

/* ===================== 回调 ===================== */
static BOOLEAN IsAnchor(PFLT_FILE_NAME_INFORMATION info)
{
    if (!info || info->FinalComponent.Length == 0) return FALSE;
    return RtlEqualUnicodeString(&info->FinalComponent, &g_Anchor, TRUE);
}

static FLT_PREOP_CALLBACK_STATUS PreSetInformation(PFLT_CALLBACK_DATA Data, PCFLT_RELATED_OBJECTS FltObjects, PVOID *CompletionContext)
{
    PFLT_FILE_NAME_INFORMATION info = NULL;
    NTSTATUS st;
    BOOLEAN hit = FALSE;

    UNREFERENCED_PARAMETER(CompletionContext);

    InterlockedIncrement(&g_StatCount);

    /* 主路径：按文件名匹配 */
    st = FltGetFileNameInformation(Data, FLT_FILE_NAME_NORMALIZED | FLT_FILE_NAME_QUERY_DEFAULT, &info);
    if (NT_SUCCESS(st) && info) {
        hit = IsAnchor(info);
        FltReleaseFileNameInformation(info);
    }

    /* 备路径：CREATE 阶段已记录这个文件对象（不依赖 SET_INFORMATION 阶段取到名字） */
    if (!hit && g_AnchorFileObject && FltObjects && FltObjects->FileObject == g_AnchorFileObject)
        hit = TRUE;

    if (hit) {
        Data->IoStatus.Status = STATUS_ACCESS_DENIED;
        Data->IoStatus.Information = 0;
        InterlockedIncrement(&g_DenyCount);
        return FLT_PREOP_COMPLETE;
    }
    return FLT_PREOP_SUCCESS_NO_CALLBACK;
}

/* IRP_MJ_CREATE：认出对锚点的打开，记录 FileObject，供 SET_INFORMATION 阶段按对象拒绝。
 * CREATE 阶段文件名信息最可靠（FltGetFileNameInformation 的标准用法）。 */
static FLT_PREOP_CALLBACK_STATUS PreCreate(PFLT_CALLBACK_DATA Data, PCFLT_RELATED_OBJECTS FltObjects, PVOID *CompletionContext)
{
    PFLT_FILE_NAME_INFORMATION info = NULL;
    NTSTATUS st;

    UNREFERENCED_PARAMETER(CompletionContext);

    InterlockedIncrement(&g_CreateCount);

    if (!FltObjects || !FltObjects->FileObject)
        return FLT_PREOP_SUCCESS_NO_CALLBACK;

    st = FltGetFileNameInformation(Data, FLT_FILE_NAME_NORMALIZED | FLT_FILE_NAME_QUERY_DEFAULT, &info);
    if (NT_SUCCESS(st) && info) {
        if (IsAnchor(info))
            InterlockedExchangePointer((PVOID *)&g_AnchorFileObject, FltObjects->FileObject);
        FltReleaseFileNameInformation(info);
    }
    return FLT_PREOP_SUCCESS_NO_CALLBACK;
}

/* IRP_MJ_CLEANUP：被记录的句柄关闭时清除记录，避免悬空指针。 */
static FLT_PREOP_CALLBACK_STATUS PreCleanup(PFLT_CALLBACK_DATA Data, PCFLT_RELATED_OBJECTS FltObjects, PVOID *CompletionContext)
{
    UNREFERENCED_PARAMETER(Data);
    UNREFERENCED_PARAMETER(CompletionContext);

    if (FltObjects && FltObjects->FileObject && FltObjects->FileObject == g_AnchorFileObject)
        InterlockedExchangePointer((PVOID *)&g_AnchorFileObject, NULL);
    return FLT_PREOP_SUCCESS_NO_CALLBACK;
}

static NTSTATUS FilterUnload(PFLT_FILTER Filter)
{
    UNREFERENCED_PARAMETER(Filter);
    if (g_Filter) {
        FltUnregisterFilter(g_Filter);
        g_Filter = NULL;
    }
    return STATUS_SUCCESS;
}

/* ===================== 注册表 ===================== */
static const FLT_OPERATION_REGISTRATION g_Ops[] = {
    { IRP_MJ_SET_INFORMATION, {0,0,0}, PreSetInformation, NULL, 0 },
    { IRP_MJ_CREATE,          {0,0,0}, PreCreate,          NULL, 0 },
    { IRP_MJ_CLEANUP,         {0,0,0}, PreCleanup,         NULL, 0 },
    { IRP_MJ_OPERATION_END,   {0,0,0}, NULL,               NULL, 0 }
};

static const FLT_REGISTRATION g_Reg = {
    sizeof(FLT_REGISTRATION),
    FLT_REGISTRATION_VERSION,
    0,                  /* Flags */
    NULL,               /* ContextRegistration */
    g_Ops,              /* OperationRegistration */
    (PVOID)FilterUnload,
    NULL, NULL, NULL, NULL,
    NULL, NULL, NULL, NULL, NULL, NULL
};

/* ===================== 入口 ===================== */
NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    NTSTATUS st;

    UNREFERENCED_PARAMETER(RegistryPath);

    RtlInitUnicodeString(&g_Anchor, L"锚点.dat");

    st = FltRegisterFilter(DriverObject, &g_Reg, &g_Filter);
    if (!NT_SUCCESS(st)) {
        DbgPrint("AnchorMini: FltRegisterFilter failed 0x%08X\n", st);
        return st;
    }

    st = FltStartFiltering(g_Filter);
    if (!NT_SUCCESS(st)) {
        DbgPrint("AnchorMini: FltStartFiltering failed 0x%08X\n", st);
        FltUnregisterFilter(g_Filter);
        g_Filter = NULL;
        return st;
    }

    DbgPrint("AnchorMini: started, ops=SET_INFORMATION+CREATE, anchor=锚点.dat\n");
    return STATUS_SUCCESS;
}

/* 导出统计查询用（可被用户态通过控制设备查询，这里先不做） */
ULONG AnchorMiniQueryDenyCount(VOID) { return (ULONG)g_DenyCount; }
