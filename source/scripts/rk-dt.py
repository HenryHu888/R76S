#!/usr/bin/python3
"""Prepare mutually exclusive RK and upstream video/NPU bindings for NanoPi R76S."""
from pathlib import Path
import re

dt = Path("arch/arm64/boot/dts/rockchip")
repo = Path("/repo/work/src")
src = repo / "cool-rockchip/files" / dt
bsp = (Path("/build/src/linux-bsp") / dt / "rk3576.dtsi").read_text()
npu = (repo / "cool-npu/files" / dt / "rk3576-npu-opp.dtsi").read_text()
board = "rk3576-nanopi-r76s"


def node(text, label):
    match = re.search(r"(?m)^\s*(" + label + r": [^{}]+\{)", text)
    if not match:
        raise RuntimeError("No node " + label)
    start = match.start(1)
    level = 0
    for end in range(start, len(text)):
        if text[end] == "{":
            level += 1
        if text[end] == "}":
            level -= 1
            if level == 0:
                return text[start:end + 2].strip() + "\n"
    raise RuntimeError("Unbalanced " + label)


def enabled(label):
    n = node(bsp, label).replace('status = "disabled"', 'status = "okay"')
    n = n.replace('"rockchip,iommu-v2"', '"rockchip,rk3576-iommu", "rockchip,rk3568-iommu"')
    return n


def replace(text, old, new):
    if text.count(old) != 1:
        raise RuntimeError("Expected exactly one " + old)
    return text.replace(old, new)


base = (src / (board + ".dts")).read_text()
soc = dt / "rk3576.dtsi"
if soc.exists():
    current = soc.read_text()
    fixed = current.replace("vdec: video-codec@27b00000 {", "vdec: video-codec@27b00100 {")
    if fixed != current:
        soc.write_text(fixed)
base = replace(base, '#include "rk3576-pro-opp.dtsi"', '')
base = replace(base, '0x00100000 0 0 0 0', '0x00200000 0 0 0 0')
base = replace(base, 'pcie@10,0 {', 'pcie@20,0 {')
base = replace(base, 'pcie@1,0 {', 'pcie@0,0 {')
base = replace(base, 'aliases {', 'aliases {\n\t\tethernet0 = &rtl8125_2;\n\t\tethernet1 = &rtl8125_1;')
base += '\n&pd_gpu { domain-supply = <&vdd_gpu_s0>; };\n'
# RGA2 IDs and clock names follow the RK3576 BSP. Never import another board's pins.
rga = ["rga2_core0", "rga2_core0_mmu", "rga2_core1", "rga2_core1_mmu"]
media = ["rkvenc0", "rkvenc0_mmu", "rkvenc1", "rkvenc1_mmu", "iep", "iep_mmu"]
media += ["vdpp", "jpegd", "jpege", "jpeg_mmu", "crypto"]
shared = '\n/ {\n' + enabled("mpp_srv") + enabled("rkvenc_ccu") + 'soc {\n'
shared += ''.join(map(enabled, rga + media)) + '};\n};\n'
(dt / "rk3576-pro-opp.dtsi").write_bytes((src / "rk3576-pro-opp.dtsi").read_bytes())
pro = '\n#include "rk3576-pro-opp.dtsi"\n'
# Request the normal clock path once via SCMI. Panfrost then owns the
# CRU gate and divider. Neither the GPU nor its transitions retune a PLL.
# Limit both performance profiles to AUPLL / 1. CPLL / 1 (1 GHz) was
# exposed during the T7 Panfrost timeout and has not passed board validation.
# Keep the recovery DT exactly as it was before the extra operating points.
pro += r"""
&gpu {
	assigned-clocks = <&cru CLK_GPU>, <&scmi_clk SCMI_CLK_GPU>;
	assigned-clock-rates = <198000000>, <200000000>;
};
&gpu_opp_table {
	/delete-node/ opp-300000000;
	/delete-node/ opp-400000000;
	/delete-node/ opp-600000000;
	/delete-node/ opp-700000000;
	/delete-node/ opp-800000000;
	/delete-node/ opp-900000000;
	/delete-node/ opp-950000000;
"""
# 500 MHz (CPLL / 2) and its upstream voltage are retained.
for rate, uv in [(198000000,700000),(297000000,700000),(396000000,700000),
                 (594000000,712500),(702000000,775000),(786432000,812500)]:
    pro += f"""
	opp-{rate} {{
		opp-hz = /bits/ 64 <{rate}>;
		opp-microvolt = <{uv} {uv} {max(850000,uv)}>;
	}};
"""
pro += "};\n"
# On the standard BL31 table the two legacy Cooluc top IDs are refused.
# The new top rows use the same PVTPLL length/fraction as those legacy IDs.
# On turbo retain the Cooluc voltage at these rows too. No raw regulator or
# PLL writes. Open and stock keep the upstream voltage at these two rates.
turbo_supply = r"""
&cluster0_opp_table {
	opp-2016000000 { opp-microvolt = <975000 975000 975000>; };
};
&cluster1_opp_table {
	opp-2208000000 { opp-microvolt = <975000 975000 975000>; };
};
"""
# One IOMMU provider with four banks serves the single RKNN device. In the
# upstream profile the two cores each retain their own two-bank IOMMU.
rk = re.sub(r'&rknn_(?:core|mmu)_[01] \{.*?\};', '', base, flags=re.S)
rk += r"""
/delete-node/ &rknn_core_0;
/delete-node/ &rknn_core_1;
/delete-node/ &rknn_mmu_0;
/delete-node/ &rknn_mmu_1;
/delete-node/ &vdec;
/delete-node/ &vdec_mmu;
"""
# Use the Cooluc rknpu branch OPP table with RK3576 BSP interrupts, clock
# ordering and the combined IOMMU binding expected by rknpu. The port uses
# 'scmi_clk' as the OPP clock, not the first AXI gate.
rn = enabled("rknpu")
rn = rn.replace("&scmi_clk CLK_RKNN_DSU0", "&scmi_clk SCMI_CLK_RKNN_DSU0")
rn = rn.replace('clock-names = "clk_npu"', 'clock-names = "scmi_clk"')
# BL31 touches the NPU PVTPLL above the 200 MHz bypass. The genpd
# transition clocks are no longer held when devfreq calls the SCMI driver.
# Scope this extra gate to the RKNN consumer and its runtime references.
rn = replace(rn, '<&cru HCLK_RKNN_CBUF>;',
             '<&cru HCLK_RKNN_CBUF>, <&cru PCLK_NPUTOP_ROOT>;')
rn = replace(rn, '"aclk_cbuf", "hclk_cbuf";',
             '"aclk_cbuf", "hclk_cbuf", "pclk";')
rn = rn.replace("assigned-clocks = <&cru CLK_RKNN_DSU0>", "assigned-clocks = <&scmi_clk SCMI_CLK_RKNN_DSU0>")
rn = replace(rn, 'operating-points-v2', 'rknpu-supply = <&vdd_npu_s0>;\n\t\toperating-points-v2')
# Let the DMA API allocate per-task RCB memory if SRAM is not reserved.
# The MPP service and the mainline decoder must not claim the same IRQ.
rd = enabled('rkvdec')
rd = rd.replace("rockchip,taskqueue-node = <5>;", "rockchip,taskqueue-node = <5>;\n\t\trockchip,skip-pmu-idle-request;")
# Mainline resumes this supplier before the RKNN consumer enters probe.
# The BSP has a single four-bank IOMMU, but the registers live in two
# separately gated domains. Supply the union of the Cooluc core clocks.
mmu = enabled("rknpu_mmu")
mmu = replace(mmu,
              'clocks = <&cru ACLK_RKNN0>, <&cru ACLK_RKNN1>, <&cru ACLK_RKNN_CBUF>, <&cru HCLK_RKNN_CBUF>;',
              '''clocks = <&cru ACLK_RKNN0>, <&cru ACLK_RKNN1>,
			 <&cru ACLK_RKNN_CBUF>, <&cru HCLK_RKNN_CBUF>,
			 <&cru HCLK_RKNN_ROOT>, <&cru CLK_RKNN_DSU0>;''')
mmu = replace(mmu, 'clock-names = "aclk0", "aclk1", "a_iface", "h_iface";',
              '''clock-names = "aclk0", "aclk1", "a_iface", "h_iface", "hclk", "npu";
		power-domains = <&power RK3576_PD_NPU0>, <&power RK3576_PD_NPU1>;
		power-domain-names = "npu0", "npu1";''')
rk += '\n/ {\n' + node(npu, 'npu_opp_table') + 'soc {\n' + rn + mmu
rk += rd + enabled('rkvdec_mmu') + '};\n};\n'
rk += r"""
&npu_thermal {
	polling-delay-passive = <100>;
	trips {
		npu_alert: npu-alert {
			temperature = <85000>;
			hysteresis = <5000>;
			type = "passive";
		};
	};
	cooling-maps {
		map0 {
			trip = <&npu_alert>;
			cooling-device = <&rknpu THERMAL_NO_LIMIT THERMAL_NO_LIMIT>;
		};
	};
};
"""
# The stock entry has no out-of-tree MPP / RGA / RKNN device to initialise.
for suffix, source in [("", rk + shared + pro + turbo_supply), ("-open", base + shared + pro),
                       ("-stock", base)]:
    (dt / (board + suffix + ".dts")).write_text(source)
