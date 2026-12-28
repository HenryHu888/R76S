// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Included after dw_wdt_is_enabled() in a built-in DW driver.
 * Firmware has already consumed a single trial and armed the counter.
 * No second watchdog owner or timer is needed. A userspace rollback at
 * 240 s gets another 120 s to shut down before the final physical timeout.
 */
#include <linux/ktime.h>
#include <linux/timekeeping.h>

#define R76S_ACK_WINDOW_NS (225ULL * NSEC_PER_SEC)
#define R76S_MAX_FEED_NS   (360ULL * NSEC_PER_SEC)

static const char *r76s_trial_name __ro_after_init;

static int __init r76s_trial_arg(char *s)
{
	if (s && !strcmp(s, "turbo"))
		r76s_trial_name = "turbo";
	else if (s && !strcmp(s, "open"))
		r76s_trial_name = "open";
	else if (s && !strcmp(s, "bsp"))
		r76s_trial_name = "bsp";
	else if (s && !strcmp(s, "stock"))
		r76s_trial_name = "stock";
	return 1;
}
__setup("r76s.trial=", r76s_trial_arg);

static bool r76s_feed_expired(struct dw_wdt *dw)
{
	if (likely(!READ_ONCE(dw->r76s_pending)))
		return false;
	if (ktime_get_boottime_ns() < R76S_MAX_FEED_NS)
		return false;

	pr_emerg_once("R76S: unconfirmed trial, ceasing DW reloads\n");
	return true;
}

static ssize_t r76s_trial_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	struct dw_wdt *dw = dev_get_drvdata(dev);
	const char *state = "accepted";

	if (READ_ONCE(dw->r76s_pending))
		state = r76s_feed_expired(dw) ? "expired" : "pending";
	return sysfs_emit(buf, "%s %s\n", state, r76s_trial_name);
}

static ssize_t r76s_trial_store(struct device *dev,
				struct device_attribute *attr,
				const char *buf, size_t count)
{
	struct dw_wdt *dw = dev_get_drvdata(dev);

	if (count != strlen(r76s_trial_name) + 1 || buf[count - 1] != '\n' ||
	    memcmp(buf, r76s_trial_name, count - 1))
		return -EINVAL;
	if (ktime_get_boottime_ns() >= R76S_ACK_WINDOW_NS)
		return -ETIMEDOUT;
	if (!watchdog_active(&dw->wdd) || !dw_wdt_is_enabled(dw))
		return -EAGAIN;
	if (!xchg(&dw->r76s_pending, 0))
		return -EALREADY;
	dev_info(dev, "R76S %s accepted, retaining ordinary DW supervision\n",
		 r76s_trial_name);
	return count;
}

static DEVICE_ATTR_RW(r76s_trial);

static struct attribute *r76s_trial_attrs[] = {
	&dev_attr_r76s_trial.attr,
	NULL
};

static const struct attribute_group r76s_trial_group = {
	.attrs = r76s_trial_attrs,
};

static void r76s_watch_trial(struct dw_wdt *dw, struct device *dev)
{
	if (!r76s_trial_name || !of_machine_is_compatible("rockchip,rk3576") ||
	    (!of_machine_is_compatible("friendlyarm,nanopi-r76s") &&
	     !of_machine_is_compatible("friendlyelec,nanopi-r76s")) ||
	    dw->rate != 24000000 || dw->rst)
		return;

	WRITE_ONCE(dw->r76s_pending, 1);
	if (devm_device_add_group(dev, &r76s_trial_group))
		dev_err(dev, "R76S confirmation unavailable, trial must roll back\n");
	else
		dev_info(dev, "R76S %s awaiting confirmation, DW reload limit 360 s\n",
			 r76s_trial_name);
}
