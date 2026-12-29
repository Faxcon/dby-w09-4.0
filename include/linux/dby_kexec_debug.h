/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _LINUX_DBY_KEXEC_DEBUG_H
#define _LINUX_DBY_KEXEC_DEBUG_H

#include <linux/types.h>

#ifdef CONFIG_DBY_KEXEC_DEBUG
void dby_kdbg_before_init(void);	/* dby.noinit: reset, no userspace */
extern bool dby_kdbg_on;	/* dby.kdbg: log every step */
void dby_kdbg_scan_ram(void);	/* dby.ramscan: read one word of every page */
void dby_kdbg_unpack(const char *name);	/* file the initramfs code is at */
bool dby_kdbg_skip_qos(const char *node);	/* dby.skipqos[=node] */
#else
#define dby_kdbg_on		false
static inline void dby_kdbg_before_init(void) { }
#define dby_kdbg_skip_qos(node)	false
static inline void dby_kdbg_scan_ram(void) { }
static inline void dby_kdbg_unpack(const char *name) { }
#endif

#endif
