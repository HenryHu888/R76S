// SPDX-License-Identifier: GPL-2.0-only
/*
 * NanoPi R76S: steer the two independent DesignWare MSI parent interrupts.
 * Both hosts use the internal iMSI-RX block with MSI_FLAG_NO_AFFINITY.
 * The chained GIC parent has no normal line in /proc/interrupts.
 * Only change affinity on an existing, active mapping. No MMIO or new IRQ.
 */
#include <linux/cpu.h>
#include <linux/cpuhotplug.h>
#include <linux/interrupt.h>
#include <linux/irq.h>
#include <linux/irqdomain.h>
#include <linux/module.h>
#include <linux/of_address.h>
#include <linux/of_irq.h>
#include <linux/pci.h>
#include <linux/rcupdate.h>

struct r76s_port {
	const char *name;
	unsigned int cpu;
	unsigned int irq;
	cpumask_t saved;
	cpumask_t expected;
	struct irq_domain *domain;
	void *handler;
	unsigned int intid;
	bool owned;
	bool changed;
};

static struct r76s_port ports[] = {
	{ .name = "lan", .cpu = 4 },
	{ .name = "wan", .cpu = 5 },
};
static int hotplug_state;
static unsigned int spare_mask;

module_param_named(lan_cpu, ports[0].cpu, uint, 0444);
module_param_named(wan_cpu, ports[1].cpu, uint, 0444);
module_param_named(spare_mask, spare_mask, uint, 0444);
MODULE_PARM_DESC(lan_cpu, "Online Cortex-A72 for LAN (default 4)");
MODULE_PARM_DESC(wan_cpu, "Online Cortex-A72 for WAN (default 5)");
MODULE_PARM_DESC(spare_mask, "Other allowed A72s for hotplug, bits 4-7 (default none)");

static const struct kernel_param_ops status_ops = { .get = param_get_uint };
module_param_cb(lan_irq, &status_ops, &ports[0].irq, 0444);
module_param_cb(wan_irq, &status_ops, &ports[1].irq, 0444);

static bool big_core(unsigned int cpu)
{
	struct device_node *np;
	bool ok;

	if (cpu >= nr_cpu_ids || !cpu_online(cpu))
		return false;
	np = of_get_cpu_node(cpu, NULL);
	ok = np && of_device_is_compatible(np, "arm,cortex-a72");
	of_node_put(np);
	return ok;
}

static int port_id(unsigned int domain, u64 base, unsigned int spi)
{
	if (domain == 0 && (base == 0x22000000 || base == 0x2a200000) &&
	    spi == 283)
		return 0;
	if (domain == 1 && (base == 0x22400000 || base == 0x2a210000) &&
	    spi == 269)
		return 1;
	return -ENODEV;
}

/* The PCIe controller owns the IRQ. Remember identity only, never follow
 * cached domain or handler pointers. Drop ownership on operator changes.
 */
static bool still_owned(struct r76s_port *p, struct irq_data *d)
{
	return p->owned && d && d->domain == p->domain && d->hwirq == p->intid &&
	       irq_data_get_irq_handler_data(d) == p->handler &&
	       irqd_is_activated(d) && !irqd_irq_disabled(d) &&
	       !irqd_affinity_is_managed(d) && irqd_can_balance(d) &&
	       cpumask_equal(irq_data_get_affinity_mask(d), &p->expected);
}

static unsigned int target(unsigned int i, unsigned int cpu, bool leaving)
{
	unsigned int n, dst = ports[i].cpu;
	struct r76s_port *peer = &ports[i ^ 1];

	if (cpu_online(dst) && (!leaving || cpu != dst))
		return dst;
	/* Try opposite ends of the validated spare set to keep the two
	 * parents separate. Never infer eligibility from online status alone.
	 */
	for (n = 0; n < 4; n++) {
		dst = i ? 7 - n : 4 + n;
		if ((spare_mask & (1U << dst)) && cpu_online(dst) &&
		    (!leaving || cpu != dst))
			return dst;
	}
	dst = peer->cpu;
	if (peer->irq && cpu_online(dst) && (!leaving || cpu != dst))
		return dst;
	return nr_cpu_ids;
}

/* These are ordinary chained interrupts. The core migrates them on CPU
 * removal, but only automatically restores managed IRQs. During hotplug
 * use the other already-validated A72 if possible. Never take the PCI
 * rescan lock under the hotplug writer, nor touch endpoint registers.
 */
static int rebalance(unsigned int cpu, bool leaving)
{
	unsigned int i;

	if (cpu != ports[0].cpu && cpu != ports[1].cpu &&
	    (cpu >= 8 || !(spare_mask & (1U << cpu))))
		return 0;
	rcu_read_lock();
	for (i = 0; i < 2; i++) {
		struct r76s_port *p = &ports[i];
		struct irq_data *d;
		unsigned int dst;
		int err;

		if (!p->irq || !p->owned)
			continue;
		d = irq_get_irq_data(p->irq);
		if (!still_owned(p, d)) {
			p->owned = false;
			continue;
		}
		dst = target(i, cpu, leaving);
		if (dst >= nr_cpu_ids) {
			/* No allowed CPUs remain. Leave migration to the
			 * IRQ core. Only reclaim its exact fallback mask later.
			 */
			if (leaving && cpumask_equal(&p->expected, cpumask_of(cpu))) {
				cpumask_copy(&p->expected, cpu_online_mask);
				cpumask_clear_cpu(cpu, &p->expected);
			}
			continue;
		}
		if (cpumask_equal(&p->expected, cpumask_of(dst)))
			continue;
		err = irq_set_affinity(p->irq, cpumask_of(dst));
		if (err) {
			p->owned = false;
			pr_warn("R76S %s IRQ%u CPU%u rejected (%d), leaving routing to the IRQ core\n",
				p->name, p->irq, dst, err);
			continue;
		}
		cpumask_copy(&p->expected, cpumask_of(dst));
		p->changed = !cpumask_equal(&p->saved, &p->expected);
	}
	rcu_read_unlock();
	/* Routing failures must never block CPU or system power transitions. */
	return 0;
}

static int parent_online(unsigned int cpu)
{
	return rebalance(cpu, false);
}

static int parent_offline(unsigned int cpu)
{
	return rebalance(cpu, true);
}

/* Hold PCI rescan/remove and CPU hotplug read locks while walking devices. */
static void steer_endpoint(struct pci_dev *pdev, bool restore)
{
	struct pci_host_bridge *host = pci_find_host_bridge(pdev->bus);
	struct device_node *np;
	struct of_phandle_args spec;
	struct irq_domain *dom;
	struct irq_data *data;
	struct resource regs;
	struct r76s_port *port;
	unsigned int irq;
	int idx, id, err;

	if (!host || !host->dev.parent || !pci_dev_msi_enabled(pdev))
		return;
	np = host->dev.parent->of_node;
	if (!np || !of_device_is_compatible(np, "rockchip,rk3576-pcie") ||
	    of_address_to_resource(np, 0, &regs))
		return;
	idx = of_property_match_string(np, "interrupt-names", "msi");
	if (idx < 0 || of_irq_parse_one(np, idx, &spec))
		return;
	if (spec.args_count != 3 || spec.args[0] != 0 ||
	    spec.args[2] != IRQ_TYPE_LEVEL_HIGH ||
	    !of_device_is_compatible(spec.np, "arm,gic-400"))
		goto put;
	id = port_id(pci_domain_nr(pdev->bus), regs.start, spec.args[1]);
	if (id < 0)
		goto put;
	dom = irq_find_host(spec.np);
	if (!dom)
		goto put;
	/* The DT encodes SPI offsets. Linux stores the full hardware INTID. */
	irq = irq_find_mapping(dom, spec.args[1] + 32);
	if (!irq)
		goto put;
	data = irq_get_irq_data(irq);
	if (!data || data->domain != dom || data->hwirq != spec.args[1] + 32 ||
	    !irq_data_get_irq_handler_data(data) || !irqd_is_activated(data) ||
	    irqd_irq_disabled(data) || irqd_affinity_is_managed(data) ||
	    !irqd_can_balance(data))
		goto put;
	port = &ports[id];
	if (restore) {
		/* Preserve later operator changes and skip remapped controllers. */
		if (port->changed && irq == port->irq && still_owned(port, data) &&
		    cpumask_intersects(&port->saved, cpu_online_mask)) {
			err = irq_set_affinity(irq, &port->saved);
			if (err)
				pci_warn(pdev, "MSI parent restore failed (%d)\n", err);
		}
		goto put;
	}
	if (port->irq || !big_core(port->cpu))
		goto put;
	cpumask_copy(&port->saved, irq_data_get_affinity_mask(data));
	err = irq_set_affinity(irq, cpumask_of(port->cpu));
	if (err) {
		pci_warn(pdev, "MSI parent affinity rejected (%d)\n", err);
		goto put;
	}
	port->irq = irq;
	port->handler = irq_data_get_irq_handler_data(data);
	port->domain = data->domain;
	port->intid = spec.args[1] + 32;
	cpumask_copy(&port->expected, cpumask_of(port->cpu));
	port->owned = true;
	port->changed = !cpumask_equal(&port->saved, cpumask_of(port->cpu));
	pci_info(pdev, "R76S %s MSI parent INTID %lu Linux IRQ %u CPU %u effective %*pbl\n",
		 port->name, data->hwirq, irq, port->cpu,
		 cpumask_pr_args(irq_data_get_effective_affinity_mask(data)));
put:
	of_node_put(spec.np);
}

static int steer(bool restore)
{
	struct pci_dev *pdev = NULL;
	unsigned int n;
	int ret = 0;

	pci_lock_rescan_remove();
	cpus_read_lock();
	if (!restore) {
		for (n = 4; n <= 7; n++)
			if ((spare_mask & (1U << n)) &&
			    (n == ports[0].cpu || n == ports[1].cpu || !big_core(n)))
				spare_mask &= ~(1U << n);
		hotplug_state = cpuhp_setup_state_nocalls_cpuslocked(CPUHP_AP_ONLINE_DYN,
					"r76s/msi:online", parent_online, parent_offline);
		if (hotplug_state < 0) {
			ret = hotplug_state;
			goto out;
		}
	} else {
		cpuhp_remove_state_nocalls_cpuslocked(hotplug_state);
	}
	while ((pdev = pci_get_device(PCI_VENDOR_ID_REALTEK, 0x8125, pdev)))
		steer_endpoint(pdev, restore);
	if (!restore && !ports[0].irq && !ports[1].irq) {
		cpuhp_remove_state_nocalls_cpuslocked(hotplug_state);
		ret = -ENODEV;
	}
out:
	cpus_read_unlock();
	pci_unlock_rescan_remove();
	return ret;
}

static int __init r76s_msi_init(void)
{
	if (!(of_machine_is_compatible("friendlyarm,nanopi-r76s") ||
	      of_machine_is_compatible("friendlyelec,nanopi-r76s")) ||
	    !of_machine_is_compatible("rockchip,rk3576"))
		return -ENODEV;
	if (ports[0].cpu == ports[1].cpu || (spare_mask & ~0xf0U))
		return -EINVAL;
	return steer(false);
}

static void __exit r76s_msi_exit(void)
{
	steer(true);
}

module_init(r76s_msi_init);
module_exit(r76s_msi_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("NanoPi R76S dual RTL8125 DesignWare MSI parent steering");
MODULE_VERSION("1.2");
