#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Keep the DE1 boot path independent of the DE2/DE3 vendor builds.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$(realpath "${1:?Pass the 6.6.98 kernel source directory}")
mkdir -p "${2:?Pass an empty build directory}"
cd "$2"
export TMPDIR=$PWD/tmp
mkdir -p "$TMPDIR"
export ARCH=arm CROSS_COMPILE="${CROSS_COMPILE:-arm-linux-gnueabihf-}"
archive=u-boot-2024.01.tar.gz
if [[ ! -e $archive ]]; then
    curl --retry 3 -fLsS https://codeload.github.com/u-boot/u-boot/tar.gz/refs/tags/v2024.01 -o "$archive"
fi
echo "a03c3c2ba9d2bea5176c6406f1f3429a79e1147be242f5a07dbd9e89b3cc83c4  $archive" | sha256sum -c -
tree=${3:-sun8i-a33-square720}
[[ $tree =~ ^sun8i-a33-[a-z0-9-]+$ && -f "$here/$tree.dts" ]]
mkdir src
tar -xf "$archive" -C src --strip-components=1
install -m644 "$here/darsos_a33_defconfig" src/configs/
sed -i "s/^CONFIG_DEFAULT_DEVICE_TREE=.*/CONFIG_DEFAULT_DEVICE_TREE=\"$tree\"/" src/configs/darsos_a33_defconfig
install -m644 "$here/$tree.dts" "$here/"*.dtsi src/arch/arm/dts/
for panel in "$kernel"/arch/arm/boot/dts/allwinner/a33-*-dsi.dtsi; do
    if [[ -f $panel ]]; then install -m644 "$panel" src/arch/arm/dts/; fi
done
install -m644 "$here/sd-display.inc" src/drivers/video/sunxi/
install -m644 "$here/charge.inc" src/drivers/video/sunxi/
python3 "$here/port.py" "$kernel" "$PWD/src"
gcc -E -P -nostdinc -undef -x assembler-with-cpp -D__DTS__ -Isrc/include -Isrc/arch/arm/dts \
    "src/arch/arm/dts/$tree.dts" | dtc -q -I dts -O dtb -o control.dtb
python3 "$here/ddr.py" "$PWD/src" "$PWD/control.dtb"
echo '#include "sd-display.inc"' >>src/drivers/video/sunxi/sunxi_display.c
sed -i '/^#ifdef CONFIG_MACH_SUN6I$/{N;s/^#ifdef CONFIG_MACH_SUN6I\nvoid clock_set_mipi_pll/#if defined(CONFIG_MACH_SUN6I) || defined(CONFIG_MACH_SUN8I_A33)\nvoid clock_set_mipi_pll/;}' src/arch/arm/mach-sunxi/clock_sun6i.c
sed -i '/^int sunxi_simplefb_setup(void \*blob)$/i static bool darsos_handoff(void *blob);' "src/drivers/video/sunxi/sunxi_display.c"
sed -i '/^int sunxi_simplefb_setup(void \*blob)$/,/^}/ { /const char \*pipeline = NULL;/a\
\n\tif (darsos_handoff(blob))\n\t\treturn 0;
}' "src/drivers/video/sunxi/sunxi_display.c"
make -s -C src O="$PWD/out" darsos_a33_defconfig
make -s -C src O="$PWD/out" -j"${JOBS:-8}"
grep -Fxq '# CONFIG_MMC_WRITE is not set' out/.config
grep -Fxq '# CONFIG_SPL_MMC_WRITE is not set' out/.config
test -s out/u-boot-sunxi-with-spl.bin
# Keep the boot payload inside the space reserved by the A33 SD layout.
test "$(stat -c %s out/u-boot-sunxi-with-spl.bin)" -le 458752
