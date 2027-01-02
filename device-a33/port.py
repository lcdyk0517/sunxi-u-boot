"""Reuse the A31 DSI/DPHY programming from the paired 6.6 checkout."""
from pathlib import Path as P
import sys
s=(P(sys.argv[1])/"drivers/gpu/drm/sun4i/sun6i_mipi_dsi.c").read_text()
p=(P(sys.argv[1])/"drivers/phy/allwinner/phy-sun6i-mipi-dphy.c").read_text()
def between(t,a,b):
 i=t.index(a);return t[i:t.index(b,i)]
hdr=s[:s.index('#include')]+'''
/* Adapted to U-Boot MMIO. DSI register definitions, packets and timing
 * calculations from sun6i_mipi_dsi.c and phy-sun6i-mipi-dphy.c in Linux. */
#include <command.h>
#include <mipi_dsi.h>
#include <asm/unaligned.h>
#include <linux/bitops.h>

#define SUN6I_DSI_TCON_DIV 4
struct sun6i_dsi { bool legacy_burst; void *regs; struct mipi_dsi_device *device; };
struct sun6i_dphy { void *regs; struct { u8 lanes; } config; };
struct drm_display_mode {
 int clock, hdisplay, hsync_start, hsync_end, htotal;
 int vdisplay, vsync_start, vsync_end, vtotal;
};
#define regmap_write(base, reg, val) writel((val), (base) + (reg))
#define regmap_update_bits(base, reg, mask, val) clrsetbits_le32((base)+(reg), (mask), (val))
#define regmap_write_bits regmap_update_bits
static u16 crc_dsi(u16 crc, const u8 *data, size_t len)
{
 while (len--) {
  int i;
  crc ^= *data++;
  for (i=0;i<8;i++) crc=(crc>>1)^((crc&1)?0x8408:0);
 }
 return crc;
}
'''
d=between(s,'#define SUN6I_DSI_CTL_REG','static int sun6i_dsi_inst_wait_for_completion')+'''
static int sun6i_dsi_inst_wait_for_completion(struct sun6i_dsi *dsi)
{
 int count=500;
 while (readl(dsi->regs + SUN6I_DSI_BASIC_CTL0_REG) & SUN6I_DSI_BASIC_CTL0_INST_ST) {
  if (!--count) return -ETIMEDOUT;
  udelay(10);
 }
 return 0;
}
'''+between(s,'static void sun6i_dsi_inst_setup','static void sun6i_dsi_release_boot_clks' if 'static void sun6i_dsi_release_boot_clks' in s else 'static void sun6i_dsi_encoder_enable')+between(s,'static u32 sun6i_dsi_dcs_build_pkt_hdr','static int sun6i_dsi_dcs_write_long')
d=d.replace('of_property_read_bool(dsi->dev->of_node, "allwinner,dsi-legacy-burst-timing")','dsi->legacy_burst')
d=d.replace('crc_ccitt(', 'crc_dsi(').replace('kmalloc(bytes, GFP_KERNEL)','malloc(bytes)').replace('kfree(buffer)','free(buffer)').replace('static void sun6i_dsi_setup_timings','static int sun6i_dsi_setup_timings').replace('if (WARN_ON(!buffer))\n\t\treturn;', 'if (!buffer)\n\t\treturn -ENOMEM;').replace('free(buffer);','free(buffer);\n\treturn 0;')
p=between(p,'#define SUN6I_DPHY_GCTL_REG','struct sun6i_dphy;')+between(p,'static void sun6i_a31_mipi_dphy_tx_power_on','static void sun50i_a100_mipi_dphy_tx_power_on')+between(p,'static int sun6i_dphy_tx_power_on','static int sun6i_dphy_rx_power_on')
p=p.replace('dphy->variant->tx_power_on(dphy);','sun6i_a31_mipi_dphy_tx_power_on(dphy);')
(P(sys.argv[2]) / 'drivers/video/sunxi/darsos-host.inc').write_text(hdr+d+p)

# The SPL calculates all timings from CONFIG_DRAM_CLK. Reject PLL11
# truncation and N-field wrap before building a mismatched image.
dram = P(sys.argv[2]) / "arch/arm/mach-sunxi/dram_sun8i_a33.c"
src = dram.read_text()
anchor = "#define DRAM_CLK_DIV 4\n"
if src.count(anchor) != 1:
    raise ValueError("Review A33 DRAM divider before applying PLL11 guard")
guard = r"""
#define A33_PLL11_MHZ (CONFIG_DRAM_CLK * DRAM_CLK_MUL)
#define A33_PLL11_N (A33_PLL11_MHZ / 24)
#if A33_PLL11_MHZ % 24 || !A33_PLL11_N || \
    CCM_PLL11_CTRL_N(A33_PLL11_N) != ((A33_PLL11_N - 1) << 8)
#error "A33 DRAM clock cannot be encoded exactly by PLL11"
#endif
"""
if guard not in src:
    dram.write_text(src.replace(anchor, anchor + guard))
