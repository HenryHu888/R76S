/* SPDX-License-Identifier: GPL-2.0+ */
/* Test fixture. Never present in the RK3576 build. */
#if !defined(CONFIG_TARGET_QEMU_ARM_64BIT) || defined(CONFIG_ARCH_ROCKCHIP)
#error "Synthetic WDT is restricted to qemu_arm64_defconfig"
#endif

static u32 test_gate, test_bus, test_regs[64];

static bool fault(const char *name)
{
	const char *val = env_get("r76s_fixture");

	return val && !strcmp(val, name);
}

static bool r76s_media_ok(struct blk_desc *desc)
{
	bool sd = desc->devnum == 1;

	return desc->uclass_id == UCLASS_VIRTIO && !desc->hwpart &&
	       !fault("other-media") &&
	       r76s_slot_matches(desc->devnum, sd ^ fault("wrong-card"),
				 fault("wrong-controller") ? 0 :
				 (sd ? 0x2a310000 : 0x2a330000), !sd, sd);
}

static int r76s_flush(struct blk_desc *desc)
{
	return fault("flush") ? -EIO : 0;
}

static int r76s_timer_lookup(struct r76s_timer *timer)
{
	if (fault("clock"))
		return -ENODEV;
	test_gate = BIT(7) | BIT(8) | BIT(3);
	test_bus = fault("parent") ? BIT(1) : 0;
	memset(test_regs, 0, sizeof(test_regs));
	test_regs[0] = fault("running") ? 0x9 : 0x8;
	test_regs[0xf4 / 4] = fault("top") ? 0 : 0x10000ac0;
	timer->base = test_regs;
	timer->gate = &test_gate;
	timer->bus = &test_bus;
	return 0;
}

static u32 r76s_read(u32 *reg)
{
	if (reg == &test_regs[2] && *reg && !fault("frozen"))
		*reg -= 2400;
	return *reg;
}

static void r76s_write(u32 val, u32 *reg)
{
	if (reg == &test_gate) {
		if ((val >> 16) != (BIT(7) | BIT(8)))
			return;
		if (!fault("gate"))
			*reg = (*reg & ~(val >> 16)) | (val & (val >> 16));
		if (*reg == (BIT(3) | BIT(7) | BIT(8)) && (val & BIT(7)))
			printf("R76S-FIXTURE restored gates\n");
		return;
	}
	if (test_gate != BIT(3))
		return;
	if (reg == &test_regs[1])
		val = fault("torr") ? 0 : val & 0xf;
	if (reg == &test_regs[0] && fault("mode"))
		val |= BIT(1);
	if (reg == &test_regs[3] && val == 0x76 &&
	    test_regs[0] == 0x9 && test_regs[1] == 0xf)
		test_regs[2] = fault("short") ? 0x3fffffff : 0x7fffffff;
	*reg = val;
}
