/* SPDX-License-Identifier: GPL-2.0 */
#undef TRACE_SYSTEM
#define TRACE_SYSTEM ibs

#if !defined(_TRACE_IBS_H) || defined(TRACE_HEADER_MULTI_READ)
#define _TRACE_IBS_H

#include <linux/types.h>
#include <linux/tracepoint.h>

TRACE_EVENT(ibs_mem_access_nmi,

TP_PROTO(unsigned long pfn, u64 paddr, u64 laddr, u64 rip, u16 data_src,
	 u16 attributes, int nid, pid_t pid, pid_t tgid, unsigned long time),

TP_ARGS(pfn, paddr, laddr, rip, data_src, attributes, nid, pid, tgid, time),

TP_STRUCT__entry(
	__field(unsigned long, pfn)
	__field(u64, paddr)
	__field(u64, laddr)
	__field(u64, rip)
	__field(u16, data_src)
	__field(u16, attributes)
	__field(int, nid)
	__field(pid_t, pid)
	__field(pid_t, tgid)
	__field(unsigned long, time)
),

TP_fast_assign(
	__entry->pfn = pfn;
	__entry->paddr = paddr;
	__entry->laddr = laddr;
	__entry->rip = rip;
	__entry->data_src = data_src;
	__entry->attributes = attributes;
	__entry->nid = nid;
	__entry->pid = pid;
	__entry->tgid = tgid;
	__entry->time = time;
),

TP_printk("pfn=%lx paddr=%pa laddr=0x%016llx rip=0x%016llx data_src=0x%x attrs=0x%x nid=%d pid=%d tgid=%d jiffies=%lu",
	  __entry->pfn,
	  &__entry->paddr,
	  (unsigned long long)__entry->laddr,
	  (unsigned long long)__entry->rip,
	  __entry->data_src,
	  __entry->attributes,
	  __entry->nid,
	  __entry->pid,
	  __entry->tgid,
	  __entry->time)
);

TRACE_EVENT(ibs_mem_access,

TP_PROTO(unsigned long pfn, u64 paddr, u64 laddr, u64 rip, u16 data_src,
	 u16 attributes, pid_t pid, pid_t tgid, u64 cgroup_id,
	 const char *cgroup_name, unsigned long time, bool is_file_backed),

TP_ARGS(pfn, paddr, laddr, rip, data_src, attributes, pid, tgid, cgroup_id,
	cgroup_name, time, is_file_backed),

TP_STRUCT__entry(
	__field(unsigned long, pfn)
	__field(u64, paddr)
	__field(u64, laddr)
	__field(u64, rip)
	__field(u16, data_src)
	__field(u16, attributes)
	__field(pid_t, pid)
	__field(pid_t, tgid)
	__field(u64, cgroup_id)
	__string(cgroup_name, cgroup_name)
	__field(unsigned long, time)
	__field(bool, is_file_backed)
),

TP_fast_assign(
	__entry->pfn = pfn;
	__entry->paddr = paddr;
	__entry->laddr = laddr;
	__entry->rip = rip;
	__entry->data_src = data_src;
	__entry->attributes = attributes;
	__entry->pid = pid;
	__entry->tgid = tgid;
	__entry->cgroup_id = cgroup_id;
	__assign_str(cgroup_name);
	__entry->time = time;
	__entry->is_file_backed = is_file_backed;
),

TP_printk("pfn=%lx paddr=%pa laddr=0x%016llx rip=0x%016llx data_src=0x%x attrs=0x%x pid=%d tgid=%d cgroup_id=%llu cgroup_name=%s jiffies=%lu is_file_backed=%d",
	  __entry->pfn,
	  &__entry->paddr,
	  (unsigned long long)__entry->laddr,
	  (unsigned long long)__entry->rip,
	  __entry->data_src,
	  __entry->attributes,
	  __entry->pid,
	  __entry->tgid,
	  (unsigned long long)__entry->cgroup_id,
	  __get_str(cgroup_name),
	  __entry->time,
	  __entry->is_file_backed)
);

#endif /* _TRACE_IBS_H */

#undef TRACE_INCLUDE_PATH
#define TRACE_INCLUDE_PATH trace/events
#undef TRACE_INCLUDE_FILE
#define TRACE_INCLUDE_FILE ibs

#include <trace/define_trace.h>
