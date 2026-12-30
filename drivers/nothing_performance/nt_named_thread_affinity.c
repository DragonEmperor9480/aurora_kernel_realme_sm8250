// SPDX-License-Identifier: GPL-2.0-only
/*
 * /proc/nt_named_thread_affinity for Nothing OS.
 *
 * Same interface as the nothing_named_thread_affinity driver in the Nothing
 * kernels for newer SoCs:
 *
 *   pid                    process to manage, writing it clears all policies
 *   named_thread_affinity  "<thread name prefix> <cpu list>", one per write
 *   reset                  any write stops managing the process
 *
 * A thread gets its affinity when a policy for it is added or when it sets its
 * name. Until the reset, sched_setaffinity() on it is ignored.
 */
#include <linux/capability.h>
#include <linux/cpumask.h>
#include <linux/cpuset.h>
#include <linux/init.h>
#include <linux/mm.h>
#include <linux/nt_performance.h>
#include <linux/pid.h>
#include <linux/proc_fs.h>
#include <linux/sched.h>
#include <linux/sched/signal.h>
#include <linux/sched/task.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/uaccess.h>

#define NT_MAX_POLICIES	16
#define NT_BUF_SIZE	64

struct nt_policy {
	char name[TASK_COMM_LEN];
	cpumask_t mask;
};

/* Protects the variables below. Only taken in process context. */
static DEFINE_SPINLOCK(nt_lock);
static struct pid *nt_target;
static struct nt_policy nt_policies[NT_MAX_POLICIES];
static int nt_nr_policies;

/* Is there a process with policies? Keeps the hooks cheap when there is none. */
static bool nt_active;

/*
 * Returns true if @p belongs to the managed process. *@matched tells if a
 * policy applies to it, whose CPUs are then stored in @mask.
 */
static bool nt_lookup(struct task_struct *p, struct cpumask *mask,
		      bool *matched)
{
	char comm[TASK_COMM_LEN];
	bool managed;
	int i;

	*matched = false;
	get_task_comm(comm, p);

	spin_lock(&nt_lock);
	rcu_read_lock();
	managed = nt_nr_policies && nt_target && task_tgid(p) == nt_target;
	rcu_read_unlock();
	for (i = 0; managed && i < nt_nr_policies; i++) {
		if (strncmp(comm, nt_policies[i].name,
			    strlen(nt_policies[i].name)))
			continue;
		if (mask)
			cpumask_copy(mask, &nt_policies[i].mask);
		*matched = true;
		break;
	}
	spin_unlock(&nt_lock);

	return managed;
}

static void nt_set_affinity(struct task_struct *p, const struct cpumask *mask)
{
	cpumask_t allowed;

	if (p->flags & PF_NO_SETAFFINITY)
		return;

	cpuset_cpus_allowed(p, &allowed);
	if (cpumask_and(&allowed, &allowed, mask))
		set_cpus_allowed_ptr(p, &allowed);
}

/* The current thread has a new name */
void nt_named_thread_renamed(void)
{
	cpumask_t mask;
	bool matched;

	if (!READ_ONCE(nt_active))
		return;

	if (!nt_lookup(current, &mask, &matched))
		return;

	/* Do not keep the affinity inherited from a thread with a policy */
	nt_set_affinity(current, matched ? &mask : cpu_possible_mask);
}

bool nt_named_thread_skip_setaffinity(struct task_struct *p)
{
	bool matched;

	if (!READ_ONCE(nt_active))
		return false;

	nt_lookup(p, NULL, &matched);
	return matched;
}

/* Applies the policies to the threads that the process already has */
static int nt_apply_to_process(void)
{
	struct task_struct **threads, *leader, *t;
	int nr, max, i;
	struct pid *pid;

	spin_lock(&nt_lock);
	pid = get_pid(nt_target);
	spin_unlock(&nt_lock);

	leader = get_pid_task(pid, PIDTYPE_PID);
	put_pid(pid);
	if (!leader)
		return -ESRCH;

	/* Threads created after this get their affinity when they are named */
	max = get_nr_threads(leader) + 16;
	threads = kvmalloc_array(max, sizeof(*threads), GFP_KERNEL);
	if (!threads) {
		put_task_struct(leader);
		return -ENOMEM;
	}

	nr = 0;
	rcu_read_lock();
	for_each_thread(leader, t) {
		if (nr == max)
			break;
		get_task_struct(t);
		threads[nr++] = t;
	}
	rcu_read_unlock();
	put_task_struct(leader);

	for (i = 0; i < nr; i++) {
		cpumask_t mask;
		bool matched;

		nt_lookup(threads[i], &mask, &matched);
		if (matched)
			nt_set_affinity(threads[i], &mask);
		put_task_struct(threads[i]);
	}
	kvfree(threads);

	return 0;
}

/* Takes over the reference to @pid */
static void nt_set_target(struct pid *pid)
{
	struct pid *old;

	spin_lock(&nt_lock);
	old = nt_target;
	nt_target = pid;
	nt_nr_policies = 0;
	WRITE_ONCE(nt_active, false);
	spin_unlock(&nt_lock);

	put_pid(old);
}

static int nt_copy_line(char *buf, const char __user *ubuf, size_t count)
{
	if (!count || count >= NT_BUF_SIZE)
		return -EINVAL;
	if (copy_from_user(buf, ubuf, count))
		return -EFAULT;
	buf[count] = '\0';

	return 0;
}

static ssize_t nt_pid_write(struct file *file, const char __user *ubuf,
			    size_t count, loff_t *ppos)
{
	char buf[NT_BUF_SIZE];
	struct task_struct *p;
	struct pid *pid;
	int ret, nr;

	if (!capable(CAP_SYS_NICE))
		return -EPERM;

	ret = nt_copy_line(buf, ubuf, count);
	if (ret)
		return ret;
	ret = kstrtoint(strim(buf), 10, &nr);
	if (ret)
		return ret;
	if (nr <= 0)
		return -EINVAL;

	p = find_get_task_by_vpid(nr);
	if (!p)
		return -ESRCH;
	rcu_read_lock();
	pid = get_pid(task_tgid(p));
	rcu_read_unlock();
	put_task_struct(p);
	if (!pid)
		return -ESRCH;

	nt_set_target(pid);

	return count;
}

static int nt_pid_show(struct seq_file *m, void *v)
{
	spin_lock(&nt_lock);
	seq_printf(m, "%d\n", pid_vnr(nt_target));
	spin_unlock(&nt_lock);

	return 0;
}

static int nt_pid_open(struct inode *inode, struct file *file)
{
	return single_open(file, nt_pid_show, NULL);
}

static const struct file_operations nt_pid_fops = {
	.open		= nt_pid_open,
	.read		= seq_read,
	.write		= nt_pid_write,
	.llseek		= seq_lseek,
	.release	= single_release,
};

static ssize_t nt_policy_write(struct file *file, const char __user *ubuf,
			       size_t count, loff_t *ppos)
{
	char buf[NT_BUF_SIZE], *cpus, *name;
	cpumask_t mask;
	int ret, i;

	if (!capable(CAP_SYS_NICE))
		return -EPERM;

	ret = nt_copy_line(buf, ubuf, count);
	if (ret)
		return ret;

	cpus = strim(buf);
	name = strsep(&cpus, " ");
	if (!cpus || !*name || strlen(name) >= TASK_COMM_LEN)
		return -EINVAL;
	ret = cpulist_parse(strim(cpus), &mask);
	if (ret)
		return ret;
	if (!cpumask_intersects(&mask, cpu_online_mask))
		return -EINVAL;

	spin_lock(&nt_lock);
	if (!nt_target) {
		ret = -ESRCH;
		goto unlock;
	}
	for (i = 0; i < nt_nr_policies; i++) {
		if (!strcmp(name, nt_policies[i].name))
			break;
	}
	if (i == NT_MAX_POLICIES) {
		ret = -ENOSPC;
		goto unlock;
	}
	strlcpy(nt_policies[i].name, name, sizeof(nt_policies[i].name));
	cpumask_copy(&nt_policies[i].mask, &mask);
	if (i == nt_nr_policies)
		nt_nr_policies++;
	WRITE_ONCE(nt_active, true);
unlock:
	spin_unlock(&nt_lock);
	if (ret)
		return ret;

	ret = nt_apply_to_process();

	return ret ? ret : count;
}

static int nt_policy_show(struct seq_file *m, void *v)
{
	int i;

	spin_lock(&nt_lock);
	for (i = 0; i < nt_nr_policies; i++)
		seq_printf(m, "%s %*pbl\n", nt_policies[i].name,
			   cpumask_pr_args(&nt_policies[i].mask));
	spin_unlock(&nt_lock);

	return 0;
}

static int nt_policy_open(struct inode *inode, struct file *file)
{
	return single_open(file, nt_policy_show, NULL);
}

static const struct file_operations nt_policy_fops = {
	.open		= nt_policy_open,
	.read		= seq_read,
	.write		= nt_policy_write,
	.llseek		= seq_lseek,
	.release	= single_release,
};

static ssize_t nt_reset_write(struct file *file, const char __user *ubuf,
			      size_t count, loff_t *ppos)
{
	if (!capable(CAP_SYS_NICE))
		return -EPERM;

	nt_set_target(NULL);

	return count;
}

static const struct file_operations nt_reset_fops = {
	.write		= nt_reset_write,
	.llseek		= noop_llseek,
};

static int __init nt_named_thread_affinity_init(void)
{
	struct proc_dir_entry *dir;

	dir = proc_mkdir("nt_named_thread_affinity", NULL);
	if (!dir)
		return -ENOMEM;

	/* Writes need CAP_SYS_NICE, which system_server has */
	if (!proc_create("pid", 0666, dir, &nt_pid_fops) ||
	    !proc_create("named_thread_affinity", 0666, dir,
			 &nt_policy_fops) ||
	    !proc_create("reset", 0222, dir, &nt_reset_fops)) {
		proc_remove(dir);
		return -ENOMEM;
	}

	return 0;
}
late_initcall(nt_named_thread_affinity_init);
