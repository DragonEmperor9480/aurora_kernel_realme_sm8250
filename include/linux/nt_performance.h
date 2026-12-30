/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_NT_PERFORMANCE_H
#define _LINUX_NT_PERFORMANCE_H

#include <linux/types.h>

struct task_struct;

#ifdef CONFIG_NOTHING_NAMED_THREAD_AFFINITY
void nt_named_thread_renamed(void);
bool nt_named_thread_skip_setaffinity(struct task_struct *p);
#else
static inline void nt_named_thread_renamed(void) { }
static inline bool nt_named_thread_skip_setaffinity(struct task_struct *p)
{
	return false;
}
#endif

#endif /* _LINUX_NT_PERFORMANCE_H */
