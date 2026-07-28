/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_X86_IBS_H
#define _ASM_X86_IBS_H

#include <linux/jump_label.h>
#include <linux/types.h>

#define IBS_SAMPLE_PERIOD	10000

/*
 * Static key that is enabled only when IBS hardware is available AND
 * the user has enabled IBS profiling via sysfs. When disabled (the
 * common case), all IBS-related code in the syscall and NMI entry/exit
 * paths compiles down to a single NOP instruction.
 */
DECLARE_STATIC_KEY_FALSE(ibs_active_key);

void hw_access_profiling_start(unsigned int period);
void hw_access_profiling_stop(void);
void hw_access_profiling_update(bool enable, unsigned int period);
void hw_access_profiling_set_l3miss_only(bool enable);
bool hw_access_profiling_get_l3miss_only(void);
void hw_access_profiling_set_user_only(bool enable);
bool hw_access_profiling_get_user_only(void);
extern bool arch_hw_access_profiling;

#endif /* _ASM_X86_IBS_H */
