// SPDX-License-Identifier: GPL-2.0+
/* Read-only Linux boot using the boot package's control DT. */
#include <common.h>
#include <asm/io.h>
#include <command.h>
#include <fs.h>
#include <linux/libfdt.h>
#include <mmc.h>
#include <private_uboot.h>
#include <sunxi_board.h>
#include <sunxi_sd_boot.h>

#if !defined(CONFIG_OF_BOARD) || !defined(CONFIG_SUNXI_SDMMC) || \
	!defined(CONFIG_SUNXI_FLASH) || defined(CONFIG_SUNXI_RECOVERY_BOOT0_COPY0) || \
	!defined(CONFIG_CMD_FAT) || !defined(CONFIG_CMD_BOOTI) || \
	defined(CONFIG_DM_MMC) || defined(CONFIG_SUNXI_BURN) || \
	defined(CONFIG_SUNXI_DUAL_STORAGE) || defined(CONFIG_DISTRO_DEFAULTS)
#error "Read-only SD boot needs OF_BOARD, legacy SDMMC, FAT and booti without provisioning or alternate boot targets"
#endif

DECLARE_GLOBAL_DATA_PTR;

#define DRAM_WORDS	32
#define DEBUG_WORDS	16
#define ARGS_SIZE	4096
/* bootm_find_images() expands the incoming DT before applying fixups. */
#define FDT_PAD		0x21000

struct boot_file {
	char name[32];
	u32 addr;
};

/* Copy values rather than retaining offsets into a mutable working_fdt.
 * Permission is granted last, after relocation and all policy checks. */
static struct {
	bool ready;
	u32 controller;
	char label[48];
	char device[12];
	struct boot_file kernel, dtb, args;
	u32 match[DRAM_WORDS * 3];
	int cells;
	char disable[8][64];
	int nodes;
	u32 debug_addr, debug_magic;
} sd;

bool sunxi_sd_boot_mmc_allowed(int card)
{
	return (gd->flags & GD_FLG_RELOC) && sd.ready && card == sd.controller &&
		get_boot_work_mode() == WORK_MODE_BOOT &&
		get_boot_storage_type() == STORAGE_SD;
}

bool sunxi_sd_boot_cmd_allowed(int card, unsigned int cmd, unsigned int flags)
{
	if (!sunxi_sd_boot_mmc_allowed(card) || (flags & MMC_DATA_WRITE))
		return false;
	switch (cmd) {
	case MMC_CMD_WRITE_SINGLE_BLOCK:
	case MMC_CMD_WRITE_MULTIPLE_BLOCK:
	case MMC_CMD_SET_WRITE_PROT:
	case MMC_CMD_CLR_WRITE_PROT:
	case SD_CMD_ERASE_WR_BLK_START:
	case SD_CMD_ERASE_WR_BLK_END:
	case MMC_CMD_ERASE_GROUP_START:
	case MMC_CMD_ERASE_GROUP_END:
	case MMC_CMD_ERASE:
		return false;
	}
	return true;
}

static int read_cell(const void *fdt, int node, const char *key, u32 *out)
{
	int len;
	const fdt32_t *cell = fdt_getprop(fdt, node, key, &len);

	if (!cell || len != sizeof(*cell))
		return -EINVAL;
	*out = fdt32_to_cpu(*cell);
	return 0;
}

static int read_string(const void *fdt, int node, const char *key,
		       char *dst, size_t size)
{
	int len;
	const char *s = fdt_getprop(fdt, node, key, &len);

	if (!s || len < 2 || len > size || strnlen(s, len) != len - 1)
		return -EINVAL;
	memcpy(dst, s, len);
	return 0;
}

static int read_file(const void *fdt, int node, const char *key,
		     const char *load, struct boot_file *file)
{
	if (read_string(fdt, node, key, file->name, sizeof(file->name)) ||
	    strchr(file->name, '/') || strchr(file->name, '\\') ||
	    read_cell(fdt, node, load, &file->addr) || (file->addr & 0xfff))
		return -EINVAL;
	return 0;
}

static int read_dram_policy(const void *fdt, int node)
{
	const fdt32_t *prop;
	int i, len;

	prop = fdt_getprop(fdt, node, "dram-match", &len);
	if (!prop || !len || len > sizeof(sd.match) || len % (3 * sizeof(*prop)))
		return -EINVAL;
	sd.cells = len / sizeof(*prop);
	for (i = 0; i < sd.cells; i++)
		sd.match[i] = fdt32_to_cpu(prop[i]);
	for (i = 0; i < sd.cells; i += 3) {
		if (sd.match[i] >= DRAM_WORDS || !sd.match[i + 1] ||
		    (sd.match[i + 2] & ~sd.match[i + 1]))
			return -EINVAL;
	}

	sd.nodes = fdt_stringlist_count(fdt, node, "dram-disable");
	if (sd.nodes <= 0 || sd.nodes > ARRAY_SIZE(sd.disable))
		return -EINVAL;
	for (i = 0; i < sd.nodes; i++) {
		const char *path = fdt_stringlist_get(fdt, node, "dram-disable",
						      i, &len);
		if (!path || len < 2 || len >= sizeof(sd.disable[i]) || *path != '/')
			return -EINVAL;
		memcpy(sd.disable[i], path, len + 1);
	}

	sd.debug_addr = 0;
	prop = fdt_getprop(fdt, node, "boot0-debug", &len);
	if (prop) {
		if (len != 2 * sizeof(*prop))
			return -EINVAL;
		sd.debug_addr = fdt32_to_cpu(prop[0]);
		sd.debug_magic = fdt32_to_cpu(prop[1]);
		if ((sd.debug_addr & 3) || !sd.debug_magic ||
		    sd.debug_addr < SUNXI_SYS_SRAM_BASE ||
		    sd.debug_addr - SUNXI_SYS_SRAM_BASE >
			SUNXI_SYS_SRAM_SIZE - DEBUG_WORDS * sizeof(u32))
			return -EINVAL;
	}
	return 0;
}

int sunxi_sd_boot_init(void)
{
	const void *fdt = gd->fdt_blob;
	u32 part, env;
	int config, node, len;

	sd.ready = false;
	if (!(gd->flags & GD_FLG_RELOC) || get_boot_work_mode() != WORK_MODE_BOOT ||
	    get_boot_storage_type() != STORAGE_SD || !fdt || fdt_check_header(fdt))
		goto fail;
	config = fdt_path_offset(fdt, "/config");
	if (config < 0 || read_cell(fdt, config, "load-environment", &env) || env)
		goto fail;
	node = fdt_subnode_offset(fdt, config, "sd-boot");
	if (node < 0 || !fdt_getprop(fdt, node, "read-only", &len) || len ||
	    read_cell(fdt, node, "controller", &sd.controller) ||
	    sd.controller != SUNXI_SD_CONTROLLER ||
	    read_cell(fdt, node, "partition", &part) || !part || part > 255 ||
	    read_string(fdt, node, "label", sd.label, sizeof(sd.label)) ||
	    read_file(fdt, node, "kernel-file", "kernel-load", &sd.kernel) ||
	    read_file(fdt, node, "fdt-file", "fdt-load", &sd.dtb) ||
	    read_file(fdt, node, "bootargs-file", "bootargs-load", &sd.args) ||
	    read_dram_policy(fdt, node))
		goto fail;

	/* Keep all three load windows below the original U-Boot image. */
	if (sd.kernel.addr < CONFIG_SYS_SDRAM_BASE ||
	    sd.dtb.addr <= sd.kernel.addr || sd.args.addr <= sd.dtb.addr ||
	    sd.args.addr - sd.dtb.addr <= FDT_PAD ||
	    sd.args.addr > CONFIG_SYS_TEXT_BASE - ARGS_SIZE ||
	    (u64)sd.args.addr + ARGS_SIZE > (u64)CONFIG_SYS_SDRAM_BASE + gd->ram_size)
		goto fail;
	snprintf(sd.device, sizeof(sd.device), "%x:%x", sd.controller, part);
	sd.ready = true;
	return 0;
fail:
	puts("Read-only SD boot requires a valid policy and SD source\n");
	return -EINVAL;
}

/* Typed arguments keep filenames out of the command interpreter. */
static int load_file(struct boot_file *file, u32 limit)
{
	char addr[12], size[12];
	char *argv[] = { "fatload", "sunxi_flash", sd.device, addr,
			 file->name, size, NULL };
	loff_t len;

	if (fs_set_blk_dev(argv[1], sd.device, FS_TYPE_FAT) ||
	    fs_size(file->name, &len) || len <= 0 || len > limit)
		return -EINVAL;
	snprintf(addr, sizeof(addr), "%x", file->addr);
	snprintf(size, sizeof(size), "%x", (u32)len);
	if (do_load(NULL, 0, 6, argv, FS_TYPE_FAT) ||
	    env_get_hex("filesize", 0) != len)
		return -EIO;
	return len;
}

static int load_args(void)
{
	char *line = (char *)(ulong)sd.args.addr;
	const char prefix[] = "bootargs=";
	int len = load_file(&sd.args, ARGS_SIZE - 1);

	if (len <= 0)
		return -EINVAL;
	if (line[len - 1] == '\n') {
		len--;
		if (len && line[len - 1] == '\r')
			len--;
	}
	if (len < sizeof(prefix) || memcmp(line, prefix, sizeof(prefix) - 1) ||
	    memchr(line, 0, len) || memchr(line, '\n', len) || memchr(line, '\r', len))
		return -EINVAL;
	line[len] = 0;
	return env_set("bootargs", line + sizeof(prefix) - 1);
}

void sunxi_sd_boot_linux(void)
{
	void *fdt = (void *)(ulong)sd.dtb.addr;
	char kernel[12], dtb[12];
	char *argv[] = { "booti", kernel, "-", dtb, NULL };
	int len;

	if (!sunxi_sd_boot_mmc_allowed(sd.controller))
		return;
	printf("dArsOS %s SD\n", sd.label);
	if (load_file(&sd.kernel, sd.dtb.addr - sd.kernel.addr) <= 0)
		goto fail;
	len = load_file(&sd.dtb, sd.args.addr - sd.dtb.addr - FDT_PAD);
	if (len < (int)sizeof(struct fdt_header) || fdt_check_header(fdt) ||
	    fdt_totalsize(fdt) > len || load_args() ||
	    env_set_hex("booti_fdt_addr", sd.dtb.addr))
		goto fail;

	snprintf(kernel, sizeof(kernel), "%x", sd.kernel.addr);
	snprintf(dtb, sizeof(dtb), "%x", sd.dtb.addr);
	env_set("ramdisk_size", NULL);
	do_booti(NULL, 0, 4, argv);
fail:
	puts("Read-only SD boot failed\n");
}

int sunxi_sd_boot_handoff(void *fdt)
{
	const u32 *p = uboot_spare_head.boot_data.dram_para;
	int i, err, node;
	char name[16];

	if (!sd.ready || (ulong)fdt != sd.dtb.addr || fdt == gd->fdt_blob)
		return -FDT_ERR_BADSTATE;
	node = fdt_path_offset(fdt, "/dram");
	if (node < 0)
		return node;
	for (i = 0; i < DRAM_WORDS; i++) {
		snprintf(name, sizeof(name), "dram_para[%02d]", i);
		err = fdt_setprop_u32(fdt, node, name, p[i]);
		if (err)
			return err;
	}
	if (sd.debug_addr && readl(sd.debug_addr) == sd.debug_magic) {
		fdt32_t diag[DEBUG_WORDS];

		for (i = 0; i < ARRAY_SIZE(diag); i++)
			diag[i] = cpu_to_fdt32(readl(sd.debug_addr + 4 * i));
		err = fdt_setprop(fdt, node, "darsos,boot0-debug", diag, sizeof(diag));
		if (err)
			printf("Boot0 diagnostics unavailable (%d)\n", err);
	}

	for (i = 0; i < sd.cells; i += 3)
		if ((p[sd.match[i]] & sd.match[i + 1]) != sd.match[i + 2])
			break;
	if (i == sd.cells)
		return 0;

	/* A mismatched training record must keep the boot clock. */
	for (i = 0; i < sd.nodes; i++) {
		node = fdt_path_offset(fdt, sd.disable[i]);
		if (node < 0)
			return node;
		err = fdt_setprop_string(fdt, node, "status", "disabled");
		if (err)
			return err;
	}
	return 0;
}
