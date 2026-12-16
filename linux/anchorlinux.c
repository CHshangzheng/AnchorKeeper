// SPDX-License-Identifier: GPL-2.0
/*
 * anchorlinux.c — Linux 版「锚点」文件保护内核模块（AnchorKeeper / linux）
 *
 * 目标：让一个指定绝对路径的文件「删不掉、改不了、移不走」，
 *       效果对齐 Windows 版 AnchorMini.sys（minifilter 拦 IRP_MJ_SET_INFORMATION）。
 *
 * ===================== 实现机制（与任务书的差异，务必读） =====================
 * 任务书建议「模块里调用 security_add_hooks() 注册 LSM 钩子」。经核对主线源码，
 * 这条路在可加载模块(.ko)里走不通，原因有二，且 6.8 与 7.1 都成立：
 *
 *   1) security_add_hooks() 一直是 `void __init`，且从未 EXPORT_SYMBOL：
 *      - v6.8  security/security.c
 *      - v7.1  security/lsm_init.c:369
 *      __init 函数在启动结束后内存即被释放，模块加载时再调用会跳进已释放内存；
 *      未导出符号 insmod 也会直接报 Unknown symbol。
 *   2) 旧教程「手动把钩子挂进 security_hook_heads」在新内核也失效：
 *      7.x 的 LSM 已改用 static call 表（static_calls_table），
 *      security_hook_heads 这个符号在 7.1 的 /proc/kallsyms 里已不存在。
 *
 * 因此本模块改用 **kretprobe（返回探针）** 直接挂在任务书点名的那几个主线
 * security_* 检查点函数上（它们都是真实、非 inline、可被 kprobe 的函数）：
 *
 *      security_path_unlink      ← 拦 rm / unlink / unlinkat
 *      security_path_rename      ← 拦 mv / rename / renameat2（源和目标都查）
 *      security_path_truncate    ← 拦 truncate/ftruncate 清空
 *      security_file_permission  ← 拦已打开 fd 上的 write（mask 含 MAY_WRITE 时）
 *      security_file_open        ← 拦“以写/截断方式打开”（关键：O_TRUNC 在真正
 *                                   write 之前就会清空文件，只拦 write 会丢内容，
 *                                   必须在 open 阶段、截断发生前拒绝）
 *
 * 做法：entry_handler 在函数入口取参数、用 d_path() 解析真实绝对路径并与受保护
 * 路径比对，命中则在 per-instance 数据里打标记；handler 在函数返回时把返回值
 * 改写为 -EPERM（x86_64 即 regs->ax），调用方就此看到「Operation not permitted」。
 * 检查点与任务书完全一致，只是注册手段从「LSM 注册」换成「kretprobe 拦截」，
 * 这是 6.8 → 7.1 全版本通用、且唯一能从 .ko 稳定生效的办法。
 *
 * 边界（与 Windows 旧版按文件名匹配不同）：只保护「那一个绝对路径」，
 * 同名文件在别处照常可删。路径须为规范化绝对路径（readlink -f 的结果）。
 * 已知局限：kretprobe 在极高并发下可能漏掉个别实例(nmissed)，漏掉即放行，
 * 计数见 /proc/anchor_stat；按路径保护天然不防硬链接绕过（设计如此）。
 *
 * 编译：make    加载：sudo insmod anchorlinux.ko protected_path=/绝对/路径/锚点.dat
 * 卸载：sudo rmmod anchorlinux   （卸载后文件恢复可删）
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/version.h>
#include <linux/kprobes.h>
#include <linux/ptrace.h>
#include <linux/fs.h>
#include <linux/path.h>
#include <linux/dcache.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/uaccess.h>
#include <linux/string.h>
#include <linux/spinlock.h>
#include <linux/atomic.h>
#include <linux/errno.h>
#include <linux/limits.h>
#include <linux/sched.h>
#include <linux/percpu.h>
#include <linux/slab.h>
#include <linux/fcntl.h>

#define ANCHOR_NAME "anchorlinux"
#define PATHBUF PATH_MAX

/* ---------------- 受保护路径（可运行时改） ---------------- */
static char g_path[PATHBUF] = "";
static DEFINE_SPINLOCK(g_path_lock);

static char *protected_path = "";
module_param(protected_path, charp, 0444);
MODULE_PARM_DESC(protected_path, "要保护的绝对路径，例如 /home/kali/锚点.dat");

/* ---------------- 统计 ---------------- */
static atomic_t deny_total   = ATOMIC_INIT(0);
static atomic_t deny_unlink  = ATOMIC_INIT(0);
static atomic_t deny_rename  = ATOMIC_INIT(0);
static atomic_t deny_trunc   = ATOMIC_INIT(0);
static atomic_t deny_write   = ATOMIC_INIT(0);
static atomic_t deny_open    = ATOMIC_INIT(0);

/* 0 unlink 1 rename 2 truncate 3 write 4 open_for_write */
static const char *const op_name[5] = {
	"unlink", "rename", "truncate", "write", "open_write"
};

/*
 * 每个在飞实例的私有数据。
 * 注意：kretprobe 对 data_size 有硬上限 KRETPROBE_MAX_DATA_SIZE=4096
 * （include/linux/kprobes.h；register_kretprobe() 超限直接返回 -E2BIG，
 * insmod 报 “Argument list too long”）。所以这里只放标量；d_path() 的
 * 大缓冲改用 per-cpu 内存 anchor_dbuf。
 */
struct anchor_kdata {
	int deny;
	int which;			/* 0 unlink 1 rename 2 truncate 3 write */
};

/* d_path() 输出缓冲：每 CPU 一份；探针入口由 get_cpu_ptr 关抢占，无需另加锁 */
static char __percpu *anchor_dbuf;

/* 在锁内把受保护路径拷出，返回长度；<0 表示过长/未设置 */
static ssize_t anchor_get_path(char *out, size_t outlen)
{
	unsigned long flags;
	ssize_t n;

	spin_lock_irqsave(&g_path_lock, flags);
	n = strscpy(out, g_path, outlen);
	spin_unlock_irqrestore(&g_path_lock, flags);
	return n;
}

/*
 * 解析 p 的真实绝对路径并与受保护路径比对。
 * dbuf 必须是调用者通过 get_cpu_ptr(anchor_dbuf) 取得的本 CPU 缓冲。
 * 命中返回 dbuf 内的路径字符串（调用者应在 put_cpu_ptr 前用完/打印），
 * 未命中、未配置路径或解析失败返回 NULL。
 */
static const char *anchor_match(const struct path *p, char *dbuf)
{
	char *res;
	bool hit = false;
	unsigned long flags;

	res = d_path(p, dbuf, PATHBUF);
	if (IS_ERR(res))
		return NULL;

	spin_lock_irqsave(&g_path_lock, flags);
	if (g_path[0] != '\0' && strcmp(res, g_path) == 0)
		hit = true;
	spin_unlock_irqrestore(&g_path_lock, flags);

	return hit ? res : NULL;
}

/* ---------------- 入口探针：取参数、比路径、打标记 ---------------- */
static int entry_unlink(struct kretprobe_instance *ri, struct pt_regs *regs)
{
	struct anchor_kdata *d = (struct anchor_kdata *)ri->data;
	const struct path *dir = (const struct path *)regs_get_kernel_argument(regs, 0);
	struct dentry *dentry  = (struct dentry *)regs_get_kernel_argument(regs, 1);
	struct path p;
	char *dbuf;
	const char *hit;

	d->deny = 0;
	d->which = 0;
	if (!dir || !dentry)
		return 0;
	p.mnt = dir->mnt;
	p.dentry = dentry;

	dbuf = get_cpu_ptr(anchor_dbuf);
	hit = anchor_match(&p, dbuf);
	if (hit) {
		d->deny = 1;
		pr_info(ANCHOR_NAME ": DENY %s path=%s pid=%d comm=%s\n",
			op_name[0], hit, current->pid, current->comm);
	}
	put_cpu_ptr(anchor_dbuf);
	return 0;
}

static int entry_rename(struct kretprobe_instance *ri, struct pt_regs *regs)
{
	struct anchor_kdata *d = (struct anchor_kdata *)ri->data;
	const struct path *old_dir = (const struct path *)regs_get_kernel_argument(regs, 0);
	struct dentry *old_dentry  = (struct dentry *)regs_get_kernel_argument(regs, 1);
	const struct path *new_dir = (const struct path *)regs_get_kernel_argument(regs, 2);
	struct dentry *new_dentry  = (struct dentry *)regs_get_kernel_argument(regs, 3);
	struct path p;
	char *dbuf;
	const char *hit;

	d->deny = 0;
	d->which = 1;

	dbuf = get_cpu_ptr(anchor_dbuf);

	/* 源被移走 */
	if (old_dir && old_dentry) {
		p.mnt = old_dir->mnt;
		p.dentry = old_dentry;
		hit = anchor_match(&p, dbuf);
		if (hit) {
			d->deny = 1;
			pr_info(ANCHOR_NAME ": DENY %s path=%s pid=%d comm=%s\n",
				op_name[1], hit, current->pid, current->comm);
		}
	}
	/* 目标被改名覆盖（rename 到受保护路径同样要拦） */
	if (!d->deny && new_dir && new_dentry) {
		p.mnt = new_dir->mnt;
		p.dentry = new_dentry;
		hit = anchor_match(&p, dbuf);
		if (hit) {
			d->deny = 1;
			pr_info(ANCHOR_NAME ": DENY %s path=%s pid=%d comm=%s\n",
				op_name[1], hit, current->pid, current->comm);
		}
	}

	put_cpu_ptr(anchor_dbuf);
	return 0;
}

static int entry_truncate(struct kretprobe_instance *ri, struct pt_regs *regs)
{
	struct anchor_kdata *d = (struct anchor_kdata *)ri->data;
	const struct path *p = (const struct path *)regs_get_kernel_argument(regs, 0);
	char *dbuf;
	const char *hit;

	d->deny = 0;
	d->which = 2;
	if (!p)
		return 0;

	dbuf = get_cpu_ptr(anchor_dbuf);
	hit = anchor_match(p, dbuf);
	if (hit) {
		d->deny = 1;
		pr_info(ANCHOR_NAME ": DENY %s path=%s pid=%d comm=%s\n",
			op_name[2], hit, current->pid, current->comm);
	}
	put_cpu_ptr(anchor_dbuf);
	return 0;
}

static int entry_write(struct kretprobe_instance *ri, struct pt_regs *regs)
{
	struct anchor_kdata *d = (struct anchor_kdata *)ri->data;
	struct file *file = (struct file *)regs_get_kernel_argument(regs, 0);
	int mask = (int)regs_get_kernel_argument(regs, 1);
	char *dbuf;
	const char *hit;

	d->deny = 0;
	d->which = 3;
	if (!(mask & MAY_WRITE))	/* 读操作直接放过，降低热路径开销 */
		return 0;
	if (!file)
		return 0;

	dbuf = get_cpu_ptr(anchor_dbuf);
	hit = anchor_match(&file->f_path, dbuf);
	if (hit) {
		d->deny = 1;
		pr_info(ANCHOR_NAME ": DENY %s path=%s pid=%d comm=%s\n",
			op_name[3], hit, current->pid, current->comm);
	}
	put_cpu_ptr(anchor_dbuf);
	return 0;
}

/*
 * 打开阶段拦截：带 O_TRUNC 的 dd / shell 重定向会先把文件截断，再在实际
 * write 时才触发 security_file_permission——只拦 write 已经晚了（内容被清空）。
 * 因此在 security_file_open（早于 O_TRUNC 落盘）对“以写方式打开受保护文件”
 * 直接返回 -EPERM。只读打开（cat 等）放行。
 */
static int entry_open(struct kretprobe_instance *ri, struct pt_regs *regs)
{
	struct anchor_kdata *d = (struct anchor_kdata *)ri->data;
	struct file *file = (struct file *)regs_get_kernel_argument(regs, 0);
	char *dbuf;
	const char *hit;

	d->deny = 0;
	d->which = 4;
	if (!file)
		return 0;
	if ((file->f_flags & O_ACCMODE) == O_RDONLY)
		return 0;		/* 只读：不解析路径，读操作零开销 */

	dbuf = get_cpu_ptr(anchor_dbuf);
	hit = anchor_match(&file->f_path, dbuf);
	if (hit) {
		d->deny = 1;
		pr_info(ANCHOR_NAME ": DENY %s path=%s pid=%d comm=%s\n",
			op_name[4], hit, current->pid, current->comm);
	}
	put_cpu_ptr(anchor_dbuf);
	return 0;
}

/* ---------------- 返回探针：命中则把返回值改成 -EPERM ---------------- */
static int ret_handler(struct kretprobe_instance *ri, struct pt_regs *regs)
{
	struct anchor_kdata *d = (struct anchor_kdata *)ri->data;

	if (!d->deny)
		return 0;
	regs_set_return_value(regs, (unsigned long)(-EPERM));
	atomic_inc(&deny_total);
	switch (d->which) {
	case 0: atomic_inc(&deny_unlink); break;
	case 1: atomic_inc(&deny_rename); break;
	case 2: atomic_inc(&deny_trunc);  break;
	case 3: atomic_inc(&deny_write);  break;
	case 4: atomic_inc(&deny_open);   break;
	}
	return 0;
}

/* ---------------- 五个 kretprobe ---------------- */
static struct kretprobe kp_unlink = {
	.kp.symbol_name = "security_path_unlink",
	.handler        = ret_handler,
	.entry_handler  = entry_unlink,
	.data_size      = sizeof(struct anchor_kdata),
	.maxactive      = 32,
};
static struct kretprobe kp_rename = {
	.kp.symbol_name = "security_path_rename",
	.handler        = ret_handler,
	.entry_handler  = entry_rename,
	.data_size      = sizeof(struct anchor_kdata),
	.maxactive      = 32,
};
static struct kretprobe kp_truncate = {
	.kp.symbol_name = "security_path_truncate",
	.handler        = ret_handler,
	.entry_handler  = entry_truncate,
	.data_size      = sizeof(struct anchor_kdata),
	.maxactive      = 32,
};
static struct kretprobe kp_write = {
	.kp.symbol_name = "security_file_permission",
	.handler        = ret_handler,
	.entry_handler  = entry_write,
	.data_size      = sizeof(struct anchor_kdata),
	.maxactive      = 128,
};
static struct kretprobe kp_open = {
	.kp.symbol_name = "security_file_open",
	.handler        = ret_handler,
	.entry_handler  = entry_open,
	.data_size      = sizeof(struct anchor_kdata),
	.maxactive      = 128,
};

/* ---------------- /proc/anchor_path：读/写受保护路径 ---------------- */
static ssize_t anchor_path_read(struct file *f, char __user *ubuf,
				size_t len, loff_t *off)
{
	char *tmp;
	ssize_t n;
	int ret;

	tmp = kmalloc(PATHBUF + 2, GFP_KERNEL);
	if (!tmp)
		return -ENOMEM;

	n = anchor_get_path(tmp, PATHBUF);
	if (n < 0)
		n = 0;
	tmp[n] = '\n';
	ret = simple_read_from_buffer(ubuf, len, off, tmp, n + 1);
	kfree(tmp);
	return ret;
}

static ssize_t anchor_path_write(struct file *f, const char __user *ubuf,
				 size_t len, loff_t *off)
{
	char *tmp;
	unsigned long flags;
	size_t orig = len;
	int ret = 0;

	if (len == 0 || len >= PATHBUF)
		return -EINVAL;

	tmp = kmalloc(PATHBUF, GFP_KERNEL);
	if (!tmp)
		return -ENOMEM;

	if (copy_from_user(tmp, ubuf, len)) {
		ret = -EFAULT;
		goto out;
	}
	tmp[len] = '\0';
	while (len > 0 && (tmp[len - 1] == '\n' || tmp[len - 1] == '\r' ||
			   tmp[len - 1] == ' '  || tmp[len - 1] == '\t'))
		tmp[--len] = '\0';
	if (len > 0 && tmp[0] != '/') {
		ret = -EINVAL;
		goto out;
	}

	spin_lock_irqsave(&g_path_lock, flags);
	strscpy(g_path, tmp, sizeof(g_path));
	spin_unlock_irqrestore(&g_path_lock, flags);

	pr_info(ANCHOR_NAME ": protected_path set to %s\n", len ? tmp : "(none)");
	kfree(tmp);
	return orig;

out:
	kfree(tmp);
	return ret;
}

static const struct proc_ops anchor_path_ops = {
	.proc_read  = anchor_path_read,
	.proc_write = anchor_path_write,
	.proc_lseek = default_llseek,
};

/* ---------------- /proc/anchor_stat：状态/拒绝计数/漏检 ---------------- */
static int anchor_stat_show(struct seq_file *m, void *v)
{
	char *tmp;
	ssize_t n;

	tmp = kmalloc(PATHBUF, GFP_KERNEL);
	if (!tmp)
		return -ENOMEM;
	n = anchor_get_path(tmp, PATHBUF);

	seq_printf(m, "state: active\n");
	seq_printf(m, "protected_path: %s\n", n > 0 ? tmp : "(none)");
	seq_printf(m, "deny_total: %d\n",   atomic_read(&deny_total));
	seq_printf(m, "deny_unlink: %d\n",  atomic_read(&deny_unlink));
	seq_printf(m, "deny_rename: %d\n",  atomic_read(&deny_rename));
	seq_printf(m, "deny_truncate: %d\n", atomic_read(&deny_trunc));
	seq_printf(m, "deny_write: %d\n",   atomic_read(&deny_write));
	seq_printf(m, "deny_open: %d\n",    atomic_read(&deny_open));
	seq_printf(m, "missed_unlink: %u\n",   kp_unlink.nmissed);
	seq_printf(m, "missed_rename: %u\n",   kp_rename.nmissed);
	seq_printf(m, "missed_truncate: %u\n", kp_truncate.nmissed);
	seq_printf(m, "missed_write: %u\n",    kp_write.nmissed);
	seq_printf(m, "missed_open: %u\n",     kp_open.nmissed);

	kfree(tmp);
	return 0;
}

static int anchor_stat_open(struct inode *ino, struct file *f)
{
	return single_open(f, anchor_stat_show, NULL);
}

static const struct proc_ops anchor_stat_ops = {
	.proc_open    = anchor_stat_open,
	.proc_read    = seq_read,
	.proc_lseek   = seq_lseek,
	.proc_release = single_release,
};

/* ---------------- 加载 / 卸载 ---------------- */
static struct proc_dir_entry *proc_path, *proc_stat;

static int __init anchor_init(void)
{
	int ret;

	if (protected_path[0]) {
		if (protected_path[0] != '/') {
			pr_err(ANCHOR_NAME ": protected_path 必须是绝对路径\n");
			return -EINVAL;
		}
		strscpy(g_path, protected_path, sizeof(g_path));
	}

	anchor_dbuf = __alloc_percpu(PATHBUF, 1);
	if (!anchor_dbuf)
		return -ENOMEM;

	ret = register_kretprobe(&kp_unlink);
	if (ret) {
		pr_err(ANCHOR_NAME ": register unlink failed %d\n", ret);
		goto err_dbuf;
	}
	ret = register_kretprobe(&kp_rename);
	if (ret) {
		pr_err(ANCHOR_NAME ": register rename failed %d\n", ret);
		goto err_unlink;
	}
	ret = register_kretprobe(&kp_truncate);
	if (ret) {
		pr_err(ANCHOR_NAME ": register truncate failed %d\n", ret);
		goto err_rename;
	}
	ret = register_kretprobe(&kp_write);
	if (ret) {
		pr_err(ANCHOR_NAME ": register write failed %d\n", ret);
		goto err_trunc;
	}
	ret = register_kretprobe(&kp_open);
	if (ret) {
		pr_err(ANCHOR_NAME ": register open failed %d\n", ret);
		goto err_write;
	}

	proc_path = proc_create("anchor_path", 0644, NULL, &anchor_path_ops);
	proc_stat = proc_create("anchor_stat", 0444, NULL, &anchor_stat_ops);
	if (!proc_path || !proc_stat) {
		ret = -ENOMEM;
		goto err_proc;
	}

	pr_info(ANCHOR_NAME ": loaded, protected_path=%s\n",
		g_path[0] ? g_path : "(none)");
	return 0;

err_proc:
	if (proc_path) remove_proc_entry("anchor_path", NULL);
	if (proc_stat) remove_proc_entry("anchor_stat", NULL);
	unregister_kretprobe(&kp_open);
err_write:
	unregister_kretprobe(&kp_write);
err_trunc:
	unregister_kretprobe(&kp_truncate);
err_rename:
	unregister_kretprobe(&kp_rename);
err_unlink:
	unregister_kretprobe(&kp_unlink);
err_dbuf:
	free_percpu(anchor_dbuf);
	return ret;
}

static void __exit anchor_exit(void)
{
	remove_proc_entry("anchor_stat", NULL);
	remove_proc_entry("anchor_path", NULL);
	unregister_kretprobe(&kp_open);
	unregister_kretprobe(&kp_write);
	unregister_kretprobe(&kp_truncate);
	unregister_kretprobe(&kp_rename);
	unregister_kretprobe(&kp_unlink);
	free_percpu(anchor_dbuf);
	pr_info(ANCHOR_NAME ": unloaded, total_denies=%d\n",
		atomic_read(&deny_total));
}

module_init(anchor_init);
module_exit(anchor_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("AnchorKeeper");
MODULE_DESCRIPTION("Protect one absolute path from unlink/rename/truncate/write/truncating-open via kretprobe on mainline security_* checkpoints");
MODULE_VERSION("1.0");
