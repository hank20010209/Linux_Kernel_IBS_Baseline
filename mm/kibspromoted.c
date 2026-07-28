// SPDX-License-Identifier: GPL-2.0

#include "linux/vm_event_item.h"
#include <linux/err.h>
#include <linux/hashtable.h>
#include <linux/hash.h>
#include <linux/init.h>
#include <linux/kfifo.h>
#include <linux/kernel.h>
#include <linux/debugfs.h>
#include <linux/cgroup.h>
#include <linux/fs.h>
#include <linux/ibs_heat.h>
#include <linux/jiffies.h>
#include <linux/mglru.h>
#include <linux/kibspromoted.h>
#include <linux/memcontrol.h>
#include <linux/mm.h>
#include <linux/mm_inline.h>
#include <linux/pagemap.h>
#include <linux/poll.h>
#include <linux/printk.h>
#include <linux/sched.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/stdarg.h>
#include <linux/uaccess.h>
#include <linux/limits.h>
#include <linux/string.h>
#include <linux/vmstat.h>
#include <linux/wait.h>

#include <trace/events/ibs.h>

#include "swap.h"

#define KIBSPROMOTED_UFIFO_LEN	65536

/* Using for debugfs */
static DEFINE_KFIFO(kibspromoted_ufifo, char, KIBSPROMOTED_UFIFO_LEN);
static DEFINE_MUTEX(kibspromoted_ufifo_lock);
static DECLARE_WAIT_QUEUE_HEAD(kibspromoted_ufifo_wait);
static u64 ibs_cgroup_filter __read_mostly;

struct ibs_folio_info {
	bool file;
	bool anon;
	bool lru;
	bool unevictable;
	u64 ino;
	pgoff_t index;
	u64 cgroup_id;
};

#ifdef CONFIG_DEBUG_FS
static ssize_t kibspromoted_debugfs_read(struct file *file, char __user *buf,
					 size_t len, loff_t *ppos)
{
	unsigned int copied = 0;
	int ret;

	if (!len)
		return 0;

	if (kfifo_is_empty(&kibspromoted_ufifo)) {
		if (file->f_flags & O_NONBLOCK)
			return -EAGAIN;

		ret = wait_event_interruptible(kibspromoted_ufifo_wait,
					       !kfifo_is_empty(&kibspromoted_ufifo));
		if (ret)
			return ret;
	}

	mutex_lock(&kibspromoted_ufifo_lock);
	ret = kfifo_to_user(&kibspromoted_ufifo, buf, len, &copied);
	mutex_unlock(&kibspromoted_ufifo_lock);

	return ret ? ret : copied;
}

static __poll_t kibspromoted_debugfs_poll(struct file *file, poll_table *wait)
{
	__poll_t mask = 0;

	poll_wait(file, &kibspromoted_ufifo_wait, wait);
	if (!kfifo_is_empty(&kibspromoted_ufifo))
		mask |= EPOLLIN | EPOLLRDNORM;

	return mask;
}

static const struct file_operations ibs_samples_fops = {
	.owner = THIS_MODULE,
	.read = kibspromoted_debugfs_read,
	.poll = kibspromoted_debugfs_poll,
	.llseek = noop_llseek,
};
#endif /* CONFIG_DEBUG_FS */

static void kibspromoted_account_heat(const struct kibspromoted_sample *s,
				      const struct ibs_folio_info *info)
{
	struct ibs_folio_sample heat_sample = {
		.pfn = s->pfn,
		.time = s->time,
		.nid = s->nid,
		.ino = info->ino,
		.index = info->index,
		.file = info->file,
		.anon = info->anon,
		.lru = info->lru,
		.unevictable = info->unevictable,
		.kernel_mode = s->kernel_mode,
		.cgroup_id = s->task_cgroup_id ?: info->cgroup_id,
		.paddr = s->paddr,
		.laddr = s->laddr,
		.rip = s->rip,
		.data_src = s->data_src,
		.attributes = s->attributes,
		.latency = s->latency,
	};

	ibs_heat_account_sample(&heat_sample);
}

/*
 * IBS will get PFN, then we use PFN to get folio, check folio is file/anon,
 * if it is file folio, then get inode number and page index.
 */
static void ibs_sample_get_folio_info(const struct kibspromoted_sample *s,
				      struct ibs_folio_info *info)
{
	struct page *page;
	struct folio *folio;
	struct address_space *mapping;
	struct mem_cgroup *memcg;
	bool is_file_backed = false;
	u64 cgid = 0;

	*info = (struct ibs_folio_info){ 0 };

	page = pfn_to_online_page(s->pfn);
	if (!page)
		return;

	folio = page_folio(page);
	if (!folio_try_get(folio))
		return;

	/* Check folio is file page or not */
	info->file = folio_is_file_lru(folio);
	info->anon = folio_test_anon(folio);
	info->lru = folio_test_lru(folio);
	info->unevictable = folio_test_unevictable(folio);
	memcg = folio_memcg(folio);
	if (memcg && !mem_cgroup_disabled())
		cgid = cgroup_id(memcg->css.cgroup);
	info->cgroup_id = cgid;

	/* if it is file page, get inode and page index */
	if (info->file) {
		is_file_backed = true;
		mapping = folio_mapping(folio);
		if (mapping && mapping->host) {
			info->ino = mapping->host->i_ino;
			info->index = folio_index(folio);
		}
	}

	trace_ibs_mem_access(s->pfn, s->paddr, s->laddr, s->rip, s->data_src,
			     s->attributes, s->pid, s->tgid, cgid,
			     "", s->time, is_file_backed); /* Use for tracepoint, using bpftrace to get that info */
	count_vm_event(info->file ? IBS_SAMPLED_FILE : IBS_SAMPLED_ANON);
	kibspromoted_account_heat(s, info);
	folio_put(folio);
}

/*
* To Handle kibspromoted sample from IBS system
*/
static void kibspromoted_process_sample(const struct kibspromoted_sample *s)
{
	struct ibs_folio_info folio_info;

	count_vm_event(IBS_SAMPLED_EVENTS);
	ibs_sample_get_folio_info(s, &folio_info); /* To get folio info, like anon/file */
	// if (!folio_info.file)
	// 	return;
}

void ibs_set_cgroup_filter(u64 cgroup_id)
{
	WRITE_ONCE(ibs_cgroup_filter, cgroup_id);
}
EXPORT_SYMBOL_GPL(ibs_set_cgroup_filter);

u64 ibs_get_cgroup_filter(void)
{
	return READ_ONCE(ibs_cgroup_filter);
}
EXPORT_SYMBOL_GPL(ibs_get_cgroup_filter);

bool kibspromoted_submit(const struct kibspromoted_sample *sample)
{
	if (unlikely(!sample))
		return false;

	kibspromoted_process_sample(sample);
	return true;
}

static int __init kibspromoted_init(void)
{
#ifdef CONFIG_DEBUG_FS
	{
		struct dentry *dir;

		dir = debugfs_create_dir("kibspromoted", NULL);

		if (dir)
			debugfs_create_file("samples", 0400, dir, NULL,
					    &ibs_samples_fops);
	}
#endif

	return 0;
}
late_initcall(kibspromoted_init);
