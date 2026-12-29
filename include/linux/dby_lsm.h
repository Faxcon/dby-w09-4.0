/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _LINUX_DBY_LSM_H
#define _LINUX_DBY_LSM_H

#include <linux/types.h>

#ifdef CONFIG_DBY_LSM_WARM_FLAG
/* Started for Ubuntu Touch (true) or for OrangeFox/TWRP (false) */
bool dby_lsm_ubuntu_touch(void);
#else
static inline bool dby_lsm_ubuntu_touch(void) { return false; }
#endif

#endif
