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
 * A panic resets at once. So does a second oops: dump_stack_minidump() oopses
 * itself when the first one comes early, and panic() never gets further.
 */
#include <linux/arm-smccc.h>
#include <linux/console.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/jiffies.h>
#include <linux/kdebug.h>
#include <linux/kernel.h>
#include <linux/notifier.h>
#include <linux/psci.h>
#include <linux/sched/clock.h>
#include <linux/sizes.h>
#include <linux/timer.h>
#include <asm/early_ioremap.h>
#include <uapi/linux/psci.h>

#define ZONE_PHYS	0xb05c0000UL	/* ramoops@b0500000, after 3 dump records */
#define ZONE_SIG	0x43474244	/* struct persistent_ram_buffer: sig, start, size */
#define ZONE_HDR	12
#define WIN_SIZE	SZ_256K		/* limit of one early_ioremap() slot */
#define WINS		3
#define LOG_SIZE	(WINS * WIN_SIZE - ZONE_HDR)

static u8 __iomem *win[WINS];
static u32 wpos, wsize;
static unsigned int reset_after;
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

	if (reset_after && sched_clock() > (u64)reset_after * NSEC_PER_SEC)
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

static int __init dby_kdbg_setup(char *str)
{
	int i;

	for (i = 0; i < WINS; i++) {
		win[i] = early_ioremap(ZONE_PHYS + i * WIN_SIZE, WIN_SIZE);
		if (!win[i])
			return 0;
	}
	writel(0, win[0] + 4);
	writel(0, win[0] + 8);
	writel(ZONE_SIG, win[0]);
	atomic_notifier_chain_register(&panic_notifier_list, &dby_kdbg_panic_nb);
	register_die_notifier(&dby_kdbg_die_nb);
	register_console(&dby_kdbg_con);
	return 0;
}
early_param("dby.kdbg", dby_kdbg_setup);

static int __init dby_kdbg_reset_setup(char *str)
{
	return str ? kstrtouint(str, 0, &reset_after) : -EINVAL;
}
early_param("dby.resetafter", dby_kdbg_reset_setup);

static void dby_kdbg_timeout(struct timer_list *t)
{
	pr_emerg("dby_kdbg: time is up, reset\n");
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
