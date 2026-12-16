# AnchorKeeper

一套「锚点文件」内核级保护工具：**让指定文件删不掉、改不了、移不走**。
一个仓库、两个目录，分别对应 Windows 与 Linux 的实现。

```
AnchorKeeper/
├── README.md      ← 本文件（两边共用）
├── windows/       ← Windows minifilter 驱动（新版 AnchorCore + 旧版 AnchorFilter / AnchorMini 源码）
└── linux/         ← Linux 内核模块 anchorlinux.ko（含实测记录）
```

## 两个系统的实现差异

| 维度 | Windows（windows/） | Linux（linux/） |
| --- | --- | --- |
| 拦截层 | minifilter（FltMgr）挂文件系统卷栈，拦 IRP；旧版 AnchorFilter 为卷栈 hook | kretprobe 挂主线 security_* 检查点函数 |
| 删除/改名 | IRP_MJ_SET_INFORMATION → STATUS_ACCESS_DENIED | security_path_unlink / path_rename → -EPERM |
| 写入/清空 | AnchorCore 未拦内容覆写（只拦删除 / 改名 / 打开即删） | file_open（拦 O_TRUNC/写打开）+ path_truncate + file_permission → -EPERM |
| 匹配方式 | **按完整绝对路径**（AnchorCore：注册表 ProtectedPath；旧版 AnchorMini 按文件名「锚点.dat」会误伤同名） | **按完整绝对路径**（只保护那一个，不误伤） |
| 卸载 | AnchorCore 可 `sc stop` 热卸载（旧版 AnchorFilter 需重启） | `rmmod anchorlinux` 即时解除 |
| 状态查询 | IOCTL + anchorctl.exe（新版）/ anchorstat.exe（旧版） | /proc/anchor_stat、/proc/anchor_path |

逻辑对照：Windows SET_INFORMATION ≈ Linux unlink+rename；
Windows STATUS_ACCESS_DENIED ≈ Linux -EPERM。

## 快速开始（Windows）

详见 `windows/README.md`（构建、注册表、实测结果）。要点：

- **一键安装（推荐，零按键）**：仓库 windows/ 已带编译并签名好的成品（`AnchorCore_signed.sys` / `anchorctl.exe` / `leaf.crt`）。下载 ZIP 解压 → 双击 `windows\一键安装AnchorCore.bat`，自动完成证书导入、测试签名、注册表、启动（默认保护 `C:\锚点.dat`，`-Target` 可改）。卸载双击 `windows\一键卸载AnchorCore.bat`。
- 构建：MSYS2 UCRT64 的 `x86_64-w64-mingw32-gcc` + `osslsigncode` 自签，不需要 Visual Studio / WDK。
- 加载：测试签名模式下 `sc create AnchorCore type= filesys binPath= "...\AnchorCore.sys" start= demand`，
  写 `Instances`（`DefaultInstance`、`Altitude=370000`）与 `Parameters\ProtectedPath`（NT 路径），`sc start AnchorCore`。
- 查询：`anchorctl.exe stats`；卸载：`sc stop AnchorCore`。

## Linux 版为什么偏离任务书的「security_add_hooks」

任务书建议在模块里调用 `security_add_hooks()` 注册 LSM 钩子。核对主线源码后确认这条路
在**可加载模块**里走不通，且 6.8 与 7.1 都成立：

1. `security_add_hooks()` 一直是 `void __init` 且从未 `EXPORT_SYMBOL`
   （v6.8 `security/security.c`；v7.1 `security/lsm_init.c`）。
   `__init` 函数启动结束后内存被释放，模块再调用会跳进已释放内存；未导出符号 insmod 直接报
   Unknown symbol。
2. 旧教程「手动挂进 security_hook_heads」在 7.x 也失效：LSM 已改用 static call 表
   （`static_calls_table`），`security_hook_heads` 符号在 7.1 的 `/proc/kallsyms` 中已不存在。

因此 Linux 版改用 **kretprobe** 挂在主线检查点函数上（均为真实、非 inline、可探针函数）：
`security_path_unlink / path_rename / path_truncate / file_permission / file_open`。
入口取参数 + `d_path()` 比路径，命中则在返回时把返回值改写为 `-EPERM`。
**检查点覆盖任务书要求，仅注册手段不同**，思路在 6.8→7.x 通用。

实测中还修掉两个关键坑（完整输出见 `linux/测试记录.txt`）：

- kretprobe 实例数据 `data_size` 有硬上限 `KRETPROBE_MAX_DATA_SIZE=4096`。最初把三个
  `PATH_MAX` 缓冲放进每个实例（约 12KB），`insmod` 直接报 `Argument list too long`（-E2BIG）；
  已改为实例只留标志位，路径缓冲走 per-cpu 内存，proc 读缓冲改用 kmalloc。
- 带 `O_TRUNC` 的 `dd` 和 shell `>` 会**先把文件截断、再触发 write 检查**，只拦
  `security_file_permission` 时内容已经丢失；因此新增 `security_file_open`，在写/截断
  打开阶段（截断落盘前）就拒绝。

## 快速开始（Linux）

```bash
sudo apt install -y build-essential linux-headers-$(uname -r)
cd linux
sudo ./安装.sh /绝对/路径/锚点.dat   # 编译并加载
sudo ./测试.sh                      # 逐项验收（rm/mv/dd/echo 全被拒，不误伤，可卸载）
sudo ./卸载.sh                      # 解除保护
```

> 若滚动源已没有当前运行内核的头文件（如旧版 Kali），需从对应镜像池安装精确版本的
> `linux-headers-*` / `linux-kbuild-*`，或升级内核并重启后再编译；`/lib/modules/$(uname -r)/build`
> 软链存在且指向匹配版本方可 `make`。

也可不传参加载后用 `echo /绝对/路径 > /proc/anchor_path` 下发；`cat /proc/anchor_stat` 看统计。

## 验证状态

- 实测环境（2026-12-16，Windows）：Windows 10 19041 x64（测试模式）+ 火绒安全软件正在运行的
  VirtualBox 虚拟机。`windows/test_core.ps1` 结果 **PASS=23 / FAIL=0**：`del`、`ren`、`Remove-Item`、
  `FILE_DELETE_ON_CLOSE` 全部被拒；另一目录同名 `锚点.dat` 与普通文件可删；`anchorctl stats` 计数一致；
  `sc stop AnchorCore` 后恢复可删且卸载干净。原始日志：`windows/result_AnchorCore_20261216_PASS.txt`。
- 实测环境（2026-12-16）：Kali GNU/Linux Rolling 2026.3，运行内核 `7.1.5+kali-amd64`，
  匹配头文件 `linux-headers-7.1.5+kali-amd64`（VirtualBox 隔离虚拟机）。
- `linux/测试.sh` 结果 **PASS=12 / FAIL=0**：rm、mv、dd 截断、dd 写入、echo 重定向均被拒，
  文件内容保持 `ORIGINAL-CONTENT`；同名 decoy 与普通文件可删；计数与 dmesg 正常；rmmod 后可删。
- 另验证 `安装.sh` / `卸载.sh`、`/proc/anchor_path` 读取与运行时改写、`/proc/anchor_stat`，
  卸载后无残留模块。原始日志：`linux/测试记录.txt`。
- 代码按 6.8+ 的检查点签名编写，但尚未在其他内核版本逐一实测；若在新版本编译或加载异常，
  请附上 `uname -r` 与原始报错再定位。

## 边界与免责

- 仅用于**本机隔离虚拟机内的安全研究/学习**。按路径保护不防硬链接绕过；kretprobe 极高并发
  可能漏检（nmissed，漏掉即放行），计数见 /proc/anchor_stat。
- 自签/未签模块在开启 Secure Boot 的系统上需先关闭 Secure Boot 或走 MOK 签名。
- Windows 旧版 AnchorMini / AnchorFilter 按文件名匹配会保护所有盘上同名文件；新版 `AnchorCore`
  与 Linux 版均已改为只保护单一完整路径（Windows 端实测 23/23 PASS）。