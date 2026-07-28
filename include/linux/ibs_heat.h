/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _LINUX_IBS_HEAT_H
#define _LINUX_IBS_HEAT_H

#include <linux/types.h>

struct folio;

enum ibs_heat_class {
	IBS_HEAT_UNKNOWN = 0,
	IBS_HEAT_COLD,
	IBS_HEAT_WARM,
	IBS_HEAT_HOT,
	IBS_HEAT_SUPER_HOT,
};

/*
 * Folio-level view of an IBS sample.  kibspromoted owns PFN-to-folio
 * attribution and passes this architecture-neutral record to the heat model.
 */
struct ibs_folio_sample {
	unsigned long pfn;
	unsigned long time;
	int nid;
	u64 ino;
	pgoff_t index;

	bool file;
	bool anon;
	bool lru;
	bool unevictable;
	bool kernel_mode;

	u64 cgroup_id;
	u64 paddr;
	u64 laddr;
	u64 rip;

	u16 data_src;
	u16 attributes;
	u16 latency;
};

#ifdef CONFIG_X86
void ibs_heat_account_sample(const struct ibs_folio_sample *sample);
enum ibs_heat_class ibs_heat_folio_class(struct folio *folio);
bool ibs_heat_should_protect(struct folio *folio);
#else
static inline void ibs_heat_account_sample(const struct ibs_folio_sample *sample)
{
}

static inline enum ibs_heat_class ibs_heat_folio_class(struct folio *folio)
{
	return IBS_HEAT_UNKNOWN;
}

static inline bool ibs_heat_should_protect(struct folio *folio)
{
	return false;
}
#endif

#endif /* _LINUX_IBS_HEAT_H */
