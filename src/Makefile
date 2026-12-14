# Emu68Reboot built with bebbo's m68k-amigaos-gcc 6.5 (the SAS/C build is SMakeFile).
#   make        ../build/Emu68Reboot
#   make clean
#
# -fno-peephole2: gcc 6.5.0b merges two clears of adjacent fields of different sizes into one clr.l.
# The byte swap is gcc's __builtin_bswap32 (LE32.h): LE32.a is for SAS/C only.
# -Wno-int-conversion: the code keeps its SAS/C idiom and gives pointers to Printf(), whose arguments gcc's
# inline builds as an array of ULONGs.

AMIGA_CC ?= $(HOME)/amiga-gcc/bin/m68k-amigaos-gcc
SDK_INC  ?= /mnt/c/Developers/SDK/Include_H
DT_INC   ?= /mnt/c/Developers/Emu68Meter/include

CFLAGS = -noixemul -O2 -fno-peephole2 -m68000 -std=gnu89 -Wall -Wno-int-conversion -Wno-parentheses -Wno-pointer-sign \
         -Wno-main -I$(DT_INC) -idirafter $(SDK_INC)
BUILD  = ../build

$(BUILD)/Emu68Reboot: main.c bootdev.c main.h bootdev.h LE32.h Makefile
	mkdir -p $(BUILD)
	$(AMIGA_CC) $(CFLAGS) -s -o $@ main.c bootdev.c

clean:
	rm -f $(BUILD)/Emu68Reboot
