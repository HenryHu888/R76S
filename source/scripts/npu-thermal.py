#!/usr/bin/python3
"""Expose the RKNN devfreq policy to the RK3576 TSADC cooling map."""
from pathlib import Path
import sys

path = Path(sys.argv[1]) / "src/rknpu_devfreq.c"
text = path.read_text()
needle = "int rknpu_devfreq_init(struct rknpu_device *rknpu_dev)\n{"
assert text.count(needle) == 1
text = text.replace("#include <linux/devfreq.h>",
                    "#include <linux/devfreq.h>\n#include <linux/devfreq_cooling.h>")
text = text.replace(needle, """static void r76s_remove_cooling(void *data)
{
	devfreq_cooling_unregister(data);
}

""" + needle + "\n\tstruct thermal_cooling_device *cooling;")
needle = "rknpu_dev->devfreq->last_status.busy_time = 1;"
assert text.count(needle) == 1
text = text.replace(needle, needle + """
	cooling = of_devfreq_cooling_register(dev->of_node, rknpu_dev->devfreq);
	if (IS_ERR(cooling)) {
		dev_warn(dev, "cannot register RKNN cooling: %ld\\n", PTR_ERR(cooling));
	} else if (devm_add_action_or_reset(dev, r76s_remove_cooling, cooling)) {
		dev_warn(dev, "cannot keep RKNN cooling registration\\n");
	}
""")
path.write_text(text)
