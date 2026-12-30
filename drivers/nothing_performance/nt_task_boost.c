// SPDX-License-Identifier: GPL-2.0-only
/*
 * /proc/sys/walt/nt_sched_per_task_boost for Nothing OS.
 *
 * Same interface as in the Nothing kernels for newer SoCs. The boost is kept
 * apart from the one of /proc/<pid>/sched_boost, so that ending one does not
 * end the other.
 */
#include <linux/capability.h>
#include <linux/init.h>
#include <linux/sched.h>
#include <linux/sched/task.h>
#include <linux/sysctl.h>

static int nt_task_boost_handler(struct ctl_table *table, int write,
				 void __user *buffer, size_t *lenp,
				 loff_t *ppos)
{
	int pid_and_boost[2] = { -1, -1 };
	struct ctl_table tmp = {
		.procname	= table->procname,
		.data		= pid_and_boost,
		.maxlen		= sizeof(pid_and_boost),
		.mode		= table->mode,
	};
	struct task_struct *p;
	int ret;

	/* There is no single value to show */
	if (!write) {
		*lenp = 0;
		return 0;
	}

	if (!capable(CAP_SYS_NICE))
		return -EPERM;

	ret = proc_dointvec(&tmp, write, buffer, lenp, ppos);
	if (ret)
		return ret;

	if (pid_and_boost[0] <= 0 || pid_and_boost[1] < TASK_BOOST_NONE ||
	    pid_and_boost[1] >= TASK_BOOST_END)
		return -EINVAL;

	p = find_get_task_by_vpid(pid_and_boost[0]);
	if (!p)
		return -ESRCH;

	WRITE_ONCE(p->nt_boost, pid_and_boost[1]);
	put_task_struct(p);

	return 0;
}

static struct ctl_table nt_task_boost_table[] = {
	{
		.procname	= "nt_sched_per_task_boost",
		.maxlen		= 2 * sizeof(int),
		.mode		= 0666,
		.proc_handler	= nt_task_boost_handler,
	},
	{ }
};

static int __init nt_task_boost_init(void)
{
	if (!register_sysctl("walt", nt_task_boost_table))
		return -ENOMEM;

	return 0;
}
late_initcall(nt_task_boost_init);
