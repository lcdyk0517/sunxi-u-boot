// SPDX-License-Identifier: GPL-2.0+
/* A33 DE1 and DSI display handoff. Panel timings and DCS pairs come from DT. */
#include "darsos-host.inc"

/*
 * Advertise the existing scanout only when we own it and it completes
 * another frame. Missing properties leave Linux on its normal cold path.
 */
static bool darsos_logo_active;

static bool darsos_handoff(void *blob)
{
	const char *prop = "darsos,boot-display-active";
	const fdt32_t *pipeline;
	u32 handles[8];
	void *irq = (void *)(SUNXI_LCD0_BASE + 4);
	int chosen, size, n, i, node;

	if (!darsos_logo_active)
		return false;
	chosen = fdt_path_offset(blob, "/chosen");
	if (chosen < 0)
		return false;
	pipeline = fdt_getprop(blob, chosen, "darsos,display-pipeline", &size);
	if (!pipeline || size <= 0 || size % sizeof(*pipeline) ||
	    size > sizeof(handles))
		return false;
	n = size / sizeof(*pipeline);
	for (i = 0; i < n; i++) {
		handles[i] = fdt32_to_cpu(pipeline[i]);
		node = fdt_node_offset_by_phandle(blob, handles[i]);
		if (node < 0 || fdt_getprop(blob, node, prop, NULL))
			return false;
	}

	writel(0, irq);
	for (i = 0; i < 50 && !(readl(irq) & BIT(11)); i++)
		mdelay(1);
	if (!(readl(irq) & BIT(11)))
		return false;
	for (i = 0; i < n; i++) {
		node = fdt_node_offset_by_phandle(blob, handles[i]);
		if (node < 0 || fdt_setprop_empty(blob, node, prop))
			goto undo;
	}
	return true;

undo:
	while (--i >= 0) {
		node = fdt_node_offset_by_phandle(blob, handles[i]);
		fdt_delprop(blob, node, prop);
	}
	return false;
}

static int darsos_short(struct sun6i_dsi *host, const u8 *data, int n)
{
	struct mipi_dsi_msg msg = {
		.type = n == 2 ? MIPI_DSI_DCS_SHORT_WRITE_PARAM : MIPI_DSI_DCS_SHORT_WRITE,
		.tx_buf = data,
		.tx_len = n,
	};

	regmap_write(host->regs, SUN6I_DSI_CMD_CTL_REG,
		     SUN6I_DSI_CMD_CTL_RX_OVERFLOW | SUN6I_DSI_CMD_CTL_RX_FLAG |
		     SUN6I_DSI_CMD_CTL_TX_FLAG);
	sun6i_dsi_dcs_write_short(host, &msg);
	return sun6i_dsi_inst_wait_for_completion(host);
}

static void darsos_reset(unsigned int bank, unsigned int pin, bool high)
{
	void *data = (void *)(0x01c20800 + bank * 0x24 + 0x10);

	clrsetbits_le32(data, BIT(pin), high ? BIT(pin) : 0);
}

static unsigned int lcd_width, lcd_height;

static int darsos_draw_logo(u32 *fb)
{
	u8 *bmp = (u8 *)0x44000000;
	int x, y;

	if (env_get_hex("filesize", 0) != 54 + lcd_width * lcd_height * 3 || memcmp(bmp, "BM", 2) ||
	    get_unaligned_le32(bmp + 10) != 54 || get_unaligned_le32(bmp + 18) != lcd_width ||
	    get_unaligned_le32(bmp + 22) != lcd_height || get_unaligned_le16(bmp + 28) != 24 ||
	    get_unaligned_le32(bmp + 30))
		return CMD_RET_FAILURE;
	for (y = 0; y < lcd_height; y++) {
		u8 *p = bmp + 54 + (lcd_height - 1 - y) * lcd_width * 3;
		for (x = 0; x < lcd_width; x++, p += 3)
			fb[y * lcd_width + x] = p[0] | p[1] << 8 | p[2] << 16;
	}
	flush_cache((ulong)fb, lcd_width * lcd_height * 4);
	return 0;
}

/* Load a complete second page into the display engine shadow registers.
 * Do not reprogram the DSI controller or write to the visible logo. */
static int darsos_kernel_logo(struct cmd_tbl *cmdtp, int flag, int argc,
			      char *const argv[])
{
	struct sunxi_de_be_reg *be = (void *)SUNXI_DE_BE0_BASE;
	u32 *page = (void *)0x46200000;
	ulong offset = (ulong)page - CFG_SYS_SDRAM_BASE;

	if (!darsos_logo_active || darsos_draw_logo(page))
		return CMD_RET_FAILURE;
	writel(offset << 3, &be->layer0_addr_low32b);
	writel(offset >> 29, &be->layer0_addr_high4b);
	setbits_le32(&be->reg_ctrl, SUNXI_DE_BE_REG_CTRL_LOAD_REGS);
	return CMD_RET_SUCCESS;
}
U_BOOT_CMD(darsos_kernel, 1, 0, darsos_kernel_logo, "queue kernel logo", "");

#include "charge.inc"

static int do_darsos_dsi(struct cmd_tbl *cmdtp, int flag, int argc, char *const argv[])
{
	const void *dt = gd->fdt_blob;
	int node = fdt_node_offset_by_compatible(dt, -1, "darsos,square720-dsi");
	struct mipi_dsi_device device = {
		.format = MIPI_DSI_FMT_RGB888,
		.mode_flags = MIPI_DSI_MODE_VIDEO | MIPI_DSI_MODE_VIDEO_BURST,
	};
	struct sun6i_dsi port = { .device = &device, .regs = (void *)0x01ca0000 };
	struct sun6i_dphy phy = { .regs = (void *)0x01ca1000 };
	struct drm_display_mode m = {};
	struct ctfb_res_modes mode = {};
	const fdt32_t *rst;
	const u8 *pairs, on = 0x29, wake = 0x11;
	u32 *fb = (u32 *)0x46000000;
	void *ccu = (void *)SUNXI_CCM_BASE;
	void *tc = (void *)SUNXI_LCD0_BASE;
	u32 bank, pin, gap, wait;
	int timing, n, len, i;

	if (node < 0)
		node = fdt_node_offset_by_compatible(dt, -1, "darsos,a33-dcs-panel");
	if (node < 0 || !fdtdec_get_bool(dt, node, "u-boot,early-lcd"))
		return CMD_RET_FAILURE;
	pairs = fdt_getprop(dt, node, "darsos,dcs-pairs", &n);
	rst = fdt_getprop(dt, node, "reset-gpios", &len);
	timing = fdt_subnode_offset(dt, node, "panel-timing");
	if (!pairs || n <= 0 || (n & 1) || !rst || len != 16 || timing < 0)
		return CMD_RET_FAILURE;
	bank = fdt32_to_cpu(rst[1]);
	pin = fdt32_to_cpu(rst[2]);
	if (bank > 7 || pin >= 32 || fdt32_to_cpu(rst[3]) != 1)
		return CMD_RET_FAILURE;
	port.legacy_burst = fdtdec_get_bool(dt, fdt_parent_offset(dt, node),
				      "allwinner,dsi-legacy-burst-timing");
	device.lanes = fdtdec_get_int(dt, node, "dsi-lanes", 0);
	phy.config.lanes = device.lanes;
#define VAL(key) fdtdec_get_int(dt, timing, key, 0)
	m.clock = VAL("clock-frequency") / 1000;
	m.hdisplay = mode.xres = VAL("hactive");
	m.vdisplay = mode.yres = VAL("vactive");
	m.hsync_start = m.hdisplay + VAL("hfront-porch");
	m.hsync_end = m.hsync_start + VAL("hsync-len");
	m.htotal = m.hsync_end + VAL("hback-porch");
	m.vsync_start = m.vdisplay + VAL("vfront-porch");
	m.vsync_end = m.vsync_start + VAL("vsync-len");
	m.vtotal = m.vsync_end + VAL("vback-porch");
#undef VAL
	if (device.lanes != 4 || m.hdisplay < 168 || m.vdisplay < 336 ||
	    m.hdisplay > 720 || m.vdisplay > 720 || (m.hdisplay & 3) ||
	    m.htotal <= m.hdisplay || m.vtotal <= m.vdisplay + 11 ||
	    (m.clock != 36000 && m.clock != 30000))
		return CMD_RET_FAILURE;
	lcd_width = m.hdisplay;
	lcd_height = m.vdisplay;
	if (darsos_draw_logo(fb))
		return CMD_RET_FAILURE;

	if (port.legacy_burst) {
		/* RGB888 over four lanes. 270 MHz x 8/12 = 180 MHz,
		 * 297 MHz x 8/11 = 216 MHz. Keep DE at 297 MHz. */
		u32 pll = BIT(31) | (98 << 8);
		u32 div = m.clock == 30000 ? 12 : 11;

		if (m.clock == 36000)
			pll |= BIT(25);
		writel(pll, ccu + 0x010);
		writel(pll | BIT(25), ccu + 0x048);
		udelay(1000);
		if (!(readl(ccu + 0x010) & readl(ccu + 0x048) & BIT(28)))
			return CMD_RET_FAILURE;
		writel(CCM_MIPI_PLL_CTRL_EN | CCM_MIPI_PLL_CTRL_LDO_EN |
		       CCM_MIPI_PLL_CTRL_N(2) | CCM_MIPI_PLL_CTRL_K(4) |
		       CCM_MIPI_PLL_CTRL_M(div), ccu + 0x040);
	} else {
		clock_set_pll3(297000000);
		udelay(1000);
		clock_set_mipi_pll(m.clock * 1000 * 24 / device.lanes);
	}
	udelay(1000);
	if (!(readl(ccu + 0x040) & BIT(28)))
		return CMD_RET_FAILURE;
	sunxi_engines_init();
	setbits_le32(ccu + 0x64, BIT(25) | BIT(26));
	writel(BIT(31) | (4 << 24), ccu + 0x118);
	setbits_le32(ccu + 0x060, BIT(1));
	setbits_le32(ccu + 0x2c0, BIT(1));
	if (port.legacy_burst) {
		writel(BIT(31) | (5 << 24) | 1, ccu + 0x104);
		writel(BIT(31), ccu + 0x180);
		writel(BIT(31) | BIT(15) | (5 << 24), ccu + 0x168);
	} else {
		writel(BIT(31) | BIT(15) | (2 << 8) | 3, ccu + 0x168);
	}
	udelay(100);
	sunxi_composer_mode_set(&mode, (ulong)fb - CFG_SYS_SDRAM_BASE, sunxi_monitor_lcd);

	gap = m.htotal * 24 / (SUN6I_DSI_TCON_DIV * device.lanes) - m.hdisplay - 40;
	wait = (m.vtotal - m.vdisplay - 11) * m.htotal * 149 / (m.clock / 1000) / 8;
	if (port.legacy_burst) {
		gap++;
		wait = 3;
	}
	writel((port.legacy_burst ? 0xf0000000 : BIT(31)) | 4, tc + 0x44);
	writel((m.hdisplay - 1) << 16 | (m.vdisplay - 1), tc + 0x48);
	writel(BIT(24), tc + 0x40);
	writel(BIT(3), tc + 0xf8);
	writel(BIT(28) | BIT(16) | BIT(2) | 1, tc + 0x60);
	writel((gap - 1) << 16 | (m.hdisplay - 1), tc + 0x160);
	writel(m.vdisplay - 1, tc + 0x164);
	writel(wait << 16 | 10, tc + 0x168);
	writel((port.legacy_burst ? m.clock * 15 / 1000 : 3000) << 16 | 3, tc + 0x1f0);
	writel(0xe0000000, tc + 0x8c);

	regmap_write(port.regs, SUN6I_DSI_CTL_REG, SUN6I_DSI_CTL_EN);
	regmap_write(port.regs, SUN6I_DSI_BASIC_CTL0_REG,
		     SUN6I_DSI_BASIC_CTL0_ECC_EN | SUN6I_DSI_BASIC_CTL0_CRC_EN |
		     (fdtdec_get_bool(dt, node, "darsos,hs-eotp") ?
		      SUN6I_DSI_BASIC_CTL0_HS_EOTP_EN : 0));
	regmap_write(port.regs, SUN6I_DSI_TRANS_START_REG, 10);
	regmap_write(port.regs, SUN6I_DSI_TRANS_ZERO_REG, 0);
	sun6i_dsi_inst_init(&port, &device);
	regmap_write(port.regs, SUN6I_DSI_DEBUG_DATA_REG, 0xff);
	regmap_write(port.regs, SUN6I_DSI_BASIC_CTL1_REG,
		     SUN6I_DSI_BASIC_CTL1_VIDEO_ST_DELAY(sun6i_dsi_get_video_start_delay(&port, &m)) |
		     SUN6I_DSI_BASIC_CTL1_VIDEO_FILL | SUN6I_DSI_BASIC_CTL1_VIDEO_PRECISION |
		     SUN6I_DSI_BASIC_CTL1_VIDEO_MODE);
	sun6i_dsi_setup_burst(&port, &m);
	sun6i_dsi_setup_inst_loop(&port, &m);
	sun6i_dsi_setup_format(&port, &m);
	if (sun6i_dsi_setup_timings(&port, &m))
		return CMD_RET_FAILURE;
	sun6i_dphy_tx_power_on(&phy);
	darsos_reset(bank, pin, false);
	sunxi_gpio_set_cfgpin(bank * 32 + pin, SUNXI_GPIO_OUTPUT);
	mdelay(40);
	darsos_reset(bank, pin, true);
	mdelay(5);
	darsos_reset(bank, pin, false);
	mdelay(10);
	darsos_reset(bank, pin, true);
	mdelay(10);
	for (i = 0; i < n; i += 2) {
		udelay(100); /* Leave a full LP gap between panel commands. */
		if (darsos_short(&port, pairs + i, 2)) {
			printf("DCS timeout at %d\n", i / 2);
			return CMD_RET_FAILURE;
		}
	}
	if (darsos_short(&port, &wake, 1))
		return CMD_RET_FAILURE;
	mdelay(120);
	if (darsos_short(&port, &on, 1))
		return CMD_RET_FAILURE;
	mdelay(200);
	sun6i_dsi_start(&port, DSI_START_HSC);
	mdelay(170);
	sunxi_composer_enable();
	setbits_le32(tc + 0x40, BIT(31));
	setbits_le32(tc, BIT(31));
	sun6i_dsi_start(&port, DSI_START_HSD);
	mdelay(100);
	writel((1199 << 16) | 720, SUNXI_PWM_CH0_PERIOD);
	clrsetbits_le32(SUNXI_PWM_CTRL_REG, 0x7f, 0x7f);
	sunxi_gpio_set_cfgpin(SUNXI_PWM_PIN0, SUNXI_PWM_MUX);
	darsos_logo_active = true;
	puts("dArsOS: DSI logo submitted\n");
	darsos_charge(dt);
	return CMD_RET_SUCCESS;
}
U_BOOT_CMD(darsos_dsi, 1, 0, do_darsos_dsi, "display SD boot logo on DSI", "");
