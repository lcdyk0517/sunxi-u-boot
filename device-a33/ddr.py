# SPDX-License-Identifier: GPL-2.0-only
"""Generate both SPL timing sets and select the matching Linux DTB."""
from pathlib import Path
import subprocess
import sys

src = Path(sys.argv[1])
dtb = sys.argv[2]
mach = src / "arch/arm/mach-sunxi"
config = (src / "configs/darsos_a33_defconfig").read_text().splitlines()


def prop(name):
    return list(map(int, subprocess.check_output(
        ["fdtget", "-t", "u", dtb, "/chosen", "darsos," + name]).split()))


def setting(name):
    return next(s.split("=", 1)[1] for s in config if s.startswith("CONFIG_" + name + "="))


def replace(path, old, new):
    text = path.read_text()
    if text.count(old) != 1:
        raise ValueError(f"Unexpected U-Boot source in {path}: {old}")
    path.write_text(text.replace(old, new))


# SPL runs before U-Boot has a live control tree. Resolve the key pins at build time.
normal, = prop("ddr-normal-mhz")
recovery = int(setting("DRAM_CLK"))
if normal == recovery:
    # Single profile. Keep the standard SPL and board.dtb boot command.
    sys.exit(0)
cells = prop("ddr-recovery-gpios")
pio = int(subprocess.check_output(["fdtget", "-t", "u", dtb, "/soc/pinctrl@1c20800", "phandle"]))
if len(cells) != 12:
    raise ValueError("Expected three recovery GPIOs")
pins = []
for i in range(0, 12, 4):
    handle, bank, pin, polarity = cells[i:i+4]
    if handle != pio or bank > 7 or pin >= 32 or polarity != 1:
        raise ValueError("Recovery keys must use active-low main PIO pins")
    pins.append(32 * bank + pin)
if (recovery, normal) != (552, 600) or len(set(pins)) != 3:
    raise ValueError("Invalid recovery keys or unsupported DRAM timing pair")
boot = setting("BOOTCOMMAND")
if boot.count(" board.dtb") != 1:
    raise ValueError("Expected a single fallback DTB in bootcmd")
boot = boot.replace(" board.dtb", " ram600.dtb")

(mach / "dram_normal.c").write_text(f"""// SPDX-License-Identifier: GPL-2.0-only
#include <common.h>
#undef CONFIG_DRAM_CLK
#define CONFIG_DRAM_CLK {normal}
#define sunxi_dram_init normal_dram_init
#include "dram_sun8i_a33.c"
""")
replace(mach / "Makefile", "+= dram_sun8i_a33.o", "+= dram_sun8i_a33.o dram_normal.o")
board = src / "board/sunxi/board.c"
replace(board, "gd->ram_size = sunxi_dram_init();", """{
		extern unsigned long normal_dram_init(void);
		const unsigned int pins[] = { %d, %d, %d };
		bool recovery = true;
		int j;

		for (j = 0; j < 3; j++) {
			sunxi_gpio_set_cfgpin(pins[j], SUNXI_GPIO_INPUT);
			sunxi_gpio_set_pull(pins[j], SUNXI_GPIO_PULL_UP);
		}
		for (j = 0; j < 5; j++) {
			udelay(2000);
			if (gpio_get_value(pins[0]) || gpio_get_value(pins[1]) ||
			    !gpio_get_value(pins[2])) {
				recovery = false;
				break;
			}
		}
		gd->ram_size = (!power_failed && !recovery) ?
			normal_dram_init() : sunxi_dram_init();
	}""" % tuple(pins))

# PLL11 = 24 MHz * N = twice the trained DDR clock. Never use the wrong DFS table.
replace(board, "setup_environment(gd->fdt_blob);", """setup_environment(gd->fdt_blob);
	{
		u32 pll = readl(SUNXI_CCM_BASE + 0x4c);
		u32 n = ((pll >> 8) & 63) + 1;

		if (!(pll & BIT(31)) || (n != %d && n != %d))
			hang();
		if (n == %d && env_set("bootcmd", %s))
			hang();
	}""" % (recovery // 12, normal // 12, normal // 12, boot))
