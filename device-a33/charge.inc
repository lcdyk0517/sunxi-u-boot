// SPDX-License-Identifier: GPL-2.0+
#include <asm/arch/pmic_bus.h>

/* AXP22x status and latched IRQs. Do not acknowledge events owned by Linux. */
static bool charge_entry(u8 power, u8 irq, u8 key)
{
	return (power & BIT(0)) && !(key & 3) &&
	       (((power & BIT(6)) && (irq & BIT(6))) ||
	        ((power & BIT(4)) && (irq & BIT(3))));
}

static int charge_level(u8 gauge)
{
	unsigned int pct = gauge & 127;

	if (!(gauge & BIT(7)) || pct > 100)
		return -1;
	return pct < 5 ? -2 : pct / 20;
}

static void charge_flip(u32 *page)
{
	struct sunxi_de_be_reg *be = (void *)SUNXI_DE_BE0_BASE;
	ulong offset = (ulong)page - CFG_SYS_SDRAM_BASE;

	writel(offset << 3, &be->layer0_addr_low32b);
	writel(offset >> 29, &be->layer0_addr_high4b);
	setbits_le32(&be->reg_ctrl, SUNXI_DE_BE_REG_CTRL_LOAD_REGS);
	mdelay(40);
}

static bool charge_icon(int level, u32 *page)
{
	char command[96], digit[2] = { '0' + level, 0 };
	const char *name = level == -2 ? "lowest" : level == -1 ? "fail" : digit;
	const u8 *bmp = (void *)0x44000000;
	int x, y;

	snprintf(command, sizeof(command),
		 "fatload mmc 0:1 0x44000000 battery_%s.bmp %x", name, 169399);
	if (run_command(command, 0) || env_get_hex("filesize", 0) != 169398 ||
	    memcmp(bmp, "BM", 2) || get_unaligned_le32(bmp + 10) != 54 ||
	    get_unaligned_le32(bmp + 18) != 168 || get_unaligned_le32(bmp + 22) != 336 ||
	    get_unaligned_le16(bmp + 28) != 24 || get_unaligned_le32(bmp + 30))
		return false;
	memset(page, 0, lcd_width * lcd_height * 4);
	for (y = 0; y < 336; y++) {
		const u8 *p = bmp + 54 + (335 - y) * 504;

		for (x = 0; x < 168; x++, p += 3)
			page[((lcd_height - 336) / 2 + y) * lcd_width + (lcd_width - 168) / 2 + x] = p[0] | p[1] << 8 | p[2] << 16;
	}
	flush_cache((ulong)page, lcd_width * lcd_height * 4);
	charge_flip(page);
	return true;
}

static void darsos_charge(const void *dt)
{
	int node = fdt_node_offset_by_compatible(dt, -1, "x-powers,axp223");
	u8 power, irq, key, gauge;
	int i, last = -3, level, absent = 0;
	u32 *next = (void *)0x46200000;

	if (node < 0 || !fdtdec_get_bool(dt, node, "darsos,charge-display") ||
	    pmic_bus_init() || pmic_bus_read(0, &power) ||
	    pmic_bus_read(0x48, &irq) || pmic_bus_read(0x4a, &key) ||
	    !charge_entry(power, irq, key))
		return;
	/* Limit the charge preview to five seconds before continuing boot. */
	for (i = 0; i < 50; i++) {
		if (pmic_bus_read(0, &power) || pmic_bus_read(0x4a, &key) ||
		    (key & 3))
			break;
		if (!(power & (BIT(6) | BIT(4)))) {
			if (++absent >= 3)
				break;
		} else {
			absent = 0;
		}
		if (!(i % 10)) {
			if (pmic_bus_read(0xb9, &gauge))
				break;
			level = charge_level(gauge);
			if (level != last) {
				if (!charge_icon(level, next))
					break;
				next = (ulong)next == 0x46200000 ?
					(void *)0x46400000 : (void *)0x46200000;
				last = level;
			}
		}
		mdelay(100);
	}
	if (last != -3)
		charge_flip((void *)0x46000000);
}
