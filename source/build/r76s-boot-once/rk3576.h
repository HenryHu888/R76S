/* SPDX-License-Identifier: GPL-2.0+ */
#ifndef CONFIG_ROCKCHIP_RK3576
#error "R76S boot-once platform is for RK3576 only"
#endif

#include <asm/arch-rockchip/cru_rk3576.h>
#include <clk.h>
#include <dt-bindings/clock/rockchip,rk3576-cru.h>
#include <mmc.h>

static bool r76s_media_ok(struct blk_desc *desc)
{
	struct mmc *mmc;

	if (!of_machine_is_compatible("friendlyarm,nanopi-r76s") ||
	    !of_machine_is_compatible("rockchip,rk3576") ||
	    desc->uclass_id != UCLASS_MMC || desc->devnum > 1 || desc->hwpart)
		return false;

	mmc = find_mmc_device(desc->devnum);
	return mmc && mmc_get_blk_desc(mmc) == desc &&
	       r76s_slot_matches(desc->devnum, IS_SD(mmc), dev_read_addr(mmc->dev),
				  dev_read_bool(mmc->dev, "non-removable"),
				  dev_read_bool(mmc->dev, "no-mmc"));
}

static int r76s_flush(struct blk_desc *desc)
{
	return r76s_mmc_flush(find_mmc_device(desc->devnum));
}

static int r76s_timer_lookup(struct r76s_timer *timer)
{
	ofnode node = ofnode_path("/soc/watchdog@2ace0000");
	struct rk3576_clk_priv *priv;
	struct clk tclk = {}, pclk = {};
	fdt_size_t size;

	if (!ofnode_valid(node) || !ofnode_is_enabled(node) ||
	    !ofnode_device_is_compatible(node, "rockchip,rk3576-wdt") ||
	    !ofnode_device_is_compatible(node, "snps,dw-wdt") ||
	    ofnode_get_addr_size_index(node, 0, &size) != 0x2ace0000 ||
	    size < 0x100 ||
	    clk_get_by_name_nodev(node, "tclk", &tclk) ||
	    clk_get_by_name_nodev(node, "pclk", &pclk) ||
	    !tclk.dev || tclk.dev != pclk.dev ||
	    !device_is_compatible(tclk.dev, "rockchip,rk3576-cru") ||
	    dev_read_addr(tclk.dev) != 0x27200000 ||
	    tclk.id != TCLK_WDT0 || pclk.id != PCLK_WDT0 ||
	    clk_get_rate(&tclk) != OSC_HZ)
		return -ENODEV;

	priv = dev_get_priv(tclk.dev);
	if (!priv || !priv->cru)
		return -ENODEV;
	timer->base = (u32 __iomem *)ofnode_get_addr(node);
	timer->gate = &priv->cru->clkgate_con[16];
	timer->bus = &priv->cru->clkgate_con[11];
	return 0;
}

#define r76s_read(reg) readl(reg)
#define r76s_write(val, reg) writel(val, reg)
