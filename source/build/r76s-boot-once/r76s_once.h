/* SPDX-License-Identifier: GPL-2.0+ */
#ifndef __R76S_ONCE_H
#define __R76S_ONCE_H

#include <blk.h>

struct pxe_context;
struct pxe_label;
struct pxe_menu;
struct mmc;

/* Only bootmeth_extlinux provides a non-NULL bflow. */
bool r76s_once_prepare(struct pxe_context *ctx, struct pxe_menu *cfg);
int r76s_once_arm(const struct pxe_label *label, const char *fdt);
int r76s_fat_release(void);
int r76s_fat_marker(lbaint_t *sector, u32 *size);
int r76s_mmc_flush(struct mmc *mmc);

#endif
