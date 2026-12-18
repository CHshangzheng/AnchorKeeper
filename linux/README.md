# anchorlinux — Linux 指定路径文件保护模块

> 仅可在本人所有或已获明确授权的隔离虚拟机中用于内核学习与防御性自测。加载内核模块可能导致系统崩溃或数据丢失，详见根目录 [DISCLAIMER.md](../DISCLAIMER.md)。

`anchorlinux.ko` 是 AnchorKeeper 的 **Linux 主实现**，用于对单个绝对路径的删除、改名、截断和写入等常见操作返回拒绝。

## 环境要求

- Linux 内核头文件与当前运行内核版本匹配；
- `gcc`、`make`；
- 加载/卸载模块需要 root 权限；
- 启用 Secure Boot 时，需要使用受支持的模块签名流程，或仅在隔离测试 VM 中调整测试策略。

## 编译、测试与卸载

```bash
# 编译并加载，TARGET 必须是绝对路径
sudo ./安装.sh /absolute/path/锚点.dat

# 执行验收测试
sudo ./测试.sh

# 卸载模块
sudo ./卸载.sh
```

不传路径时，安装脚本默认使用当前目录下的 `锚点.dat`。也可以在加载后通过 proc 节点配置：

```bash
echo /absolute/path/锚点.dat | sudo tee /proc/anchor_path
cat /proc/anchor_stat
```

## 实现方式

模块通过 kretprobe 挂载以下检查点：

- `security_path_unlink`；
- `security_path_rename`；
- `security_path_truncate`；
- `security_file_permission`；
- `security_file_open`。

命中目标路径时，在函数返回阶段将返回值改写为 `-EPERM`。其中打开阶段检查用于在 `O_TRUNC` 截断实际落盘前拒绝写打开请求。

## 实测状态

2026-12-16 在 Kali GNU/Linux Rolling 2026.3、内核 `7.1.5+kali-amd64` 和匹配头文件环境中，`测试.sh` 为 **PASS=12 / FAIL=0**。原始输出见 `测试记录.txt`。

该结果只代表上述测试内核与测试场景，不代表所有发行版、内核版本、文件系统或高并发场景均已验证。

## 已知限制

- 只匹配规范化后的单个绝对路径；
- 不防御通过其他硬链接路径执行的操作；
- 模块加载前已经打开的可写文件描述符不受打开检查覆盖；
- 极高并发下 kretprobe 可能出现探测遗漏，`nmissed` 计数可通过 `/proc/anchor_stat` 查看；
- `rmmod anchorlinux` 后保护解除，模块不提供开机持久化安装。
