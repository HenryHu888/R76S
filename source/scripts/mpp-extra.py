#!/usr/bin/python3
"""Use the RK3576 BSP backends and the LTS port's bounded register API."""
from pathlib import Path
import re
import sys

origin = Path("/build/src/linux-bsp/drivers/video/rockchip/mpp")
dest = Path(sys.argv[1]) if len(sys.argv) > 1 else Path("drivers/video/rockchip/mpp")
mk, kc = dest / "Makefile", dest / "Kconfig"
for device in ("jpgdec", "jpgenc", "vdpp"):
    name = f"mpp_{device}.c"
    source = (origin / name).read_text()
    # BSP has one format per table here. LTS also bounds the format index
    # by the number of table entries (not the register count of an entry).
    # A zero-initialised trans_count would reject even format 0.
    tables = {"jpgdec": ["jpgdec_v1_trans"] * 2, "jpgenc": ["jpgenc_v1_trans"] * 2,
              "vdpp": ["vdpp1_trans", "vdpp2_trans", "vdpp3_trans"]}
    field = r"(?m)^\t\.trans_info = (\w+),$"
    if re.findall(field, source) != tables[device] or ".trans_count" in source:
        raise ValueError(f"Review changed BSP translation tables in {name}")
    source = re.sub(field, r"\g<0>\n\t.trans_count = ARRAY_SIZE(\1),", source)
    # JPEG embeds a fixed register array. VDPP allocates its register file
    # from the SoC-specific hw_info plus a separate ZME range.
    bound = "task->mpp_task.hw_info->reg_num" if device == "vdpp" else "ARRAY_SIZE(task->reg)"
    assert source.count("task->reg, &task->off_inf);") == 1
    source = source.replace("task->reg, &task->off_inf);", f"task->reg,\n\t\t\t\t\t{bound}, &task->off_inf);")
    source, count = re.subn(
        r"mpp_translate_reg_offset_info\(&task->mpp_task,\s*&task->off_inf, task->reg\);\s*return 0;",
        "return mpp_translate_reg_offset_info(&task->mpp_task, &task->off_inf,\n"
        f"\t\t\t\t\t     task->reg, {bound});", source)
    assert count == 1
    if not (dest / name).exists() or (dest / name).read_text() != source:
        (dest / name).write_text(source)
    symbol = f"ROCKCHIP_MPP_{device.upper()}"
    if f"CONFIG_{symbol}" not in mk.read_text():
        with mk.open("a") as f:
            f.write(f"rk_vcodec-$(CONFIG_{symbol}) += mpp_{device}.o\n")
    if f"config {symbol}\n" not in kc.read_text():
        with kc.open("a") as f:
            f.write(f'\nconfig {symbol}\n\tbool "RK3576 {device.upper()}"\n'
                    '\tdepends on ROCKCHIP_MPP_SERVICE && ARM64\n\tdefault y\n')

# The cores may probe ahead of the CCU. Keep cleanup and the original
# return status, and let dev_err_probe distinguish deferral from failure.
enc = dest / "mpp_rkvenc2.c"
source = enc.read_text()
before = 'dev_err(dev, "attach ccu failed\\n");'
after = 'ret = dev_err_probe(dev, ret, "attach ccu failed\\n");'
if source.count(before) + source.count(after) != 1:
    raise ValueError("Review changed RKVENC2 CCU probe")
if before in source:
    enc.write_text(source.replace(before, after))
