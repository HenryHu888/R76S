// SPDX-License-Identifier: GPL-2.0+
/*
 * R76S one-shot boot. A missing, stale or malformed request cannot
 * authorize a trial. The menu and its permanent default are immutable.
 */
#include <asm/io.h>
#include <blk.h>
#include <bootflow.h>
#include <dm.h>
#include <env.h>
#include <extlinux.h>
#include <fat.h>
#include <fs.h>
#include <linux/libfdt.h>
#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/string.h>
#include <malloc.h>
#include <memalign.h>
#include <part.h>
#include <pxe_utils.h>
#include <r76s_once.h>

struct r76s_timer {
	u32 __iomem *base;
	u32 __iomem *gate;
	u32 __iomem *bus;
};

static bool r76s_slot_matches(int devnum, bool sd, u64 addr,
			       bool fixed, bool no_mmc)
{
	if (devnum == 0)
		return !sd && addr == 0x2a330000 && fixed;
	return devnum == 1 && sd && addr == 0x2a310000 && !fixed && no_mmc;
}

#include "r76s_once_platform.h"

static const char *const profiles[] = { "turbo", "open", "bsp", "stock" };

/*
 * A new bootflow or a new PXE context must not grant a second trial.
 * Only a new U-Boot process clears this latch. Never persist it in env.
 */
static bool r76s_menu_seen;
static int r76s_first_slot;
static char r76s_first_boot[UUID_STR_LEN + 1];
static char r76s_first_root[UUID_STR_LEN + 1];

static void remember_menu(struct blk_desc *desc)
{
	struct disk_partition part;

	r76s_menu_seen = true;
	r76s_first_slot = desc->devnum;
	/* Do not probe other slots or retain a pointer to removable media. */
	if (!CONFIG_IS_ENABLED(PARTITION_UUIDS) || desc->part_type != PART_TYPE_EFI)
		return;
	if (!part_get_info(desc, 1, &part))
		strlcpy(r76s_first_boot, disk_partition_uuid(&part),
			sizeof(r76s_first_boot));
	if (!part_get_info(desc, 2, &part))
		strlcpy(r76s_first_root, disk_partition_uuid(&part),
			sizeof(r76s_first_root));
}

static struct pxe_label *find_label(struct pxe_menu *cfg, const char *name)
{
	struct pxe_label *entry, *match = NULL;
	const char *profile;
	size_t len = strlen(name);

	list_for_each_entry(entry, &cfg->labels, list) {
		if (!entry->name || strcmp(entry->name, name))
			continue;
		if (match || entry->localboot || !entry->kernel ||
		    entry->kernel[0] != '/' || !entry->fdt || entry->fdt[0] != '/' ||
		    !entry->append || strstr(entry->append, "r76s.trial=") ||
		    strchr(entry->append, '$') || entry->ipappend ||
		    strlen(entry->append) + sizeof(" r76s.trial=") + len >
			    CONFIG_SYS_CBSIZE)
			return NULL;

		profile = strstr(entry->append, "r76s.profile=");
		if (!profile || (profile != entry->append && profile[-1] != ' '))
			return NULL;
		profile += strlen("r76s.profile=");
		if (strncmp(profile, name, len) ||
		    (profile[len] && profile[len] != ' ') ||
		    strstr(profile, "r76s.profile="))
			return NULL;
		match = entry;
	}
	return match;
}

static const char *request_name(const u8 *data, u32 size)
{
	char expected[32];
	int i, n;

	for (i = 0; i < ARRAY_SIZE(profiles); i++) {
		n = snprintf(expected, sizeof(expected), "R76S-R13 %s\n", profiles[i]);
		if (n == size && !memcmp(data, expected, n))
			return profiles[i];
	}
	return NULL;
}

static int consume(struct blk_desc *desc, lbaint_t sector, u8 *before,
		   u32 size)
{
	ALLOC_CACHE_ALIGN_BUFFER(u8, check, 512);
	lbaint_t found;
	u32 len;

	/*
	 * Only the existing data sector changes. Never update a directory,
	 * FAT entry, FSInfo or partition metadata. The tombstone records
	 * consumption, not a verdict on the subsequent boot.
	 */
	memcpy(before + 5, "OLD", 3);
	if (blk_dwrite(desc, sector, 1, before) != 1 || r76s_flush(desc))
		return -EIO;
	blkcache_invalidate(desc->uclass_id, desc->devnum);
	if (r76s_fat_marker(&found, &len) || found != sector || len != size ||
	    blk_dread(desc, found, 1, check) != 1 ||
	    memcmp(check, before, 512))
		return -EIO;
	return 0;
}

/*
 * The title is a read-only fallback hint, never permission to write a
 * sector. A damaged .ID must not let PXE silently boot the next label
 * (which may be overclocked) after failing to load the stock pair.
 */
static bool r13_title(const struct pxe_label *label)
{
	return label->menu && (strstr(label->menu, "-r76s-r13 | ") ||
			       strstr(label->menu, "-r76s-media-r13 | "));
}

static bool r13_paths(const struct pxe_label *label)
{
	const char *const endings[] = {
		".dtb", "-header-gpio.dtb", "-header-uart6.dtb",
		"-header-i2c4.dtb", "-header-spi3.dtb",
	};
	const char *prefix;
	int i;

	if (!label || label->initrd || label->fdtoverlays || label->fdtdir)
		return false;
	if (!strcmp(label->name, "bsp")) {
		if (strcmp(label->kernel, "/bsp/Image"))
			return false;
		prefix = "/bsp/rk3576-nanopi-r76s";
	} else {
		if (strcmp(label->kernel, "/lts/Image"))
			return false;
		if (!strcmp(label->name, "stock"))
			prefix = "/lts/rk3576-nanopi-r76s-stock";
		else if (!strcmp(label->name, "open"))
			prefix = "/lts/rk3576-nanopi-r76s-open";
		else
			prefix = "/lts/rk3576-nanopi-r76s";
	}
	if (strncmp(label->fdt, prefix, strlen(prefix)))
		return false;
	for (i = 0; i < ARRAY_SIZE(endings); i++)
		if (!strcmp(label->fdt + strlen(prefix), endings[i]))
			return true;
	return false;
}

/* Only a bounded header read before a trial. Linux verifies full digests. */
static bool r13_readable(const struct pxe_label *label)
{
	ALLOC_CACHE_ALIGN_BUFFER(u8, block, 512);
	loff_t size, bytes;

	if (fat_size(label->kernel, &size) || size < 64 ||
	    fat_read_file(label->kernel, block, 0, 64, &bytes) ||
	    bytes != 64 || memcmp(block + 56, "ARM\x64", 4))
		return false;
	if (fat_size(label->fdt, &size) || size < 64 ||
	    fat_read_file(label->fdt, block, 0, 64, &bytes) ||
	    bytes != 64 || fdt_check_header(block) ||
	    fdt_totalsize(block) > size)
		return false;
	return true;
}

/* Require one complete argument, not a prefix or a second override. */
static bool stock_argument(const char *line, const char *key, const char *value)
{
	const char *p = strstr(line, key);
	size_t len = strlen(value);

	if (!p || (p != line && p[-1] != ' '))
		return false;
	p += strlen(key);
	return !strncmp(p, value, len) && (!p[len] || p[len] == ' ') &&
	       !strstr(p, key);
}

/* Read the complete fallback DT once. No assumptions about OPP tables. */
static bool recovery_fdt(const char *path)
{
	loff_t size, bytes;
	void *fdt;
	bool valid;

	if (fat_size(path, &size) || size < 64 || size > 256 * 1024)
		return false;
	fdt = malloc_cache_aligned(size);
	if (!fdt)
		return false;
	valid = !fat_read_file(path, fdt, 0, size, &bytes) && bytes == size &&
		!fdt_check_full(fdt, size) &&
		!fdt_node_check_compatible(fdt, 0, "rockchip,rk3576") &&
		(!fdt_node_check_compatible(fdt, 0, "friendlyarm,nanopi-r76s") ||
		 !fdt_node_check_compatible(fdt, 0, "friendlyelec,nanopi-r76s"));
	free(fdt);
	return valid;
}

/*
 * The first menu can be a legacy rescue card with an external root.
 * A subsequent automatic recovery, however, must use its own root.
 */
static bool recovery_stock(struct blk_desc *desc, struct disk_partition *boot,
			   struct pxe_label *stock, bool modern)
{
	struct disk_partition root;
	char id[sizeof("PARTUUID=") + UUID_STR_LEN];

	if (!CONFIG_IS_ENABLED(PARTITION_UUIDS) || !r13_paths(stock) ||
	    part_get_info(desc, 2, &root) ||
	    strcmp((char *)root.name, "R76S_ROOT") || root.start != 1081344 ||
	    !root.size || root.start >= desc->lba ||
	    root.size > desc->lba - root.start ||
	    strlen(disk_partition_uuid(boot)) != UUID_STR_LEN ||
	    strlen(disk_partition_uuid(&root)) != UUID_STR_LEN ||
	    !strcmp(disk_partition_uuid(boot), disk_partition_uuid(&root)))
		return false;
	if (desc->devnum != r76s_first_slot &&
	    (!strcmp(disk_partition_uuid(boot), r76s_first_boot) ||
	     !strcmp(disk_partition_uuid(boot), r76s_first_root) ||
	     !strcmp(disk_partition_uuid(&root), r76s_first_boot) ||
	     !strcmp(disk_partition_uuid(&root), r76s_first_root))) {
		printf("R76S: duplicate PARTUUID across slots\n");
		return false;
	}
	snprintf(id, sizeof(id), "PARTUUID=%s", disk_partition_uuid(&root));
	if (!stock_argument(stock->append, "root=", id) ||
	    (modern && !stock_argument(stock->append,
				      "pcie_dw_rockchip.r76s_msi64=", "0")))
		return false;
	return r13_readable(stock) && recovery_fdt(stock->fdt);
}

/*
 * False bypasses PXE's unattempted-label loop entirely. A non-NULL stock
 * pointer still permits that one recovery entry. An unrecognized volume
 * continues to use its original menu without consuming a request.
 */
bool r76s_once_prepare(struct pxe_context *ctx, struct pxe_menu *cfg)
{
	ALLOC_CACHE_ALIGN_BUFFER(u8, data, 512);
	struct bootflow *flow = ctx->r76s_bflow;
	struct disk_partition part;
	struct pxe_label *label, *trial;
	struct blk_desc *desc;
	const char *profile;
	bool tagged = false, legacy = false, released, normal, show_menu = true;
	bool recovery = r76s_menu_seen;
	lbaint_t sector;
	u32 size;
	int count = 0, i, ret;

	if (!flow || !flow->blk)
		return true;

	desc = dev_get_uclass_plat(flow->blk);
	if (!desc || !r76s_media_ok(desc))
		return true;

	list_for_each_entry(label, &cfg->labels, list) {
		if (r13_title(label))
			tagged = true;
		if (label->append && strstr(label->append, "r76s.profile=") &&
		    label->fdt && strstr(label->fdt, "/rk3576-nanopi-r76s"))
			legacy = true;
		count++;
	}
	if (!count)
		return true;
	if (flow->part != 1 || !flow->fname ||
	    (strcmp(flow->fname, EXTLINUX_FNAME) &&
	     strcmp(flow->fname, "/" EXTLINUX_FNAME)) ||
	    desc->blksz != 512 || desc->part_type != PART_TYPE_EFI ||
	    part_get_info(desc, flow->part, &part) ||
	    strcmp((char *)part.name, "R76S_BOOT") ||
	    part.start != 32768 || part.size != 1048576 ||
	    part.start + part.size > desc->lba || fat_set_blk_dev(desc, &part)) {
		if (!tagged && !legacy)
			return true;
		if (recovery) {
			printf("R76S: stock volume unavailable, pending requests preserved\n");
			return false;
		}
		remember_menu(desc);
		return true;
	}
	ret = r76s_fat_release();
	released = !ret;
	if (!tagged && !released && !legacy)
		goto done;

	if (!recovery) {
		remember_menu(desc);
		if ((!tagged && !released) || ctx->use_fallback)
			goto done;
	}
	if (env_get("pxe_label_override"))
		env_set("pxe_label_override", NULL);
	ctx->r76s_stock = find_label(cfg, "stock");
	if (recovery) {
		printf("R76S: prior menu failed, stock only, pending requests preserved\n");
		show_menu = false;
		ctx->r76s_trial = NULL;
		if (ret == -ENODEV ||
		    !recovery_stock(desc, &part, ctx->r76s_stock, tagged || released)) {
			printf("R76S: invalid recovery stock, skipping this menu\n");
			ctx->r76s_stock = NULL;
		}
		goto done;
	}
	if (!r13_paths(ctx->r76s_stock)) {
		printf("R76S once: invalid stock entry, refusing automatic fallback\n");
		ctx->r76s_stock = NULL;
		show_menu = false;
		goto done;
	}
	normal = cfg->default_label && !strcmp(cfg->default_label, "stock") &&
		 flow->size >= sizeof("DEFAULT stock\n") - 1 &&
		 !memcmp(flow->buf, "DEFAULT stock\n", sizeof("DEFAULT stock\n") - 1);
	if (!normal) {
		printf("R76S once: invalid default, trying stock only\n");
		show_menu = false;
		goto done;
	}
	if (!released || !tagged || count != ARRAY_SIZE(profiles))
		goto done;
	ret = r76s_fat_marker(&sector, &size);
	if (ret == -ENOENT)
		goto done;
	if (ret || size > 32 || blk_dread(desc, sector, 1, data) != 1) {
		printf("R76S once: marker unavailable, keeping stock\n");
		goto done;
	}
	if (size >= 9 && !memcmp(data, "R76S-OLD ", 9))
		goto done;

	profile = request_name(data, size);
	trial = profile ? find_label(cfg, profile) : NULL;
	if (!trial) {
		printf("R76S once: rejected request, keeping stock\n");
		goto done;
	}
	for (i = 0; i < ARRAY_SIZE(profiles); i++) {
		label = find_label(cfg, profiles[i]);
		if (!r13_paths(label) || !r13_title(label)) {
			printf("R76S once: incomplete menu, keeping stock\n");
			goto done;
		}
	}
	if (!r13_readable(ctx->r76s_stock)) {
		printf("R76S once: unreadable stock pair, refusing automatic fallback\n");
		ctx->r76s_stock = NULL;
		show_menu = false;
		goto done;
	}
	if (trial != ctx->r76s_stock && !r13_readable(trial)) {
		printf("R76S once: unreadable request, keeping stock\n");
		goto done;
	}
	if (consume(desc, sector, data, size) ||
	    env_set("pxe_label_override", profile)) {
		printf("R76S once: consumption failed, keeping stock\n");
		goto done;
	}
	ctx->r76s_trial = trial;
	printf("R76S once: consumed %s, verified mmc%d readback\n",
	       profile, desc->devnum);
done:
	fat_close();
	return show_menu;
}

/*
 * Do this after all files have loaded, immediately before booti. No U-Boot
 * watchdog probe, autostart, cycling or stop-on-handoff on normal boots.
 * RK3576 clk_get_rate(TCLK_WDT0) exists but clk_ops has no enable method.
 * Linux clk-rk3576.c assigns the two gates below, with hiword update.
 */
int r76s_once_arm(const struct pxe_label *label, const char *fdt)
{
	const char *args = env_get("bootargs");
	char expected[CONFIG_SYS_CBSIZE];
	const u32 mask = BIT(7) | BIT(8);
	struct r76s_timer timer;
	u32 cr, count, later, params, saved_gates, saved_top;

	if (!args || !fdt || strcmp(fdt, env_get("fdt_addr_r") ?: "") ||
	    snprintf(expected, sizeof(expected), "%s r76s.trial=%s",
		     label->append, label->name) >= sizeof(expected) ||
	    strcmp(args, expected) || r76s_timer_lookup(&timer))
		return -EINVAL;

	if (r76s_read(timer.bus) & BIT(1)) /* PCLK_BUS_ROOT is critical */
		return -EIO;
	saved_gates = r76s_read(timer.gate) & mask;
	r76s_write(mask << 16, timer.gate);
	if (r76s_read(timer.gate) & mask)
		goto restore_gates;
	udelay(2);

	params = r76s_read(timer.base + 0xf4 / 4);
	if (params == ~0U || !(params & BIT(6))) /* use fixed TOPs */
		goto restore_gates;
	cr = r76s_read(timer.base);
	if (cr & BIT(0)) /* do not commandeer an already-running WDT */
		goto restore_gates;

	/* 80 s at 24 MHz rounds up to TOP=15, 2^31 ticks, 89.478 s. */
	saved_top = r76s_read(timer.base + 1);
	r76s_write(0xff, timer.base + 1);
	if ((r76s_read(timer.base + 1) & 0xf) != 0xf) {
		r76s_write(saved_top, timer.base + 1);
		goto restore_gates;
	}
	/* After enabling, never stop or gate a live timer, even on failure. */
	r76s_write((cr & ~BIT(1)) | BIT(0), timer.base);
	r76s_write(0x76, timer.base + 3);
	udelay(4);
	count = r76s_read(timer.base + 2);
	udelay(100);
	later = r76s_read(timer.base + 2);
	if ((r76s_read(timer.base) & 3) != 1 ||
	    count > 0x80000000 || later < 80U * 24000000U || later >= count)
		return -EIO;

	printf("R76S once: WDT0 reset mode 24 MHz TOP=15, CCVR %u -> %u\n",
	       count, later);
	return 0;

restore_gates:
	r76s_write((mask << 16) | saved_gates, timer.gate);
	return -EIO;
}
