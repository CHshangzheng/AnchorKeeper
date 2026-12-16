# anchorlinux — Linux 锚点文件保护

保护**单个绝对路径**不被删、改、移，对齐 Windows 版 AnchorMini。2026-12-16 在 Kali `7.1.5+kali-amd64` 实测 `测试.sh` **12/12 通过**（原始输出见 `测试记录.txt`）。

**为何不用任务书的 security_add_hooks：** 它一直是 `void __init` 且未导出（6.8 在 `security/security.c`、7.1 在 `security/lsm_init.c`），.ko 无法调用；7.x 的 LSM 又改用 static call 表，旧 `security_hook_heads` 符号已不存在。

**做法：** 用 kretprobe 挂 5 个真实检查点，命中即在返回时改写为 `-EPERM`：

- `security_path_unlink`：rm / unlinkat
- `security_path_rename`：mv / renameat2（源和目标都查）
- `security_path_truncate`：truncate / ftruncate
- `security_file_permission`：已打开 fd 上的 write
- `security_file_open`：以写 / 截断方式打开

最后一个不能省：`dd`、shell `>` 带的 `O_TRUNC` 会**先清空文件再 write**，只拦 write 时内容已经丢失，必须在 open 阶段、截断落盘前拒绝。

只保护这一个绝对路径（建议 `readlink -f` 规范化），同名文件在别处照常可删。路径经模块参数 `protected_path=` 或写 `/proc/anchor_path` 下发，`/proc/anchor_stat` 查看拒绝计数与 nmissed 漏检，`rmmod` 即解除。局限：不防模块加载前已打开的可写 fd，也不防硬链接绕过（设计如此）。

**用法：** `sudo ./安装.sh /绝对/路径/锚点.dat` → `sudo ./测试.sh` → `sudo ./卸载.sh`。需安装与 `uname -r` 匹配的内核头文件、gcc、make；开启 Secure Boot 时需关闭或自行签名模块。
