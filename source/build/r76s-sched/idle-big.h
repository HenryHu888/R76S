// SPDX-License-Identifier: GPL-2.0-only
/* Included by kernel/sched/fair.c for the two R76S arm64 trees. */
#include <linux/of.h>
#include <linux/sched/isolation.h>

static int __read_mostly r76s_big_first;

#ifdef CONFIG_SYSCTL
static struct ctl_table r76s_big_sysctls[] = {
	{
		.procname = "sched_r76s_big_first",
		.data = &r76s_big_first,
		.maxlen = sizeof(int),
		.mode = 0644,
		.proc_handler = proc_dointvec_minmax,
		.extra1 = SYSCTL_ZERO,
		.extra2 = SYSCTL_ONE,
	},
};

static int __init r76s_sched_init(void)
{
	unsigned int cpu;

	if (!of_machine_is_compatible("rockchip,rk3576") ||
	    (!of_machine_is_compatible("friendlyarm,nanopi-r76s") &&
	     !of_machine_is_compatible("friendlyelec,nanopi-r76s")) ||
	    num_possible_cpus() != 8)
		return 0;

	for (cpu = 0; cpu < 8; cpu++) {
		struct device_node *np = of_get_cpu_node(cpu, NULL);
		bool match = of_device_is_compatible(np,
			cpu < 4 ? "arm,cortex-a53" : "arm,cortex-a72");

		of_node_put(np);
		if (!match)
			return 0;
	}
	register_sysctl_init("kernel", r76s_big_sysctls);
	WRITE_ONCE(r76s_big_first, 1);
	pr_info("R76S: fair tasks prefer idle A72 CPUs within their allowed domain\n");
	return 0;
}
late_initcall(r76s_sched_init);
#endif

/*
 * Linux has already chosen a destination. Preserve its big-cluster choices,
 * fixed affinity and overloaded fallback. Do not cross a scheduler partition.
 * An idle A72 under substantial capacity pressure is not a promotion target.
 * The WF_CURRENT_CPU shortcut precedes both call sites.
 */
static inline int r76s_idle_big(struct task_struct *p, int prev, int target)
{
	unsigned int i, first;
	int result = target;

	if (!READ_ONCE(r76s_big_first) || (unsigned int)target >= 4 ||
	    p->nr_cpus_allowed <= 1 || (p->flags & PF_KTHREAD) ||
	    is_migration_disabled(p) || task_has_idle_policy(p))
		return target;

	first = (prev >= 4 && prev < 8) ? (prev - 4) : (task_pid_nr(p) & 3);
	rcu_read_lock();
	for (i = 0; i < 4; i++) {
		int cpu = 4 + ((first + i) & 3);

		if (!cpumask_test_cpu(cpu, p->cpus_ptr) || !cpu_active(cpu) ||
		    !housekeeping_cpu(cpu, HK_TYPE_DOMAIN) ||
		    READ_ONCE(cpu_rq(target)->rd) != READ_ONCE(cpu_rq(cpu)->rd) ||
		    !available_idle_cpu(cpu) ||
		    !sched_cpu_cookie_match(cpu_rq(cpu), p))
			continue;
		if (arch_scale_cpu_capacity(cpu) <= arch_scale_cpu_capacity(target) ||
		    get_actual_cpu_capacity(cpu) * 4 < arch_scale_cpu_capacity(cpu) * 3 ||
		    capacity_of(cpu) < capacity_of(target))
			continue;
		result = cpu;
		break;
	}
	rcu_read_unlock();
	return result;
}
