# Boot, CWM, and unbrick (GT-S5360)

The Galaxy Y PBL is **not** a locked fastboot device. Custom kernels
are installed as Android `boot.img` through recovery. Confirm this on
the handset before any native payload.

## Stock recovery

1. Charge above 80%.
2. Power off.
3. Hold **Volume Up + Home + Power** until the Samsung logo.
4. Volume keys move, Home selects, Power goes back.
5. `Apply update from sd card` installs a signed or CWM zip.

## CWM (from the XDA totoro index)

Known working recoveries:

- CWM 5.0.2.8 (CM7 / stock)
- CWM 6.0.1.2 (CM9)
- CWM 6.0.5.3 / TWRP 2.8.7.0 (CM11)

Install CWM zip from stock recovery, then use CWM for kernels.

There is no `fastboot oem unlock`. Odin (Windows) talks download mode
(**Volume Down + Home + Power**) and can flash PIT + `boot.bin` /
`factoryfs.rfs`. Keep a stock firmware package and `totoro.pit` on the
PC **and** on the microSD.

## Native payload shape

PBL expects a Linux `zImage` + ramdisk in `boot.img`. Early native
bring-up therefore:

1. Keep a known-good Android `boot.img` as `E:/unbrick/boot.img`.
2. Ship the EKA2 loader as a tiny Linux wrapper **or** as a `zImage`
   that never mounts Android and jumps to `variant-totoro` at a fixed
   address (see `assp-bcm21553/src/boot_stub.c`).
3. Never rewrite the PIT until NAND layout is proven.

## Confirmation checklist

Run `python tools/boot_check.py --mode lab` with the phone on USB.
Without a device the tool records **not attached**; that is expected
on a development PC. On-device, ADB `getprop ro.product.device` must
be `totoro` (or `GT-S5360`).
