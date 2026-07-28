/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _LINUX_KIBSPROMOTED_H
#define _LINUX_KIBSPROMOTED_H

#include <linux/bits.h>
#include <linux/types.h>

#define IBS_SAMPLE_ATTR_REMOTE	BIT(0)
#define IBS_SAMPLE_ATTR_DC_MISS	BIT(1)
#define IBS_SAMPLE_ATTR_L2_MISS	BIT(2)
#define IBS_SAMPLE_ATTR_L3_MISS	BIT(3)

struct kibspromoted_sample {
	unsigned long pfn;
	unsigned long time;	/* jiffies when accessed */
	int nid;		/* accessing node ID, if known */
	pid_t pid;		/* thread ID */
	pid_t tgid;		/* thread-group ID (user-visible PID) */
	u64 task_cgroup_id;	/* current task memcg cgroup id at sample time */
	u64 paddr;		/* physical address associated with access */
	u64 laddr;		/* linear address reported by IBS */
	u64 rip;		/* instruction pointer reported by IBS */
	u16 data_src;		/* encoded IBS data source */
	u16 attributes;		/* IBS_SAMPLE_ATTR_* flags */
	u16 latency;		/* DC miss latency if available */
	bool kernel_mode;	/* true when sample was taken in kernel mode */
};

#ifdef CONFIG_X86
bool kibspromoted_submit(const struct kibspromoted_sample *sample);
bool ibs_dropbehind_current(void);
void ibs_set_cgroup_filter(u64 cgroup_id);
u64 ibs_get_cgroup_filter(void);
#else
static inline bool kibspromoted_submit(const struct kibspromoted_sample *sample)
{
	return false;
}
static inline bool ibs_dropbehind_current(void)
{
	return false;
}
static inline void ibs_set_cgroup_filter(u64 cgroup_id)
{
}
static inline u64 ibs_get_cgroup_filter(void)
{
	return 0;
}
#endif

#endif /* _LINUX_KIBSPROMOTED_H */
