/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kernel API compatibility for the out-of-tree r8712u driver.
 * The driver source uses the current (7.x) kernel API; this header
 * maps it back for older kernels (tested range: 6.1 LTS .. 7.3).
 */
#ifndef __R8712U_COMPAT_H
#define __R8712U_COMPAT_H

#include <linux/version.h>
#include <linux/timer.h>
#include <linux/kernel.h>

/* hex helpers (mac_pton, hex_to_bin) moved out of kernel.h into hex.h */
#if __has_include(<linux/hex.h>)
#include <linux/hex.h>
#endif

/* timer_delete*() appeared in 6.2, del_timer*() was removed in 6.15 */
#if LINUX_VERSION_CODE < KERNEL_VERSION(6, 2, 0)
#define timer_delete(t)		del_timer(t)
#define timer_delete_sync(t)	del_timer_sync(t)
#endif

/* from_timer() was renamed to timer_container_of() in 6.16 */
#ifndef timer_container_of
#define timer_container_of(var, callback_timer, timer_fieldname) \
	from_timer(var, callback_timer, timer_fieldname)
#endif

/* get_unaligned_*() moved to <linux/unaligned.h> in 6.12 */
#if __has_include(<linux/unaligned.h>)
#include <linux/unaligned.h>
#else
#include <asm/unaligned.h>
#endif

#endif /* __R8712U_COMPAT_H */
