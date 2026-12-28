/* SPDX-License-Identifier: GPL-2.0+ */
/*
 * Included by fs/fat/fat.c in U-Boot proper only. Use the existing FAT
 * resolver. Return a data sector only for a pre-existing, single-cluster
 * short file on this volume. No allocation, deletion or directory updates.
 */
#include <r76s_once.h>

int r76s_fat_release(void)
{
	static const char id[] = "R76S-R13\n";
	ALLOC_CACHE_ALIGN_BUFFER(u8, data, 512);
	boot_sector boot;
	volume_info vol;
	loff_t bytes = 0;
	int bits;

	if (read_bootsectandvi(&boot, &vol, &bits) || bits != 32 ||
	    memcmp(vol.volume_label, "R76S_BOOT  ", 11) ||
	    memcmp(vol.fs_type, "FAT32   ", 8) ||
	    get_unaligned_le16(boot.sector_size) != 512 ||
	    boot.total_sect > cur_part_info.size || !boot.total_sect)
		return -ENODEV;

	if (fat_read_file("/R76S13.ID", data, 0, sizeof(id), &bytes) ||
	    bytes != sizeof(id) - 1 || memcmp(data, id, sizeof(id) - 1))
		return -ENOENT;
	return 0;
}

int r76s_fat_marker(lbaint_t *sector, u32 *size)
{
	fsdata data;
	fat_itr *itr;
	u32 cluster;
	u64 offset;
	int ret;

	itr = malloc_cache_aligned(sizeof(*itr));
	if (!itr)
		return -ENOMEM;
	ret = fat_itr_root(itr, &data);
	if (ret)
		goto out;

	ret = fat_itr_resolve(itr, "/R76STRY.TXT", TYPE_FILE);
	if (ret)
		goto out_data;

	ret = -EINVAL;
	if (memcmp(&itr->dent->nameext, "R76STRY TXT", 11) ||
	    strcasecmp(itr->name, "R76STRY.TXT") ||
	    (itr->dent->attr & ~ATTR_ARCH))
		goto out_data;

	cluster = FAT2CPU16(itr->dent->start) |
		  ((u32)FAT2CPU16(itr->dent->starthi) << 16);
	offset = data.rootdir_sect + (u64)(cluster - 2) * data.clust_size;
	if (CHECK_CLUST(cluster, 32) || cluster == data.root_cluster ||
	    cluster == itr->clust || data.rootdir_sect >= data.total_sect ||
	    offset + data.clust_size > data.total_sect ||
	    cluster / 128 >= data.fatlength ||
	    !IS_LAST_CLUST(get_fatent(&data, cluster) & 0x0fffffff, 32))
		goto out_data;

	*sector = cur_part_info.start + offset;
	*size = FAT2CPU32(itr->dent->size);
	ret = 0;
out_data:
	free(data.fatbuf);
out:
	free(itr);
	return ret;
}
