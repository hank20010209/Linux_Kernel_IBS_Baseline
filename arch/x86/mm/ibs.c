// SPDX-License-Identifier: GPL-2.0

#include <linux/bits.h>
#include <linux/init.h>
#include <linux/percpu.h>
#include <linux/workqueue.h>
#include <linux/irq_work.h>
#include <linux/smp.h>
#include <linux/kibspromoted.h>
#include <linux/mm.h>
#include <linux/memcontrol.h>
#include <linux/mmzone.h>
#include <linux/overflow.h>
#include <linux/sched.h>
#include <linux/vmalloc.h>
#include <linux/vmstat.h>
#include <linux/mglru.h>

#include <asm/amd/ibs.h>

#define CREATE_TRACE_POINTS
#include <trace/events/ibs.h>

#include <asm/nmi.h>
#include <asm/perf_event.h> /* TODO: Move defns like IBS_OP_ENABLE into non-perf header */
#include <asm/apic.h>
#include <asm/hardirq.h>
#include <asm/ibs.h>

bool arch_hw_access_profiling;
DEFINE_STATIC_KEY_FALSE(ibs_active_key);
EXPORT_SYMBOL_GPL(ibs_active_key);

static u64 ibs_config __read_mostly;
static u32 ibs_caps;
static bool ibs_user_enabled;
static unsigned int ibs_user_period = IBS_SAMPLE_PERIOD;
static bool ibs_l3miss_only __read_mostly;
static bool ibs_user_only __read_mostly = true;

static u64 ibs_task_cgroup_id(struct task_struct *task)
{
	struct mem_cgroup *memcg;

	if (!task || mem_cgroup_disabled())
		return 0;

	memcg = mem_cgroup_from_task(task);
	if (!memcg)
		return 0;

	return cgroup_id(memcg->css.cgroup);
}


/*
* Percpu buffer of access samples. Samples are accumulated here
* before pushing them to kibspromoted for further action.
*/
#define IBS_RING_NR_DEFAULT (1U << 16) /* 65536 samples */

struct ibs_ring {
	struct kibspromoted_sample *samples;
	u32 head, tail;
	u32 nr;
};

static struct ibs_ring __percpu *ibs_r;

static void ibs_free_rings(void)
{
	int cpu;

	if (!ibs_r)
		return;

	for_each_possible_cpu(cpu) {
		struct ibs_ring *r = per_cpu_ptr(ibs_r, cpu);

		if (r->samples) {
			vfree(r->samples);
			r->samples = NULL;
		}
	}

	free_percpu(ibs_r);
	ibs_r = NULL;
}

static int __init ibs_init_rings(void)
{
	int cpu;

	ibs_r = alloc_percpu(struct ibs_ring);
	if (!ibs_r)
		return -ENOMEM;

	for_each_possible_cpu(cpu) {
		struct ibs_ring *r = per_cpu_ptr(ibs_r, cpu);

		r->nr = IBS_RING_NR_DEFAULT;
		r->head = 0;
		r->tail = 0;
		r->samples = vzalloc(array_size(r->nr, sizeof(*r->samples)));
		if (!r->samples)
			goto err;
	}

	return 0;

err:
	ibs_free_rings();
	return -ENOMEM;
}

/*
 * The workqueue for pushing the percpu access samples to kibspromoted.
 */
struct ibs_flush_work {
	struct work_struct work;
	struct irq_work irq_work;
	int cpu;
};

static DEFINE_PER_CPU(struct ibs_flush_work, ibs_flush_work);

static bool ibs_memcg_under_pressure(struct task_struct *task)
{
#ifdef CONFIG_MEMCG
	struct mem_cgroup *memcg = mem_cgroup_from_task(task);

	if (!memcg || mem_cgroup_is_root(memcg))
		return false;

	return mem_cgroup_under_socket_pressure(memcg);
#else
	return false;
#endif
}

static bool ibs_node_under_pressure(int nid)
{
	struct pglist_data *pgdat = NODE_DATA(nid);
	struct zone *zone;

	for (zone = pgdat->node_zones; zone; zone = next_zone(zone)) {
		if (zone->zone_pgdat != pgdat)
			break;
		if (!managed_zone(zone))
			continue;
		if (!zone_watermark_ok(zone, 0, low_wmark_pages(zone),
				       zone_idx(zone), 0))
			return true;
	}

	return false;
}

static bool ibs_pressure_active(void)
{
	return ibs_node_under_pressure(numa_node_id()) ||
	       ibs_memcg_under_pressure(current);
}

/*
 * Record the IBS-reported access sample in percpu buffer.
 * Called from IBS NMI handler.
 */
/*
if (!ibs_push_sample(pfn, nid, current->pid, tgid, jiffies, paddr, laddr,
			     rip, data_src, sam	ple_attrs, latency, &was_empty))
*/
static int ibs_push_sample(unsigned long pfn, int nid, pid_t pid, pid_t tgid,
			   unsigned long time, u64 task_cgroup_id, u64 paddr,
			   u64 laddr, u64 rip, u16 data_src, u16 attributes,
			   u16 latency, bool kernel_mode, bool *was_empty)
{
	struct ibs_ring *r = raw_cpu_ptr(ibs_r);
	u32 next = r->head + 1;
	bool empty = r->head == r->tail;

	if (next >= r->nr)
		next = 0;

	if (next == r->tail)
		return 0;

	if (was_empty)
		*was_empty = empty;

	r->samples[r->head].pfn = pfn;
	r->samples[r->head].time = time;
	r->samples[r->head].nid = nid;
	r->samples[r->head].pid = pid;
	r->samples[r->head].tgid = tgid;
	r->samples[r->head].task_cgroup_id = task_cgroup_id;
	r->samples[r->head].paddr = paddr;
	r->samples[r->head].laddr = laddr;
	r->samples[r->head].rip = rip;
	r->samples[r->head].data_src = data_src;
	r->samples[r->head].attributes = attributes;
	r->samples[r->head].latency = latency;
	r->samples[r->head].kernel_mode = kernel_mode;
	r->head = next;
	return 1;
}

static int ibs_pop_sample(int cpu, struct kibspromoted_sample *s)
{
	struct ibs_ring *r = per_cpu_ptr(ibs_r, cpu);
	u32 next = r->tail + 1;

	if (r->head == r->tail)
		return 0;

	if (next >= r->nr)
		next = 0;

	*s = r->samples[r->tail];
	r->tail = next;
	return 1;
}

/*
 * Remove access samples from percpu buffer and send them
 * to kibspromoted for further action.
 */
static void ibs_work_handler(struct work_struct *work)
{
	struct ibs_flush_work *flush;
	struct kibspromoted_sample s;
	u64 cgroup_filter = ibs_get_cgroup_filter();

	flush = container_of(work, struct ibs_flush_work, work);

	while (ibs_pop_sample(flush->cpu, &s)) {
		/*
			trace_ibs_mem_access(s->pfn, s->paddr, s->laddr, s->rip, s->data_src,
			     s->attributes, s->nid, s->pid, cgroup_id,
			     cgroup_name_buf, s->time); 
		*/
		if (cgroup_filter &&
		    (!s.task_cgroup_id || s.task_cgroup_id != cgroup_filter))
			continue;

		if (!kibspromoted_submit(&s))
			count_vm_event(HWHINT_BUFFER_FULL);
	}
}

static void ibs_irq_handler(struct irq_work *i)
{
	struct ibs_flush_work *flush;

	flush = container_of(i, struct ibs_flush_work, irq_work);
	schedule_work_on(flush->cpu, &flush->work);
}

static u16 ibs_map_data_src(u64 raw)
{
	if (!raw)
		return IBS_DATA_SRC_UNKNOWN;

	if (ibs_caps & IBS_CAPS_ZEN4) {
		switch (raw) {
		case IBS_DATA_SRC_EXT_LOC_CACHE:
			return IBS_DATA_SRC_LOC_CACHE;
		case IBS_DATA_SRC_EXT_NEAR_CCX_CACHE:
		case IBS_DATA_SRC_EXT_FAR_CCX_CACHE:
			return IBS_DATA_SRC_REM_CACHE;
		case IBS_DATA_SRC_EXT_DRAM:
			return IBS_DATA_SRC_DRAM;
		case IBS_DATA_SRC_EXT_PMEM:
		case IBS_DATA_SRC_EXT_EXT_MEM:
		case IBS_DATA_SRC_EXT_PEER_AGENT_MEM:
			return IBS_DATA_SRC_EXT_MEM;
		case IBS_DATA_SRC_EXT_IO:
			return IBS_DATA_SRC_IO;
		default:
			if (raw >= IBS_DATA_SRC_EXT_EXT_MEM)
				return IBS_DATA_SRC_EXT_MEM;
			return IBS_DATA_SRC_LOC_CACHE;
		}
	}

	switch (raw) {
	case IBS_DATA_SRC_LOC_CACHE:
		return IBS_DATA_SRC_LOC_CACHE;
	case IBS_DATA_SRC_DRAM:
		return IBS_DATA_SRC_DRAM;
	case IBS_DATA_SRC_REM_CACHE:
		return IBS_DATA_SRC_REM_CACHE;
	case IBS_DATA_SRC_IO:
		return IBS_DATA_SRC_IO;
	default:
		return IBS_DATA_SRC_LOC_CACHE;
	}
}

static void ibs_update_config(void)
{
	u64 config = IBS_OP_CNT_CTL | IBS_OP_ENABLE;

	if ((ibs_caps & IBS_CAPS_ZEN4) && READ_ONCE(ibs_l3miss_only))
		config |= IBS_OP_L3MISSONLY;

	WRITE_ONCE(ibs_config, config);
}

void hw_access_profiling_stop(void)
{
	u64 ops_ctl;

	if (!arch_hw_access_profiling)
		return;

	rdmsrl(MSR_AMD64_IBSOPCTL, ops_ctl);
	wrmsrl(MSR_AMD64_IBSOPCTL, ops_ctl & ~IBS_OP_ENABLE);
}
EXPORT_SYMBOL_GPL(hw_access_profiling_stop);

void hw_access_profiling_start(unsigned int period)
{
	u64 config = 0;
	unsigned int user_period;

	if (!arch_hw_access_profiling)
		return;

	if (!READ_ONCE(ibs_user_enabled))
		return;

	/* Disable IBS for kernel thread */
	if (!current->mm)
		goto out;

	// if (!ibs_pressure_active())
	// 	goto out;

	user_period = READ_ONCE(ibs_user_period);
	if (!user_period)
		user_period = period;

	config = (user_period >> 4)  & IBS_OP_MAX_CNT;
	config |= (user_period & IBS_OP_MAX_CNT_EXT_MASK);
	config |= READ_ONCE(ibs_config);
out:
	wrmsrl(MSR_AMD64_IBSOPCTL, config);
}
EXPORT_SYMBOL_GPL(hw_access_profiling_start);

static void hw_access_profiling_stop_cpu(void *info)
{
	hw_access_profiling_stop();
}

static void ibs_reset_pcpu_buffer(void *info)
{
	struct ibs_ring *r = this_cpu_ptr(ibs_r);

	r->head = 0;
	r->tail = 0;
}

void hw_access_profiling_update(bool enable, unsigned int period)
{
	bool was_enabled;
	int cpu;

	if (!arch_hw_access_profiling)
		return;

	was_enabled = READ_ONCE(ibs_user_enabled);

	if (enable) {
		if (period)
			WRITE_ONCE(ibs_user_period, period);
		WRITE_ONCE(ibs_user_enabled, true);
		if (!was_enabled) {
			unsigned int effective = READ_ONCE(ibs_user_period);

			if (!effective)
				effective = IBS_SAMPLE_PERIOD;

			static_branch_enable(&ibs_active_key);
			pr_info("IBS profiling is enabled with frequency %u\n", effective);
		}
		return;
	}

	WRITE_ONCE(ibs_user_enabled, false);
#ifdef CONFIG_SMP
	on_each_cpu(hw_access_profiling_stop_cpu, NULL, 1);
	for_each_possible_cpu(cpu) {
		struct ibs_flush_work *flush = per_cpu_ptr(&ibs_flush_work, cpu);

		irq_work_sync(&flush->irq_work);
		cancel_work_sync(&flush->work);
	}
	on_each_cpu(ibs_reset_pcpu_buffer, NULL, 1);
#else
	hw_access_profiling_stop();
	{
		struct ibs_flush_work *flush = this_cpu_ptr(&ibs_flush_work);

		irq_work_sync(&flush->irq_work);
		cancel_work_sync(&flush->work);
	}
	ibs_reset_pcpu_buffer(NULL);
#endif
	if (was_enabled) {
		static_branch_disable(&ibs_active_key);
		pr_info("IBS profiling disabled\n");
	}
}
EXPORT_SYMBOL_GPL(hw_access_profiling_update);

void hw_access_profiling_set_l3miss_only(bool enable)
{
	if (!(ibs_caps & IBS_CAPS_ZEN4))
		return;

	WRITE_ONCE(ibs_l3miss_only, enable);
	ibs_update_config();
}
EXPORT_SYMBOL_GPL(hw_access_profiling_set_l3miss_only);

bool hw_access_profiling_get_l3miss_only(void)
{
	if (!(ibs_caps & IBS_CAPS_ZEN4))
		return false;

	return READ_ONCE(ibs_l3miss_only);
}
EXPORT_SYMBOL_GPL(hw_access_profiling_get_l3miss_only);

void hw_access_profiling_set_user_only(bool enable)
{
	WRITE_ONCE(ibs_user_only, enable);
}
EXPORT_SYMBOL_GPL(hw_access_profiling_set_user_only);

bool hw_access_profiling_get_user_only(void)
{
	return READ_ONCE(ibs_user_only);
}
EXPORT_SYMBOL_GPL(hw_access_profiling_get_user_only);

/*
 * IBS NMI handler: Process the memory access info reported by IBS.
 *
 * Reads the MSRs to collect all the information about the reported
 * memory access, validates the access, stores the valid sample and
 * schedules the work on this CPU to further process the sample.
 */
static int ibs_overflow_handler(unsigned int cmd, struct pt_regs *regs)
{
	struct mm_struct *mm = current->mm;
	u64 ops_ctl, ops_data3, ops_data2, ops_data;
	u64 laddr = -1, paddr = -1, rip = -1;
	u64 data_src_raw, rmt_node;
	u64 cgroup_filter;
	u16 data_src;
	u16 sample_attrs, latency = 0;
	int nid = -1;
	unsigned long pfn;
	pid_t tgid;
	u64 task_cgroup_id;
	bool kernel_mode;
	bool data_src_valid;
	bool was_empty = false;

	rdmsrl(MSR_AMD64_IBSOPCTL, ops_ctl);

	/*
	 * When IBS sampling period is reprogrammed via read-modify-update
	 * of MSR_AMD64_IBSOPCTL, overflow NMIs could be generated with
	 * IBS_OP_ENABLE not set. For such cases, return as HANDLED.
	 *
	 * With this, the handler will say "handled" for all NMIs that
	 * aren't related to this NMI.  This stems from the limitation of
	 * having both status and control bits in one MSR.
	 */
	if (!(ops_ctl & IBS_OP_VAL))
		goto handled;

	inc_irq_stat(ibs_nmi_count);

	wrmsrl(MSR_AMD64_IBSOPCTL, ops_ctl & ~IBS_OP_VAL);

	count_vm_event(HWHINT_NR_EVENTS);

	kernel_mode = !user_mode(regs);
	if (kernel_mode) {
		count_vm_event(HWHINT_KERNEL);
		if (READ_ONCE(ibs_user_only))
			goto handled;
	}

	if (!mm) {
		count_vm_event(HWHINT_KTHREAD);
		goto handled;
	}

	cgroup_filter = ibs_get_cgroup_filter();
	if (cgroup_filter) {
		task_cgroup_id = ibs_task_cgroup_id(current);
		if (!task_cgroup_id || task_cgroup_id != cgroup_filter)
			goto handled;
	}

	rdmsrl(MSR_AMD64_IBSOPDATA3, ops_data3);

	/* Load ops only: DataSrc isn't reliable for stores. */
	if (!(ops_data3 & MSR_AMD64_IBSOPDATA3_LDOP)) {
		count_vm_event(HWHINT_NON_LOAD_STORES);
		goto handled;
	}
	if (ops_data3 & MSR_AMD64_IBSOPDATA3_STOP) {
		count_vm_event(HWHINT_NON_LOAD_STORES);
		goto handled;
	}

	/* Discard the sample if it was L1 or L2 hit in miss-only mode */
	if (READ_ONCE(ibs_l3miss_only) &&
	    !(ops_data3 & (MSR_AMD64_IBSOPDATA3_DCMISS |
			   MSR_AMD64_IBSOPDATA3_L2MISS))) {
		count_vm_event(IBS_DROP_L1L2_HIT);
		count_vm_event(HWHINT_DC_L2_HITS);
		goto handled;
	}

	rdmsrl(MSR_AMD64_IBSOPDATA2, ops_data2);
	rdmsrl(MSR_AMD64_IBSOPDATA, ops_data);
	data_src_valid = ops_data3 & (MSR_AMD64_IBSOPDATA3_DCMISS |
				      MSR_AMD64_IBSOPDATA3_L2MISS);
	data_src_raw = ops_data2 & MSR_AMD64_IBSOPDATA2_DATASRC;
	if (ibs_caps & IBS_CAPS_ZEN4)
		data_src_raw |= ((ops_data2 & 0xC0) >> 3);
	if (!data_src_valid)
		data_src_raw = 0;

	/* Use upper 16 bits of OPDATA3 as DC miss latency if available */
	latency = (ops_data3 >> 32) & 0xffff;
	if (!(ops_data3 & MSR_AMD64_IBSOPDATA3_DCMISS))
		latency = 0;

	if (data_src_raw) {
		switch (data_src_raw) {
		case MSR_AMD64_IBSOPDATA2_DATASRC_LCL_CACHE:
			count_vm_event(HWHINT_LOCAL_L3L1L2);
			break;
		case MSR_AMD64_IBSOPDATA2_DATASRC_PEER_CACHE_NEAR:
			count_vm_event(HWHINT_LOCAL_PEER_CACHE_NEAR);
			break;
		case MSR_AMD64_IBSOPDATA2_DATASRC_DRAM:
			count_vm_event(HWHINT_DRAM_ACCESSES);
			break;
		case MSR_AMD64_IBSOPDATA2_DATASRC_EXT_MEM:
			count_vm_event(HWHINT_CXL_ACCESSES);
			break;
		case MSR_AMD64_IBSOPDATA2_DATASRC_FAR_CCX_CACHE:
			count_vm_event(HWHINT_FAR_CACHE_HITS);
			break;
		}
	}

	data_src = ibs_map_data_src(data_src_raw);
	rmt_node = data_src_raw ? (ops_data2 & MSR_AMD64_IBSOPDATA2_RMTNODE) : 0;
	if (rmt_node)
		count_vm_event(HWHINT_REMOTE_NODE);
	sample_attrs = rmt_node ? IBS_SAMPLE_ATTR_REMOTE : 0;

	/* Is linear addr valid? */
	if (ops_data3 & MSR_AMD64_IBSOPDATA3_LADDR_VALID)
		rdmsrl(MSR_AMD64_IBSDCLINAD, laddr);
	else if (!kernel_mode) {
		count_vm_event(HWHINT_LADDR_INVALID);
		goto handled;
	}

	/* Discard kernel address accesses for user-mode samples */
	if (!kernel_mode && (laddr & (1UL << 63))) {
		count_vm_event(HWHINT_KERNEL_ADDR);
		goto handled;
	}

	/* Is phys addr valid? */
	if (ops_data3 & MSR_AMD64_IBSOPDATA3_PADDR_VALID)
		rdmsrl(MSR_AMD64_IBSDCPHYSAD, paddr);
	else {
		count_vm_event(HWHINT_PADDR_INVALID);
		goto handled;
	}

	if (ops_data3 & MSR_AMD64_IBSOPDATA3_DCMISS)
		sample_attrs |= IBS_SAMPLE_ATTR_DC_MISS;

	if (ops_data3 & MSR_AMD64_IBSOPDATA3_L2MISS)
		sample_attrs |= IBS_SAMPLE_ATTR_L2_MISS;

	if (ops_ctl & IBS_OP_L3MISSONLY)
		sample_attrs |= IBS_SAMPLE_ATTR_L3_MISS;

	if (!(ibs_caps & IBS_CAPS_RIPINVALIDCHK) ||
	    !(ops_data & IBS_RIP_INVALID))
		rdmsrl(MSR_AMD64_IBSOPRIP, rip);

	pfn = PHYS_PFN(paddr);
	tgid = task_tgid_nr(current);
	if (!cgroup_filter)
		task_cgroup_id = ibs_task_cgroup_id(current);

	trace_ibs_mem_access_nmi(pfn, paddr, laddr, rip, data_src, sample_attrs,
				 nid, current->pid, tgid, jiffies);

	if (!ibs_push_sample(pfn, nid, current->pid, tgid, jiffies,
			     task_cgroup_id, paddr, laddr, rip, data_src,
			     sample_attrs, latency, kernel_mode,
			     &was_empty)) {
		count_vm_event(HWHINT_BUFFER_FULL);
		goto handled;
	}

	if (was_empty)
		irq_work_queue(&raw_cpu_ptr(&ibs_flush_work)->irq_work);
	count_vm_event(HWHINT_USEFUL_SAMPLES);

handled:
	return NMI_HANDLED;
}

static inline int get_ibs_lvt_offset(void)
{
	u64 val;

	rdmsrl(MSR_AMD64_IBSCTL, val);
	if (!(val & IBSCTL_LVT_OFFSET_VALID))
		return -EINVAL;

	return val & IBSCTL_LVT_OFFSET_MASK;
}

static void setup_APIC_ibs(void)
{
	int offset;

	offset = get_ibs_lvt_offset();
	if (offset < 0)
		goto failed;

	if (!setup_APIC_eilvt(offset, 0, APIC_EILVT_MSG_NMI, 0))
		return;
failed:
	pr_warn("IBS APIC setup failed on cpu #%d\n",
		smp_processor_id());
}

static void clear_APIC_ibs(void)
{
	int offset;

	offset = get_ibs_lvt_offset();
	if (offset >= 0)
		setup_APIC_eilvt(offset, 0, APIC_EILVT_MSG_FIX, 1);
}

static int x86_amd_ibs_access_profile_startup(unsigned int cpu)
{
	setup_APIC_ibs();
	return 0;
}

static int x86_amd_ibs_access_profile_teardown(unsigned int cpu)
{
	clear_APIC_ibs();
	return 0;
}

static int __init ibs_access_profiling_init(void)
{
	int ret;
	int cpu;

	if (!boot_cpu_has(X86_FEATURE_IBS)) {
		pr_info("IBS capability is unavailable for access profiling\n");
		return 0;
	}

	ret = ibs_init_rings();
	if (ret) {
		pr_warn("IBS ring buffer allocation failed (%d)\n", ret);
		return 0;
	}

	for_each_possible_cpu(cpu) {
		struct ibs_flush_work *flush = per_cpu_ptr(&ibs_flush_work, cpu);

		flush->cpu = cpu;
		INIT_WORK(&flush->work, ibs_work_handler);
		init_irq_work(&flush->irq_work, ibs_irq_handler);
	}

	/* Uses IBS Op sampling */
	ibs_caps = cpuid_eax(IBS_CPUID_FEATURES);
	ibs_l3miss_only = true;
	ibs_update_config();

	register_nmi_handler(NMI_LOCAL, ibs_overflow_handler, 0, "ibs");

	cpuhp_setup_state(CPUHP_AP_PERF_X86_AMD_IBS_STARTING,
			  "x86/amd/ibs_access_profile:starting",
			  x86_amd_ibs_access_profile_startup,
			  x86_amd_ibs_access_profile_teardown);

	arch_hw_access_profiling = true;
	pr_info("IBS setup for memory access profiling\n");
	return 0;
}

arch_initcall(ibs_access_profiling_init);
