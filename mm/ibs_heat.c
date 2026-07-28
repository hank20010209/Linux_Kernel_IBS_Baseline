// SPDX-License-Identifier: GPL-2.0

#include <linux/debugfs.h>
#include <linux/ibs_heat.h>
#include <linux/jiffies.h>
#include <linux/mm.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/vmstat.h>

#define IBS_HEAT_NR_RECENT	256

struct ibs_heat_record {
	unsigned long pfn;
	unsigned long time;
	u64 ino;
	pgoff_t index;
	u64 cgroup_id;
	u64 paddr;
	u64 laddr;
	u64 rip;
	u16 data_src;
	u16 attributes;
	u16 latency;
	u8 file;
	u8 anon;
	u8 lru;
	u8 unevictable;
	u8 kernel_mode;
};

static DEFINE_SPINLOCK(ibs_heat_lock);
static struct ibs_heat_record ibs_heat_recent[IBS_HEAT_NR_RECENT];
static u64 ibs_heat_nr_samples;
static u64 ibs_heat_nr_lru_samples;
static u64 ibs_heat_nr_file_samples;
static u32 ibs_heat_head;

void ibs_heat_account_sample(const struct ibs_folio_sample *sample)
{
	struct ibs_heat_record *record;
	unsigned long flags;

	if (!sample)
		return;

	spin_lock_irqsave(&ibs_heat_lock, flags);

	record = &ibs_heat_recent[ibs_heat_head];
	*record = (struct ibs_heat_record) {
		.pfn = sample->pfn,
		.time = sample->time ?: jiffies,
		.ino = sample->ino,
		.index = sample->index,
		.cgroup_id = sample->cgroup_id,
		.paddr = sample->paddr,
		.laddr = sample->laddr,
		.rip = sample->rip,
		.data_src = sample->data_src,
		.attributes = sample->attributes,
		.latency = sample->latency,
		.file = sample->file,
		.anon = sample->anon,
		.lru = sample->lru,
		.unevictable = sample->unevictable,
		.kernel_mode = sample->kernel_mode,
	};
	ibs_heat_head = (ibs_heat_head + 1) % IBS_HEAT_NR_RECENT;

	ibs_heat_nr_samples++;
	if (sample->lru)
		ibs_heat_nr_lru_samples++;
	if (sample->file)
		ibs_heat_nr_file_samples++;
	spin_unlock_irqrestore(&ibs_heat_lock, flags);

	count_vm_event(IBS_HEAT_NR_SAMPLES);
	if (sample->lru)
		count_vm_event(IBS_HEAT_NR_LRU_SAMPLES);
	if (sample->file)
		count_vm_event(IBS_HEAT_NR_FILE_SAMPLES);
}

enum ibs_heat_class ibs_heat_folio_class(struct folio *folio)
{
	return IBS_HEAT_UNKNOWN;
}

bool ibs_heat_should_protect(struct folio *folio)
{
	return false;
}

#ifdef CONFIG_DEBUG_FS
static int ibs_heat_debugfs_show(struct seq_file *m, void *v)
{
	struct ibs_heat_record *snapshot;
	unsigned long flags;
	u64 nr_samples, nr_lru_samples, nr_file_samples;
	u32 head;
	int i;

	snapshot = kcalloc(IBS_HEAT_NR_RECENT, sizeof(*snapshot), GFP_KERNEL);
	if (!snapshot)
		return -ENOMEM;

	spin_lock_irqsave(&ibs_heat_lock, flags);
	memcpy(snapshot, ibs_heat_recent,
	       array_size(IBS_HEAT_NR_RECENT, sizeof(*snapshot)));
	nr_samples = ibs_heat_nr_samples;
	nr_lru_samples = ibs_heat_nr_lru_samples;
	nr_file_samples = ibs_heat_nr_file_samples;
	head = ibs_heat_head;
	spin_unlock_irqrestore(&ibs_heat_lock, flags);

	seq_printf(m, "ibs_heat_nr_samples %llu\n", nr_samples);
	seq_printf(m, "ibs_heat_nr_lru_samples %llu\n", nr_lru_samples);
	seq_printf(m, "ibs_heat_nr_file_samples %llu\n", nr_file_samples);
	seq_puts(m, "\nrecent_samples:\n");
	seq_puts(m, "idx pfn time ino index cgroup paddr laddr rip data_src attrs latency file anon lru unevictable kernel_mode\n");

	for (i = 0; i < IBS_HEAT_NR_RECENT; i++) {
		u32 idx = (head + i) % IBS_HEAT_NR_RECENT;
		const struct ibs_heat_record *r = &snapshot[idx];

		if (!r->pfn)
			continue;

		seq_printf(m,
			   "%u 0x%lx %lu %llu %lu %llu 0x%llx 0x%llx 0x%llx 0x%x 0x%x %u %u %u %u %u %u\n",
			   idx, r->pfn, r->time, r->ino, r->index,
			   r->cgroup_id, r->paddr, r->laddr, r->rip,
			   r->data_src, r->attributes, r->latency, r->file,
			   r->anon, r->lru, r->unevictable, r->kernel_mode);
	}

	kfree(snapshot);
	return 0;
}

DEFINE_SHOW_ATTRIBUTE(ibs_heat_debugfs);

static int __init ibs_heat_debugfs_init(void)
{
	struct dentry *dir;

	dir = debugfs_create_dir("ibs_heat", NULL);
	if (IS_ERR_OR_NULL(dir))
		return 0;

	debugfs_create_file("samples", 0400, dir, NULL, &ibs_heat_debugfs_fops);
	return 0;
}
late_initcall(ibs_heat_debugfs_init);
#endif /* CONFIG_DEBUG_FS */
