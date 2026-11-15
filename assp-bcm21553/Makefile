# Native BCM21553 boot stub.
#
#   make              -> boot_stub.elf, boot_stub.bin
#   make clean
#
# Cross-compile for ARM1136 (ARMv6). Point CROSS_COMPILE at your bare-metal
# or Linux ARM toolchain, e.g.:
#   make CROSS_COMPILE=arm-none-eabi-
#   make CROSS_COMPILE=arm-linux-gnueabi-

CROSS_COMPILE ?= arm-none-eabi-

CC      = $(CROSS_COMPILE)gcc
OBJCOPY = $(CROSS_COMPILE)objcopy

VPATH   = src:../variant-totoro

CFLAGS  = -mcpu=arm1136j-s -marm -O2 -ffreestanding -fno-builtin \
          -Wall -Wextra -Werror -Iinclude

# Link through gcc so libgcc supplies __aeabi_uidiv for runtime division.
LDFLAGS = -mcpu=arm1136j-s -marm -nostdlib -T src/link.ld \
          -Wl,--no-warn-rwx-segments
LDLIBS  = -lgcc

OBJS    = startup.o vectors.o bcm21553.o mmu.o sd.o boot_stub.o totoro.o

all: boot_stub.elf boot_stub.bin

$(OBJS): include/bcm21553.h Makefile

boot_stub.elf: $(OBJS) src/link.ld
	$(CC) $(LDFLAGS) -o $@ $(OBJS) $(LDLIBS)

boot_stub.bin: boot_stub.elf
	$(OBJCOPY) -O binary $< $@

%.o: %.S
	$(CC) $(CFLAGS) -c -o $@ $<

%.o: %.c
	$(CC) $(CFLAGS) -c -o $@ $<

clean:
	rm -f *.o *.elf *.bin

.PHONY: all clean
