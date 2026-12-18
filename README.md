# AnchorKeeper

> ## ⚠️ 重要安全与授权声明
>
> 本项目包含运行于操作系统内核层的实验性代码，**仅可在本人拥有、或已获得明确授权的隔离虚拟机 / 测试机中，用于防御性安全学习、内核编程研究和自测**。
>
> 禁止将本项目用于未经授权的文件锁定、访问控制、监控、持久化、对抗安全软件、规避检测、破坏数据，或影响其他用户与设备。
>
> 内核模块或文件系统过滤驱动可能导致系统崩溃、无法启动、安全策略失效或数据丢失。加载前请使用虚拟机快照并备份重要数据；不要在日常主力机或生产环境直接加载未审计代码。
>
> 完整声明见 [DISCLAIMER.md](DISCLAIMER.md)。

AnchorKeeper 是一个以 **Linux 内核模块为主实现**的文件访问控制学习项目，用于验证如何在内核检查点对指定路径的删除、改名、截断和写入操作返回拒绝。`windows/` 目录仅保留早期 Windows minifilter 源码与历史测试材料，作为设计对照，**不是当前主维护版本，也不建议直接部署**。

## 目录结构

| 目录 | 状态 | 说明 |
| --- | --- | --- |
| [`linux/`](linux/) | **主实现，已在隔离虚拟机实测** | `anchorlinux.ko`，按完整绝对路径保护单个目标文件 |
| [`windows/`](windows/) | 旧版实验源码，仅作参考 | 保留 C 源码、测试脚本和历史记录；最新版本已移除二进制、测试证书/私钥和一键安装脚本 |

## Linux 快速开始

环境要求：与当前运行内核版本完全匹配的 `linux-headers`、`gcc`、`make`。

```bash
cd linux

# 编译、加载并指定要保护的绝对路径
sudo ./安装.sh /absolute/path/锚点.dat

# 在隔离测试环境中执行验收脚本
sudo ./测试.sh

# 卸载模块，解除保护
sudo ./卸载.sh
```

也可以先加载，再通过 proc 节点下发路径：

```bash
sudo insmod anchorlinux.ko
echo /absolute/path/锚点.dat | sudo tee /proc/anchor_path
cat /proc/anchor_stat
```

> 若滚动软件源已经没有当前运行内核对应的头文件，需要从镜像池安装精确版本的 `linux-headers-*` 与 `linux-kbuild-*`，或升级内核并进入新内核后再编译。

## 已验证状态

- 测试环境：Kali GNU/Linux Rolling 2026.3，内核 `7.1.5+kali-amd64`，匹配头文件，VirtualBox 隔离虚拟机。
- `linux/测试.sh` 结果为 **PASS=12 / FAIL=0**，覆盖删除、改名、截断、写入、重定向、同名文件误伤检查和卸载恢复。
- 其他内核版本、发行版和高并发场景未逐一验证；编译或加载失败时应保留 `uname -r`、内核日志和完整报错。

## 实现方式

Linux 版本通过 kretprobe 挂载以下内核检查点：

- `security_path_unlink`：删除；
- `security_path_rename`：改名；
- `security_path_truncate`：截断；
- `security_file_permission`：已打开文件上的写入权限检查；
- `security_file_open`：以写入或截断方式打开文件。

命中受保护路径时，在返回阶段将结果改写为 `-EPERM`。运行时统计和路径配置通过 `/proc/anchor_stat`、`/proc/anchor_path` 提供。

## 已知局限

- 只匹配规范化后的单个绝对路径，不保护同名文件，也不覆盖所有可能的硬链接路径。
- 模块加载前已经打开的可写文件描述符不在打开检查范围内。
- kretprobe 在极高并发下可能出现探测遗漏；遗漏计数可在 `/proc/anchor_stat` 中查看。
- 它是内核学习实验，不能替代文件权限、备份、加密、审计或正式的数据防篡改方案。
- 启用 Secure Boot 的系统可能拒绝加载未签名模块；应使用受支持的签名流程，或仅在隔离测试 VM 中调整测试策略。

## 许可证与免责

本项目按“现状”提供，不保证代码适用于任何特定用途。使用者需自行确保操作符合所在地法律法规、设备所有权和授权范围。详见 [DISCLAIMER.md](DISCLAIMER.md)。
