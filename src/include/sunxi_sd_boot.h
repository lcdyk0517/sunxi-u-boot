/* SPDX-License-Identifier: GPL-2.0+ */
#ifndef __SUNXI_SD_BOOT_H
#define __SUNXI_SD_BOOT_H

#ifdef CONFIG_SUNXI_READ_ONLY_SD_BOOT
enum sunxi_sd_display_event {
	SD_DISPLAY_START, SD_LCD_RESET, SD_LCD_SLEEP_OUT,
	SD_LCD_BACKLIGHT, SD_CARD_START, SD_CARD_READY, SD_LOGO_READ,
	SD_DISPLAY_EVENTS
};
void sunxi_sd_display_mark(enum sunxi_sd_display_event event);
int sunxi_sd_boot_init(void);
void sunxi_sd_prepare_lcd_reset(void);
bool sunxi_sd_take_lcd_reset(u32 sel, u32 pin, u32 settle, u32 *delay);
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
