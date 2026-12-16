# AnchorCore — Windows 内核级文件保护 minifilter（锚点文件防删 / 防改名 / 防打开即删）

一个 Windows x64 **文件系统微过滤器（Minifilter）** 驱动：在 FltMgr 层拒绝针对**指定完整路径**文件的删除、改名，以及带 `FILE_DELETE_ON_CLOSE` 的“打开即删”。

> 只保护注册表里配置的那一个文件，其他目录下的同名文件照常可删，不误伤。

## 一键安装（推荐，零按键）

仓库的 `windows/` 目录已经带了**编译并签名好的成品**（`AnchorCore_signed.sys`、`anchorctl.exe`、`leaf.crt`），不用自己编译：

1. 打开仓库页 → 绿色 `Code` 按钮 → `Download ZIP`，解压；
2. 进入 `windows` 文件夹，双击 **`一键安装AnchorCore.bat`**（自动提权、自动导入证书、自动开启测试签名、自动注册并启动，中途不需要按任何键）；
3. 如果脚本提示“重启一次生效”，重启电脑即可，重启后驱动自动加载，无需再操作。

默认保护 `C:\锚点.dat`；想保护别的文件：在管理员 PowerShell 里执行 `.\install_core.ps1 -Target D:\你要保护的文件.dat`。
卸载：双击 **`一键卸载AnchorCore.bat`**。

## 实测状态

在 Windows 10 19041 x64（测试模式）+ 火绒安全软件正在运行的 VirtualBox 虚拟机中，
`test_core.ps1` 自测 **23 项检查全部 PASS（RESULT=PASS）**，日志见 `result_AnchorCore_20261216_PASS.txt`。

| 测试 | 结果 |
| --- | --- |
| `del /f /q 锚点.dat` | “拒绝访问”，文件仍在 |
| `ren 锚点.dat 锚点2.dat` | “拒绝访问”，原名仍在 |
| PowerShell `Remove-Item` | 访问被拒绝，文件仍在 |
| 另一目录下同名 `锚点.dat` / 普通 `normal.txt` | 可正常删除（证明只保护配置的完整路径） |
| 以 `FILE_DELETE_ON_CLOSE` 方式打开（FileStream `DeleteOnClose`） | 访问被拒绝 |
| `anchorctl stats` | `pathmode=1 deny=9 delete=6 docdeny=3 qfail=2`，与操作次数一致 |
| `sc stop AnchorCore` 后再删 | 成功删除（卸载干净，无残留句柄） |

## 核心功能

- **全路径保护**：从注册表 `HKLM\SYSTEM\CurrentControlSet\Services\AnchorCore\Parameters\ProtectedPath`
  读取 NT 设备路径（如 `\Device\HarddiskVolume2\Users\ADMIN\anchortest\锚点.dat`），
  与 `FltGetFileNameInformation(FLT_FILE_NAME_NORMALIZED)` 返回的规范化全路径做大小写不敏感比较。
  未配置该项时回退为“最终路径分量等于 `锚点.dat`”。
- **拦截 `IRP_MJ_SET_INFORMATION`**：删除（disposition）与改名（rename）等全部拒绝（`STATUS_ACCESS_DENIED`）。
- **拦截 `IRP_MJ_CREATE` 的 `FILE_DELETE_ON_CLOSE`**：打开即删的请求直接拒绝，不计入创建计数。
- **统计查询接口**：控制设备 `\\.\AnchorCore`，`IOCTL_ANCORE_GET_STATS` 返回 `ANC_STATS`
  （Magic `0x414E4332` / Version `0x00020000` / 各回调与拒绝计数 / 最近一次看到的完整路径）。
- **可热卸载**：`sc stop AnchorCore` 即反注册并清理，无残留。

## 文件说明

| 文件 | 作用 |
| --- | --- |
| `AnchorCore.c` | 驱动源码（minifilter 回调 + 控制设备 + 注册表读取） |
| `AnchorCore.sys` / `AnchorCore_signed.sys` | 编译产物 / 自签名后的驱动 |
| `anchorctl.c` / `anchorctl.exe` | 用户态统计查询工具：`anchorctl stats [outfile]` |
| `test_core.ps1` | 虚拟机内自测脚本（安装、6 类攻击、统计校验、卸载） |
| `result_AnchorCore_20261216_PASS.txt` | 上述自测的完整日志 |
| `build_core.bat` | 用 MSYS2 MinGW-w64 编译 `AnchorCore.sys` 的批处理 |
| `一键安装AnchorCore.bat` / `install_core.ps1` | 一键安装（自动提权、导证书、开测试签名、写注册表、启动；无按键提示） |
| `一键卸载AnchorCore.bat` / `uninstall_core.ps1` | 一键卸载（停服务、删服务、删驱动文件） |
| `leaf.crt` / `leaf.key` | 测试用自签名证书（仅测试环境使用） |
| `libntoskrnl.a` / `libfltmgr.a` | MinGW 链接用的内核/过滤器管理器导入库 |

## 环境要求

- Windows 10/11 x64，**开启测试签名**（`bcdedit /set testsigning on`，重启），
  并把 `leaf.crt` 导入“受信任的根证书颁发机构”和“受信任的发布者”
- 构建：**MSYS2 UCRT64 的 `x86_64-w64-mingw32-gcc`** + `osslsigncode`
  （不需要 Visual Studio、不需要 WDK）

## 构建

```bat
set PATH=C:\msys64\ucrt64\bin;%PATH%
x86_64-w64-mingw32-gcc -m64 -shared -nostdlib -Wl,--subsystem,native -Wl,--entry,DriverEntry ^
  -Wl,--image-base,0x140000000 -Wl,--nxcompat -Wl,--dynamicbase ^
  -D_WIN32_WINNT=0x0601 -DNTDDI_VERSION=0x06010000 -I C:/msys64/ucrt64/include/ddk ^
  -o AnchorCore.sys AnchorCore.c libntoskrnl.a libfltmgr.a

osslsigncode sign -certs leaf.crt -key leaf.key -n "AnchorCore" -in AnchorCore.sys -out AnchorCore_signed.sys
x86_64-w64-mingw32-gcc -O2 -o anchorctl.exe anchorctl.c
```

## 安装（管理员 PowerShell / CMD）

```cmd
sc create AnchorCore type= filesys binPath= "C:\Users\ADMIN\anchortest\AnchorCore.sys" start= demand
```

注册表（`reg add` 或 PowerShell）：

- `HKLM\SYSTEM\CurrentControlSet\Services\AnchorCore\Instances` → `DefaultInstance` = `AnchorCore Instance`
- `HKLM\SYSTEM\CurrentControlSet\Services\AnchorCore\Instances\AnchorCore Instance`
  → `Altitude`（REG_SZ）= `"370000"`（高于火绒 `sysdiag` 的 324600），`Flags`（DWORD）= 0
- `HKLM\SYSTEM\CurrentControlSet\Services\AnchorCore\Parameters`
  → `ProtectedPath`（REG_SZ）= 文件的 NT 设备路径

NT 路径求法：`QueryDosDeviceW("C:")` 得到 `\Device\HarddiskVolumeN`，再把 `C:\Users\...\锚点.dat`
去掉盘符接在后面；驱动启动时只读一次注册表。

```cmd
sc start AnchorCore
fltmc filters
fltmc instances -f AnchorCore
```

## 卸载

```cmd
sc stop AnchorCore
sc delete AnchorCore
```

## 实现要点（踩过的坑）

- 结构体按 WDK/ReactOS 的真实 x64 布局手写（本机 MinGW 头文件里没有 `fltkernel.h`）：
  `FLT_FILE_NAME_INFORMATION` 字段顺序为 `Name → Volume → Share → Extension → Stream → FinalComponent → ParentDir`；
  `FLT_IO_PARAMETER_BLOCK` 中 `Parameters` 在 0x18，`Create.Options` 在 Iopb+0x20；
  `FLT_PREOP_SUCCESS_NO_CALLBACK` 枚举值是 **1** 而不是 0。
- `FltGetFileNameInformation` 只填 `Name`，`FinalComponent` 等要再调 `FltParseFileNameInformation` 才有——
  旧版比较 FinalComponent 永远为空，导致“加载成功但保护完全无效”。
- 规范化路径匹配前先截掉 `:` 起的流名后缀（如 `:$DATA`）。

## 已知限制

- 只拦“删除 / 改名 / 打开即删”，**不拦文件内容覆写**（`IRP_MJ_WRITE`、allocation/EOF 类 set-info 未拦）。
- 依赖测试签名模式加载自签名驱动；未签名证书仅用于学习测试。
- 本目录是 **Windows 版**；Linux 版（kretprobe 内核模块）见仓库里的 `linux/` 目录。

## 免责声明

本项目仅用于隔离测试环境下的 Windows 内核编程学习与研究。