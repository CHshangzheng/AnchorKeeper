# AnchorFilter 内核级防删除驱动

一个运行在 Windows 内核（Ring0）的文件系统过滤驱动：**在 IRP 层直接拒绝**对名为
`锚点.dat` 的文件的一切删除与改名操作。

## 为什么比之前的方案强

之前的方案（AnchorGuard）是**用户态后台进程**：靠一个服务进程独占持有文件句柄
（`share=0`）来阻止删除。它有两个致命弱点，正是你遇到「被直接压制」的原因：

1. **进程能被杀**：`taskkill /F /IM AnchorGuard.exe`（管理员）或任何带 SeDebugPrivilege
   的工具都能秒杀守护进程，句柄一释放文件即可删除。
2. **内核删除能绕过**：`PCKiller.sys` 这类工具用 `IO_IGNORE_SHARE_ACCESS_CHECK` +
   `FileDispositionInformationEx`（POSIX 语义）在内核态删除，完全无视用户态 share 锁。

本驱动直接挂在**文件系统卷设备栈顶部**，拦截所有文件删除/改名的必经之路
`IRP_MJ_SET_INFORMATION`（disposition/rename 全部 6 种变体）和
`IRP_MJ_CREATE` 的 `FILE_DELETE_ON_CLOSE`。**没有任何删除手段能绕过**——
因为无论用户态还是内核态的删除，最终都要经过卷设备栈上的这个 IRP。

而且驱动 `DriverUnload = NULL`，一旦加载就**无法热卸载**，保护持续到重启；
服务以 `start= system` 注册，**开机自动保护**。

## 文件说明

| 文件 | 作用 |
| --- | --- |
| `AnchorFilter_signed.sys` | 已签名（自签名）的内核驱动 |
| `AnchorFilter.c` | 驱动源码（可自行审查） |
| `启用测试签名.bat` | 一次性开启 test-signing（需重启） |
| `安装保护.bat` | 安装驱动（管理员） |
| `卸载保护.bat` | 卸载驱动（管理员） |
| `test_anchor.ps1` | 删除抗性测试脚本（含 PCKiller 内核删除对抗） |

## 安装（三步）

> 前置条件：64 位 Windows；关闭/未启用安全启动（Secure Boot）——因为使用自签名驱动，
> 必须用 test-signing 模式加载。

1. **开启测试签名**（一次性）：管理员运行 `启用测试签名.bat`，重启。
2. **安装驱动**：管理员运行 `安装保护.bat`。
3. **放置受保护文件**：在 U 盘（如 `F:\CH的Python\VaultKeeper\`）放一个名为
   `锚点.dat` 的文件。**该文件现在无法被删除或改名**，直到重启并卸载驱动。

> 保护规则：**任意盘符**上名字正好叫 `锚点.dat` 的文件都会被保护（大小写不敏感）。

## 卸载

管理员运行 `卸载保护.bat`（需重启后彻底清除残留驱动文件）。

## 验证

在装有 PCKiller（内核删除工具）的测试环境运行：

```powershell
powershell -ExecutionPolicy Bypass -File .\test_anchor.ps1
```

脚本会依次验证：普通 `del`、改名 `ren`、强制 `del /f`、以及 **PCKiller 内核删除**，
全部应被拦截，文件内容保持完整。

## 技术要点

- 驱动挂载：`IoRegisterFsRegistrationChangeMountAware` 感知文件系统注册 +
  盘符枚举（A–Z）`IoAttachDeviceToDeviceStackSafe` 挂接卷设备栈顶部 + 5 秒轮询线程
  覆盖 U 盘拔出重插。
- 拦截点：`IRP_MJ_SET_INFORMATION`（`FileDispositionInformation`、
  `FileRenameInformation`、`FileDispositionInformationEx`、`FileRenameInformationEx`
  及各自 BypassAccessCheck 变体）+ `IRP_MJ_CREATE` 的 `FILE_DELETE_ON_CLOSE`。
- 匹配：仅比对最终路径分量 `锚点.dat`（`RtlEqualUnicodeString` 大小写不敏感）。
- 构建：MinGW-w64 + DDK 头 + `libntoskrnl.a`，自签名证书（leaf.crt / leaf.key）。

## 注意

- 需要 test-signing（自签名驱动的固有要求）。
- 驱动保护到重启为止；卸载后重启即完全解除。
- 保护的是「删除/改名」，不阻止对文件内容的覆写（如需防止内容被改写，可扩展拦截
  `IRP_MJ_WRITE` / `IRP_MJ_SET_INFORMATION` 的 allocation/EOF 类）。
