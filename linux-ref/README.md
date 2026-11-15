# Linux reference kernel (read-only datasheet)

Do not copy this tree into git. Clone when you need to grep clocks:

```text
git clone --depth 1 -b cm-11.0 ^
  https://github.com/androidarmv6/android_kernel_samsung_bcm21553-common.git kernel
```

Samsung dump name: `GT-S5360_GB_Opensource_Update2.zip` /
`GT-S5360_Kernel.tar.gz` from opensource.samsung.com.

Current checkout: `~/linux-ref-kernel` in the Fedora WSL distro (native
ext4; a clone on `/mnt/c` is slow over 9p). Key files for the native port:
`arch/arm/mach-bcm215xx/`, `arch/arm/plat-bcmap/gpt.c`,
`arch/arm/plat-bcmap/csl/csl_lcdc.c`, `drivers/video/broadcom/dss/bcm215xx/`,
`arch/arm/configs/bcm21553_totoro_*_defconfig`.

Facts already extracted: `docs/hardware/bcm21553-totoro.md` and
`s5360/hw.py`.
