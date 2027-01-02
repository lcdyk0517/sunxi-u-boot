# A33 SD boot

Run from the repository root with a matching sunxi.bsp.6.6 checkout,
an ARMv7 cross compiler, Python 3, dtc and fdtget. Use an empty output
directory outside the source tree. The build verifies the U-Boot 2024.01
archive before applying the A33 changes to a private source tree.

```sh
CROSS_COMPILE=arm-linux-gnueabihf- bash device-a33/build.sh /path/to/linux /path/to/output
```

The output is `out/u-boot-sunxi-with-spl.bin`. The script does not write
to the SD card. A133 and A527 keep their existing vendor build paths.

SPL reads the recovery key pins and normal DDR frequency at build time
from the control DTS under `/chosen`. On the supplied configuration, hold
Up and Start with Down released during reset for the recovery clock.

| DDR clock | Linux DTB | FAT filename |
| --- | --- | --- |
| 600 MHz | sun8i-a33-square720-600.dtb | ram600.dtb |
| 552 MHz | sun8i-a33-square720.dtb | board.dtb |

Keep both files on the boot partition. The control DTS defines the early
panel sequence. The Linux DTS lists the display pipeline phandles under
`/chosen`. Only a successful splash scanout enables the dynamic
`darsos,boot-display-active` flag on those nodes.
