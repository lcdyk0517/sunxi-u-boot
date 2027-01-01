/* SPDX-License-Identifier: GPL-2.0+ */
#ifndef __SUNXI_SD_BOOT_H
#define __SUNXI_SD_BOOT_H

#ifdef CONFIG_SUNXI_READ_ONLY_SD_BOOT
int sunxi_sd_boot_init(void);
bool sunxi_sd_boot_mmc_allowed(int card);
bool sunxi_sd_boot_cmd_allowed(int card, unsigned int cmd, unsigned int flags);
void sunxi_sd_boot_linux(void);
int sunxi_sd_boot_handoff(void *fdt);
#else
static inline bool sunxi_sd_boot_mmc_allowed(int card)
{
	return true;
}
#endif

#endif
