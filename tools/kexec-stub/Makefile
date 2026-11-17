# Freestanding ARM EABI Linux helper; see kexec_stub.c.
CROSS_COMPILE ?= arm-none-eabi-
CC = $(CROSS_COMPILE)gcc

CFLAGS  = -mcpu=arm1136j-s -marm -O2 -ffreestanding -fno-builtin \
          -fno-stack-protector -Wall -Wextra -Werror
LDFLAGS = -nostdlib -static -Wl,-Ttext=0x10000 -Wl,--no-warn-rwx-segments

kexec_stub: kexec_stub.c
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $< -lgcc

clean:
	rm -f kexec_stub

.PHONY: clean
