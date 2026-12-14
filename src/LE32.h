#ifndef LE32_H
#define LE32_H

#include <exec/types.h>

/* The registers of the Raspberry Pi are little endian: a 32 bit value swapped.
** gcc has it built in; SAS/C calls the routine of LE32.a */

#ifdef __GNUC__
#define asm_le32(a) ((ULONG)__builtin_bswap32(a))
#else
#define ASM __asm __saveds
#define REG(r,y) register __ ## r y

ULONG ASM asm_le32(REG(d0, ULONG a));
#endif

#endif
