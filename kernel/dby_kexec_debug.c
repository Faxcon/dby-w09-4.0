// SPDX-License-Identifier: GPL-2.0
/*
 * Boot log for a kernel started through kexec on DBY-W09.
 *
 * There is no serial port, and a hang ends in a reset. With dby.kdbg on the
 * command line, every kernel message goes straight to the console zone of the
 * ramoops region, from parse_early_param() on. The recovery kernel shows it as
 * /sys/fs/pstore/console-ramoops-0 after the reset. ramoops must stay off in
 * this kernel (initcall_blacklist=ramoops_init), it would use the same zone.
 *
 * dby.resetafter=SEC resets through PSCI, before the hardware watchdog does.
 * It first logs where init and every CPU are. A CPU that does not answer is
 * stuck with interrupts off, usually on a register whose clock is off.
 * A panic resets at once. So does a second oops: dump_stack_minidump() oopses
 * itself when the first one comes early, and panic() never gets further.
 */
#include <linux/arm-smccc.h>
#include <linux/console.h>
#include <linux/dby_kexec_debug.h>
#include <linux/delay.h>
#include <linux/init.h>
#include <linux/initrd.h>
#include <linux/io.h>
#include <linux/jiffies.h>
#include <linux/kdebug.h>
#include <linux/kernel.h>
#include <linux/memblock.h>
#include <linux/mm.h>
#include <linux/notifier.h>
#include <linux/psci.h>
#include <linux/pid.h>
#include <linux/pid_namespace.h>
#include <linux/rcupdate.h>
#include <linux/sched/clock.h>
#include <linux/sched/debug.h>
#include <linux/sched/signal.h>
#include <linux/sizes.h>
#include <linux/smp.h>
#include <linux/string.h>
#include <linux/timer.h>
#include <asm/early_ioremap.h>
#include <asm/irq_regs.h>
#include <asm/system_misc.h>
#include <uapi/linux/psci.h>

#define ZONE_PHYS	0xb05c0000UL	/* ramoops@b0500000, after 3 dump records */
#define ZONE_SIG	0x43474244	/* struct persistent_ram_buffer: sig, start, size */
#define ZONE_HDR	12
#define WIN_SIZE	SZ_256K		/* limit of one early_ioremap() slot */
#define WINS		3
#define LOG_SIZE	(WINS * WIN_SIZE - ZONE_HDR)
#define DUMP_SEC	2		/* time for the dump before the reset */

static u8 __iomem *win[WINS];
static u32 wpos, wsize;
static unsigned int reset_after;
bool dby_kdbg_on;
static struct timer_list reset_timer;

static void dby_kdbg_reset(void)
{
	struct arm_smccc_res res;

	mb();	/* the log must reach DRAM first */
	if (psci_ops.conduit == PSCI_CONDUIT_HVC)	/* QEMU */
		arm_smccc_hvc(PSCI_0_2_FN_SYSTEM_RESET, 0, 0, 0, 0, 0, 0, 0, &res);
	else
		arm_smccc_smc(PSCI_0_2_FN_SYSTEM_RESET, 0, 0, 0, 0, 0, 0, 0, &res);
}

static void dby_kdbg_write(struct console *con, const char *s, unsigned int n)
{
	while (n--) {
		u32 off = ZONE_HDR + wpos;

		writeb_relaxed(*s++, win[off / WIN_SIZE] + off % WIN_SIZE);
		if (++wpos == LOG_SIZE)
			wpos = 0;
		if (wsize < LOG_SIZE)
			wsize++;
	}
	/* While the log has not wrapped, start == size reads from offset 0. */
	writel(wpos, win[0] + 4);
	writel(wsize, win[0] + 8);

	if (reset_after &&
	    sched_clock() > (u64)(reset_after + DUMP_SEC) * NSEC_PER_SEC)
		dby_kdbg_reset();
}

static struct console dby_kdbg_con = {
	.name	= "dbykdbg",
	.write	= dby_kdbg_write,
	.flags	= CON_PRINTBUFFER | CON_ENABLED | CON_ANYTIME,
	.index	= -1,
};

static int dby_kdbg_panic(struct notifier_block *nb, unsigned long ev, void *p)
{
	pr_emerg("dby_kdbg: panic, reset\n");
	dby_kdbg_reset();
	return NOTIFY_DONE;
}

static struct notifier_block dby_kdbg_panic_nb = {
	.notifier_call	= dby_kdbg_panic,
	.priority	= INT_MAX,
};

static int dby_kdbg_die(struct notifier_block *nb, unsigned long ev, void *p)
{
	static int count;

	if (ev == DIE_OOPS && ++count > 1) {
		pr_emerg("dby_kdbg: second oops, reset\n");
		dby_kdbg_reset();
	}
	return NOTIFY_DONE;
}

static struct notifier_block dby_kdbg_die_nb = {
	.notifier_call	= dby_kdbg_die,
	.priority	= INT_MAX,
};

/* The last lines of the previous kernel, before its log is overwritten. */
#define ZONE_SIZE	SZ_1M
#define PREV_SIZE	SZ_16K
static char prev_log[PREV_SIZE + 1];

static void __init dby_kdbg_save_prev(void)
{
	u32 start = readl(win[0] + 4), size = readl(win[0] + 8);
	u32 len = min_t(u32, size, PREV_SIZE), i;
	unsigned long phys;
	u8 __iomem *p;

	if (readl(win[0]) != ZONE_SIG || start > ZONE_SIZE - ZONE_HDR ||
	    size > ZONE_SIZE - ZONE_HDR)
		return;
	len = min(len, start);	/* a wrapped log only loses older lines */
	if (!len)
		return;
	phys = ZONE_PHYS + ZONE_HDR + start - len;
	p = early_ioremap(phys, len);
	if (!p)
		return;
	for (i = 0; i < len; i++)
		prev_log[i] = readb_relaxed(p + i);
	early_iounmap(p, len);
}

/* Shown at the start and in the dump: a long log overwrites its start. */
static void dby_kdbg_show_prev(void)
{
	char *s = prev_log, *end;

	while (*s) {
		end = strchrnul(s, '\n');
		if (end != s)
			pr_info("prev| %.*s\n", (int)(end - s), s);
		if (!*end)
			break;
		s = end + 1;
	}
}

static int __init dby_kdbg_setup(char *str)
{
	int i;

	for (i = 0; i < WINS; i++) {
		win[i] = early_ioremap(ZONE_PHYS + i * WIN_SIZE, WIN_SIZE);
		if (!win[i])
			return 0;
	}
	dby_kdbg_save_prev();
	writel(0, win[0] + 4);
	writel(0, win[0] + 8);
	writel(ZONE_SIG, win[0]);
	atomic_notifier_chain_register(&panic_notifier_list, &dby_kdbg_panic_nb);
	register_die_notifier(&dby_kdbg_die_nb);
	register_console(&dby_kdbg_con);
	dby_kdbg_on = true;
	dby_kdbg_show_prev();
	return 0;
}
early_param("dby.kdbg", dby_kdbg_setup);

static int __init dby_kdbg_reset_setup(char *str)
{
	return str ? kstrtouint(str, 0, &reset_after) : -EINVAL;
}
early_param("dby.resetafter", dby_kdbg_reset_setup);

static bool skip_qos;
static char skip_qos_node[32];

bool dby_kdbg_skip_qos(const char *node)
{
	return skip_qos && (!*skip_qos_node ||
			    (node && strstr(node, skip_qos_node)));
}

static int __init dby_kdbg_skip_qos_setup(char *str)
{
	skip_qos = true;
	if (str)
		strlcpy(skip_qos_node, str, sizeof(skip_qos_node));
	return 0;
}
early_param("dby.skipqos", dby_kdbg_skip_qos_setup);

/*
 * A page that the previous kernel handed to TrustZone or to another master
 * stops the CPU that touches it. Read them all, the timeout logs the last one.
 */
static bool ram_scan;
static unsigned long scan_pfn;
static char unpack_name[96];
static unsigned int unpack_files;

static int __init dby_kdbg_ramscan_setup(char *str)
{
	ram_scan = true;
	return 0;
}
early_param("dby.ramscan", dby_kdbg_ramscan_setup);

static void dby_kdbg_scan_range(unsigned long pfn, unsigned long end)
{
	for (; pfn < end; pfn++) {
		WRITE_ONCE(scan_pfn, pfn);
		mb();
		READ_ONCE(*(unsigned long *)pfn_to_kaddr(pfn));
		mb();
	}
}

void dby_kdbg_scan_ram(void)
{
	struct memblock_region *r;
	int cma;

	if (!ram_scan)
		return;
	if (initrd_start) {
		pr_info("dby_kdbg: scan initrd\n");
		dby_kdbg_scan_range(virt_to_pfn(initrd_start),
				    virt_to_pfn(initrd_end - 1) + 1);
	}
	for (cma = 0; cma < 2; cma++) {
		for_each_memblock(memory, r) {
			unsigned long pfn = memblock_region_memory_base_pfn(r);
			unsigned long end = memblock_region_memory_end_pfn(r);

			if (memblock_is_nomap(r))
				continue;
			pr_info("dby_kdbg: scan %s %lx-%lx\n",
				cma ? "cma" : "ram", pfn, end);
			for (; pfn < end; pfn++) {
				struct page *page;

				if (!pfn_valid(pfn))
					continue;
				page = pfn_to_page(pfn);
				if (PageReserved(page) ||
				    is_migrate_cma_page(page) != !!cma)
					continue;
				dby_kdbg_scan_range(pfn, pfn + 1);
			}
		}
	}
	scan_pfn = 0;
	pr_info("dby_kdbg: scan done\n");
}

void dby_kdbg_unpack(const char *name)
{
	if (!dby_kdbg_on)
		return;
	unpack_files++;
	strlcpy(unpack_name, name, sizeof(unpack_name));
}

static DEFINE_PER_CPU(call_single_data_t, dby_csd);
static cpumask_t dby_answered;

static void dby_kdbg_cpu(void *info)
{
	struct pt_regs *regs = get_irq_regs();

	cpumask_set_cpu(smp_processor_id(), &dby_answered);
	pr_emerg("dby_kdbg: cpu %d runs %s/%d\n", smp_processor_id(),
		 current->comm, current->pid);
	if (regs && !is_idle_task(current))
		show_regs(regs);
}

static void dby_kdbg_show_prev(void);

static void dby_kdbg_dump(void)
{
	struct task_struct *p;
	int cpu, i;

	pr_emerg("dby_kdbg: scan pfn %lx, initramfs file %u %s\n",
		 READ_ONCE(scan_pfn), unpack_files, unpack_name);

	rcu_read_lock();
	p = find_task_by_pid_ns(1, &init_pid_ns);
	if (p) {
		pr_emerg("dby_kdbg: init state %ld on_cpu %d cpu %d\n",
			 p->state, p->on_cpu, task_cpu(p));
		sched_show_task(p);
	}
	rcu_read_unlock();

	for_each_online_cpu(cpu) {
		call_single_data_t *csd = &per_cpu(dby_csd, cpu);

		if (cpu == smp_processor_id())
			continue;
		csd->func = dby_kdbg_cpu;
		smp_call_function_single_async(cpu, csd);
		for (i = 0; i < 100 && !cpumask_test_cpu(cpu, &dby_answered); i++)
			mdelay(1);
		if (i == 100)
			pr_emerg("dby_kdbg: cpu %d DOES NOT ANSWER\n", cpu);
	}
	show_state_filter(TASK_UNINTERRUPTIBLE);
	dby_kdbg_show_prev();
}

static void dby_kdbg_timeout(struct timer_list *t)
{
	pr_emerg("dby_kdbg: time is up\n");
	dby_kdbg_dump();
	pr_emerg("dby_kdbg: reset\n");
	dby_kdbg_reset();
}

static bool no_init;

static int __init dby_kdbg_noinit_setup(char *str)
{
	no_init = true;
	return 0;
}
early_param("dby.noinit", dby_kdbg_noinit_setup);

/* The kernel is up. Stop before anything can mount or write to a disk. */
void dby_kdbg_before_init(void)
{
	if (!dby_kdbg_on)
		return;
	pr_emerg("dby_kdbg: kernel is up, init comes next\n");
	if (!no_init)
		return;
	dby_kdbg_dump();
	pr_emerg("dby_kdbg: reset before init\n");
	dby_kdbg_reset();
}

static int __init dby_kdbg_init(void)
{
	if (!win[WINS - 1])
		return 0;
	if (reset_after) {
		timer_setup(&reset_timer, dby_kdbg_timeout, 0);
		mod_timer(&reset_timer, jiffies + reset_after * HZ);
	}
	pr_info("dby_kdbg: logging to ramoops, reset after %u s\n", reset_after);
	return 0;
}
early_initcall(dby_kdbg_init);
