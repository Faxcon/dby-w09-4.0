// SPDX-License-Identifier: GPL-2.0
/*
 * Warm-reset RAM flag for switching a dual-LSM recovery kernel between
 * SELinux (default, OrangeFox/TWRP) and AppArmor (Ubuntu Touch / Halium)
 * without reflashing the recovery partition or using kexec.
 *
 * The reserved page at CONFIG_DBY_LSM_WARM_FLAG_ADDR is cleared immediately
 * on early boot so a crash or cold reset always falls back to SELinux.
 */

#define pr_fmt(fmt) "dby_lsm: " fmt

#include <linux/dby_lsm.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <asm/early_ioremap.h>
#ifdef CONFIG_ARM64
#include <asm/cacheflush.h>
#endif

#define DBY_LSM_MAGIC1		0x4442595f4c534d31ULL /* "DBY_LSM1" */
#define DBY_LSM_CHECKSUM_SALT	0x5a3c96e1f0d2b487ULL

#define DBY_LSM_TARGET_NONE	0U
#define DBY_LSM_TARGET_APPARMOR	1U

struct dby_lsm_flag {
	u64 magic1;
	u64 magic2;
	u32 target;
	u32 target_inv;
	u64 checksum;
};

extern char *lsm_names;

static const char *dby_lsm_last_reason = "none";
static struct dby_lsm_flag *dby_lsm_va;
static bool dby_lsm_apparmor;

bool dby_lsm_ubuntu_touch(void)
{
	return dby_lsm_apparmor;
}

static inline void dby_lsm_flush(void *addr, size_t len)
{
	wmb();
#ifdef CONFIG_ARM64
	__flush_dcache_area(addr, len);
#endif
	wmb();
}

static inline u64 dby_lsm_calc_checksum(u32 target)
{
	return DBY_LSM_MAGIC1 ^ (u64)target ^ DBY_LSM_CHECKSUM_SALT;
}

static bool dby_lsm_flag_valid(const struct dby_lsm_flag *f)
{
	if (f->magic1 != DBY_LSM_MAGIC1)
		return false;
	if (f->magic2 != ~DBY_LSM_MAGIC1)
		return false;
	if (f->target_inv != ~f->target)
		return false;
	if (f->checksum != dby_lsm_calc_checksum(f->target))
		return false;
	return true;
}

const char * __init dby_lsm_flag_early_pick(void)
{
	void *va;
	struct dby_lsm_flag copy;
	const char *pick = NULL;

	if (CONFIG_DBY_LSM_WARM_FLAG_SIZE < sizeof(copy))
		return NULL;

	va = early_memremap(CONFIG_DBY_LSM_WARM_FLAG_ADDR,
			    CONFIG_DBY_LSM_WARM_FLAG_SIZE);
	if (!va) {
		pr_warn("early_memremap failed for 0x%llx\n",
			(unsigned long long)CONFIG_DBY_LSM_WARM_FLAG_ADDR);
		return NULL;
	}

	memcpy(&copy, va, sizeof(copy));

	/* Always wipe non-zero contents so stale or partial data cannot stick. */
	if (copy.magic1 || copy.magic2 || copy.target ||
	    copy.target_inv || copy.checksum) {
		memset(va, 0, sizeof(copy));
		dby_lsm_flush(va, sizeof(copy));
	}

	early_memunmap(va, CONFIG_DBY_LSM_WARM_FLAG_SIZE);

	if (dby_lsm_flag_valid(&copy) && copy.target == DBY_LSM_TARGET_APPARMOR) {
		pick = "apparmor";
		dby_lsm_last_reason = "warm-flag-apparmor";
		dby_lsm_apparmor = true;
		pr_info("warm flag matched: selecting apparmor\n");
	} else if (copy.magic1 == DBY_LSM_MAGIC1) {
		dby_lsm_last_reason = "warm-flag-invalid";
		pr_warn("warm flag corrupted: keeping default LSM\n");
	}

	return pick;
}

static const char *dby_lsm_pending_str(void)
{
	struct dby_lsm_flag copy;

	if (!dby_lsm_va)
		return "unmapped";

	memcpy(&copy, dby_lsm_va, sizeof(copy));
	if (!copy.magic1 && !copy.magic2 && !copy.target &&
	    !copy.target_inv && !copy.checksum)
		return "none";

	if (dby_lsm_flag_valid(&copy) && copy.target == DBY_LSM_TARGET_APPARMOR)
		return "apparmor";

	return "invalid";
}

static int dby_lsm_proc_show(struct seq_file *m, void *v)
{
	seq_printf(m, "active=%s\n", lsm_names ? lsm_names : "unknown");
	seq_printf(m, "flag_addr=0x%llx\n",
		   (unsigned long long)CONFIG_DBY_LSM_WARM_FLAG_ADDR);
	seq_printf(m, "last=%s\n", dby_lsm_last_reason);
	seq_printf(m, "pending=%s\n", dby_lsm_pending_str());
	return 0;
}

static int dby_lsm_proc_open(struct inode *inode, struct file *file)
{
	return single_open(file, dby_lsm_proc_show, NULL);
}

static ssize_t dby_lsm_proc_write(struct file *file, const char __user *ubuf,
				  size_t count, loff_t *ppos)
{
	char buf[32];
	size_t len;
	struct dby_lsm_flag f;

	if (!dby_lsm_va)
		return -ENODEV;

	if (count == 0)
		return 0;
	if (count >= sizeof(buf))
		return -EINVAL;

	if (copy_from_user(buf, ubuf, count))
		return -EFAULT;
	buf[count] = '\0';

	len = strnlen(buf, sizeof(buf));
	while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r'))
		buf[--len] = '\0';

	if (!strcmp(buf, "apparmor")) {
		f.magic1 = DBY_LSM_MAGIC1;
		f.magic2 = ~DBY_LSM_MAGIC1;
		f.target = DBY_LSM_TARGET_APPARMOR;
		f.target_inv = ~DBY_LSM_TARGET_APPARMOR;
		f.checksum = dby_lsm_calc_checksum(DBY_LSM_TARGET_APPARMOR);
		memcpy(dby_lsm_va, &f, sizeof(f));
		dby_lsm_flush(dby_lsm_va, sizeof(f));
		pr_info("warm flag armed: apparmor\n");
	} else if (!strcmp(buf, "selinux") || !strcmp(buf, "clear")) {
		memset(dby_lsm_va, 0, sizeof(f));
		dby_lsm_flush(dby_lsm_va, sizeof(f));
		pr_info("warm flag cleared\n");
	} else {
		return -EINVAL;
	}

	return count;
}

static const struct file_operations dby_lsm_proc_fops = {
	.owner = THIS_MODULE,
	.open = dby_lsm_proc_open,
	.read = seq_read,
	.write = dby_lsm_proc_write,
	.llseek = seq_lseek,
	.release = single_release,
};

static int __init dby_lsm_flag_init(void)
{
	void *va;

	if (CONFIG_DBY_LSM_WARM_FLAG_SIZE < sizeof(struct dby_lsm_flag))
		return -EINVAL;

	va = memremap(CONFIG_DBY_LSM_WARM_FLAG_ADDR,
		      CONFIG_DBY_LSM_WARM_FLAG_SIZE, MEMREMAP_WB);
	if (!va) {
		pr_err("memremap failed for 0x%llx\n",
		       (unsigned long long)CONFIG_DBY_LSM_WARM_FLAG_ADDR);
		return -ENOMEM;
	}

	dby_lsm_va = va;
	if (!proc_create("dby_lsm", 0600, NULL, &dby_lsm_proc_fops)) {
		memunmap(va);
		dby_lsm_va = NULL;
		pr_err("failed to create /proc/dby_lsm\n");
		return -ENOMEM;
	}

	pr_info("ready at /proc/dby_lsm (addr=0x%llx, size=0x%x)\n",
		(unsigned long long)CONFIG_DBY_LSM_WARM_FLAG_ADDR,
		CONFIG_DBY_LSM_WARM_FLAG_SIZE);
	return 0;
}
late_initcall(dby_lsm_flag_init);
