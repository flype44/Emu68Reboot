/******************************************************************************
 *
 * Project: Emu68Reboot
 * Module:  bootdev - make a partition the first one to boot, in the RDB
 *
 * The one and only write this file can issue is a single PartitionBlock of
 * the RDB, in BD_Commit(). BD_Prepare() only reads.
 *
 * Method:
 *  1. Resolve the target (device name "DH1", or volume name "OSBK:") in the
 *     DosList, and copy everything needed out of it while it is locked.
 *  2. Open the exec device of that partition, read the RDSK block (blocks
 *     0..RDB_LOCATION_LIMIT-1) and the whole PART chain. Every block is
 *     validated (ID, SummedLongs, checksum), the chain is bounded and checked
 *     against loops, and a partition is identified by its cylinder range,
 *     not by its name (a driver may rename a partition on a name conflict,
 *     and a volume name is not a RDB drive name anyway).
 *  3. Compute and print the change that would be made, and the boot order
 *     before and after it, as far as this RDB is concerned.
 *  4. BD_Commit(): read the target block again and refuse if it is no longer
 *     the one that was validated; refuse on a write protected medium; change
 *     only pb_Flags and DE_BOOTPRI and recompute the checksum; CMD_WRITE,
 *     CMD_UPDATE, read back and compare; on any difference write the original
 *     back and verify that too.
 *
 *****************************************************************************/

#include <exec/memory.h>
#include <exec/io.h>
#include <devices/trackdisk.h>
#include <devices/hardblocks.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/filehandler.h>
#include <proto/dos.h>
#include <proto/exec.h>

#include <stddef.h>
#include <string.h>

#include "bootdev.h"

/*****************************************************************************
 *
 * DEFINES
 *
 *****************************************************************************/

/* Reads are 32-bit CMD_READ of 512-byte blocks: the RDB lives at the very
** start of the disk, so no 64-bit offset is ever needed. */
#define BD_BLOCKBYTES	512UL
#define BD_MAXBLOCK	(0xFFFFFFFFUL / BD_BLOCKBYTES)

#define BD_NIL		0xFFFFFFFFUL	/* end of a RDB block chain */
#define BD_NAMELEN	32		/* 31 characters + NUL */
#define BD_MAXPARTS	32
#define BD_MAXENV	19		/* last index of pb_Environment[20] */
#define BD_RDBSCAN	((ULONG)RDB_LOCATION_LIMIT)

/* Longs covered by the checksum that a block must at least have, so that
** every field this module reads is protected by it. */
#define RDB_MINLONGS	(offsetof(struct RigidDiskBlock, rdb_RDBBlocksHi) \
			/ sizeof(ULONG) + 1)
#define PB_ENVSTART	(offsetof(struct PartitionBlock, pb_Environment) \
			/ sizeof(ULONG))

/* Memory flags of de_BufMemType that make sense for a buffer. No MEMF_CHIP:
** Emu68 has no DMA constraint on the 68k side, and chip RAM is scarce. */
#define BD_MEMMASK	(MEMF_PUBLIC | MEMF_FAST | MEMF_24BITDMA)

/*****************************************************************************
 *
 * TYPES
 *
 *****************************************************************************/

struct BootPart			/* one PART block, as read */
{
	ULONG bp_Block;
	ULONG bp_Flags;		/* pb_Flags */
	ULONG bp_TableSize;	/* de_TableSize */
	LONG  bp_BootPri;	/* valid if bp_TableSize >= DE_BOOTPRI */
	ULONG bp_LowCyl;
	ULONG bp_HighCyl;
	ULONG bp_DosType;	/* valid if bp_TableSize >= DE_DOSTYPE */
	UBYTE bp_Name[BD_NAMELEN];
};

struct BootPlan			/* what the target would become */
{
	ULONG pl_Flags;
	LONG  pl_BootPri;
};

struct BootDev
{
	/* Target, copied out of the DosList */
	UBYTE  bd_DosName[BD_NAMELEN];
	UBYTE  bd_DevName[BD_NAMELEN];
	ULONG  bd_Unit;
	ULONG  bd_OpenFlags;
	ULONG  bd_MemType;
	ULONG  bd_LowCyl;
	ULONG  bd_HighCyl;

	/* exec I/O */
	struct MsgPort  * bd_Port;
	struct IOStdReq * bd_Io;
	UBYTE           * bd_Buf;	/* one block, long aligned */
	BOOL              bd_DevOpen;

	/* RDB */
	ULONG  bd_RdbBlock;
	ULONG  bd_RdbLo;
	ULONG  bd_RdbHi;
	ULONG  bd_FirstPart;
	ULONG  bd_NumParts;
	ULONG  bd_Target;		/* index in bd_Parts */

	/* Error details */
	ULONG  bd_ErrBlock;
	LONG   bd_IoError;
	STRPTR bd_Reason;

	/* The change */
	BOOL   bd_Change;		/* the plan differs from the disk */
	struct BootPlan bd_Plan;
	ULONG  bd_Orig[BD_BLOCKBYTES / sizeof(ULONG)];	/* target block, as read */
	ULONG  bd_New[BD_BLOCKBYTES / sizeof(ULONG)];	/* target block, to write */

	struct BootPart bd_Parts[BD_MAXPARTS];
};

/*****************************************************************************
 *
 * Small helpers
 *
 *****************************************************************************/

/* Copies a BSTR into a C string of 'size' bytes, truncating if needed. */

STATIC VOID CopyBStr(UBYTE * dst, ULONG size, const UBYTE * bstr)
{
	ULONG len = bstr[0];

	if (len >= size)
	{
		len = size - 1;
	}

	memcpy(dst, bstr + 1, len);
	dst[len] = '\0';
}

/* A BPTR from the DosList is worth following only if it points to memory.
** Handlers without a disk (RAM:, RAW:, PAR:...) keep 0, 1 or 2 there. */

STATIC BOOL IsMemBPtr(ULONG bptr)
{
	return (BOOL)(bptr > 2UL && TypeOfMem((APTR)BADDR(bptr)) != 0);
}

/* DosType as text ("PDS\3"), 'out' needs 6 bytes. */

STATIC VOID FormatDosType(ULONG type, UBYTE * out)
{
	ULONG i;

	for (i = 0; i < 4; i++)
	{
		UBYTE c = (UBYTE)(type >> (24 - 8 * i));

		if (c >= 32 && c < 127)
		{
			*out++ = c;
		}
		else if (i == 3 && c < 10)
		{
			*out++ = '\\';
			*out++ = (UBYTE)('0' + c);
		}
		else
		{
			*out++ = '?';
		}
	}

	*out = '\0';
}

STATIC const char * FlagsText(ULONG flags)
{
	STATIC const char * const text[4] =
	{
		"-", "Bootable", "NoMount", "Bootable NoMount"
	};

	return (text[flags & (PBFF_BOOTABLE | PBFF_NOMOUNT)]);
}

STATIC BOOL BootsFrom(ULONG flags)
{
	return (BOOL)((flags & PBFF_BOOTABLE) != 0 && (flags & PBFF_NOMOUNT) == 0);
}

/*****************************************************************************
 *
 * Step 1: resolve the target in the DosList
 *
 *****************************************************************************/

/* Called with the DosList locked. */

STATIC LONG CopyStartup(struct BootDev * bd, const struct DosList * dev)
{
	const struct FileSysStartupMsg * fssm;
	const struct DosEnvec * env;

	if (dev->dol_Type != DLT_DEVICE ||
		!IsMemBPtr(dev->dol_misc.dol_handler.dol_Startup))
	{
		bd->bd_Reason = "not a disk partition (no FileSysStartupMsg)";
		return (BDERR_NOTADISK);
	}

	fssm = (const struct FileSysStartupMsg *)
		BADDR(dev->dol_misc.dol_handler.dol_Startup);

	if (!IsMemBPtr((ULONG)fssm->fssm_Device) ||
		!IsMemBPtr((ULONG)fssm->fssm_Environ))
	{
		bd->bd_Reason = "not a disk partition (bad startup message)";
		return (BDERR_NOTADISK);
	}

	env = (const struct DosEnvec *)BADDR(fssm->fssm_Environ);

	if (env->de_TableSize < DE_UPPERCYL)
	{
		bd->bd_Reason = "environment vector too short";
		return (BDERR_NOTADISK);
	}

	CopyBStr(bd->bd_DevName, BD_NAMELEN, (const UBYTE *)BADDR(fssm->fssm_Device));

	if (bd->bd_DevName[0] == '\0')
	{
		bd->bd_Reason = "empty exec device name";
		return (BDERR_NOTADISK);
	}

	CopyBStr(bd->bd_DosName, BD_NAMELEN, (const UBYTE *)BADDR(dev->dol_Name));

	bd->bd_Unit      = fssm->fssm_Unit;
	bd->bd_OpenFlags = fssm->fssm_Flags;
	bd->bd_LowCyl    = env->de_LowCyl;
	bd->bd_HighCyl   = env->de_HighCyl;
	bd->bd_MemType   = (env->de_TableSize >= DE_BUFMEMTYPE) ?
		(env->de_BufMemType & BD_MEMMASK) : 0;

	return (BDERR_OK);
}

/* 'arg' is a device name ("DH1", "DH1:") or a volume name ("OSBK:"). A volume
** is mapped to its device through the handler task they share. */

STATIC LONG ResolveTarget(struct BootDev * bd, CONST_STRPTR arg)
{
	UBYTE name[BD_NAMELEN];
	ULONG len = strlen((const char *)arg);
	struct DosList * list;
	struct DosList * dev;
	LONG err;

	if (len > 0 && arg[len - 1] == ':')
	{
		len--;
	}

	if (len == 0 || len >= BD_NAMELEN)
	{
		return (BDERR_BADNAME);
	}

	memcpy(name, arg, len);
	name[len] = '\0';

	list = LockDosList(LDF_DEVICES | LDF_VOLUMES | LDF_READ);

	dev = FindDosEntry(list, name, LDF_DEVICES);

	if (dev == NULL)
	{
		struct DosList * vol = FindDosEntry(list, name, LDF_VOLUMES);

		if (vol != NULL && vol->dol_Task != NULL)
		{
			struct DosList * scan = list;

			while ((scan = NextDosEntry(scan, LDF_DEVICES)) != NULL)
			{
				if (scan->dol_Task == vol->dol_Task)
				{
					dev = scan;
					break;
				}
			}
		}
	}

	if (dev == NULL)
	{
		err = BDERR_NOTFOUND;
	}
	else
	{
		err = CopyStartup(bd, dev);
	}

	UnLockDosList(LDF_DEVICES | LDF_VOLUMES | LDF_READ);

	return (err);
}

/*****************************************************************************
 *
 * Step 2: exec device access (read only) and RDB parsing
 *
 *****************************************************************************/

STATIC VOID CloseTarget(struct BootDev * bd)
{
	if (bd->bd_DevOpen)
	{
		CloseDevice((struct IORequest *)bd->bd_Io);
	}

	if (bd->bd_Io != NULL)
	{
		DeleteIORequest((struct IORequest *)bd->bd_Io);
	}

	if (bd->bd_Port != NULL)
	{
		DeleteMsgPort(bd->bd_Port);
	}

	if (bd->bd_Buf != NULL)
	{
		FreeVec(bd->bd_Buf);
	}
}

STATIC LONG OpenTarget(struct BootDev * bd)
{
	if ((bd->bd_Port = CreateMsgPort()) == NULL ||
		(bd->bd_Io = (struct IOStdReq *)CreateIORequest(bd->bd_Port,
			sizeof(struct IOStdReq))) == NULL ||
		(bd->bd_Buf = AllocVec(BD_BLOCKBYTES,
			MEMF_PUBLIC | MEMF_CLEAR | bd->bd_MemType)) == NULL)
	{
		return (BDERR_NOMEM);
	}

	if (OpenDevice((STRPTR)bd->bd_DevName, bd->bd_Unit,
		(struct IORequest *)bd->bd_Io, bd->bd_OpenFlags) != 0)
	{
		return (BDERR_OPENDEV);
	}

	bd->bd_DevOpen = TRUE;

	return (BDERR_OK);
}

STATIC LONG ReadBlock(struct BootDev * bd, ULONG block)
{
	struct IOStdReq * io = bd->bd_Io;

	bd->bd_ErrBlock = block;

	if (block > BD_MAXBLOCK)
	{
		return (BDERR_RANGE);
	}

	io->io_Command = CMD_READ;
	io->io_Flags   = 0;
	io->io_Data    = bd->bd_Buf;
	io->io_Length  = BD_BLOCKBYTES;
	io->io_Offset  = block * BD_BLOCKBYTES;

	bd->bd_IoError = DoIO((struct IORequest *)io);

	if (bd->bd_IoError != 0 || io->io_Actual != BD_BLOCKBYTES)
	{
		return (BDERR_READ);
	}

	return (BDERR_OK);
}

/* Validates the block just read. On failure bd_Reason says why. */

STATIC BOOL CheckBlock(struct BootDev * bd, ULONG block, ULONG id,
	ULONG minLongs)
{
	const ULONG * longs = (const ULONG *)bd->bd_Buf;
	ULONG count = longs[1];
	ULONG sum = 0;
	ULONG i;

	bd->bd_ErrBlock = block;

	if (longs[0] != id)
	{
		bd->bd_Reason = "wrong block ID";
		return (FALSE);
	}

	if (count < minLongs || count > BD_BLOCKBYTES / sizeof(ULONG))
	{
		bd->bd_Reason = "bad SummedLongs";
		return (FALSE);
	}

	for (i = 0; i < count; i++)
	{
		sum += longs[i];
	}

	if (sum != 0)
	{
		bd->bd_Reason = "bad checksum";
		return (FALSE);
	}

	return (TRUE);
}

STATIC LONG ReadRdb(struct BootDev * bd)
{
	const struct RigidDiskBlock * rdb = (const struct RigidDiskBlock *)bd->bd_Buf;
	ULONG block;
	LONG err;

	for (block = 0; block < BD_RDBSCAN; block++)
	{
		if ((err = ReadBlock(bd, block)) != BDERR_OK)
		{
			return (err);
		}

		if (rdb->rdb_ID == IDNAME_RIGIDDISK)
		{
			break;
		}
	}

	if (block >= BD_RDBSCAN)
	{
		return (BDERR_NORDB);
	}

	/* A RDSK block that does not check out is an error: never fall back on
	** some other block. */
	if (!CheckBlock(bd, block, IDNAME_RIGIDDISK, RDB_MINLONGS))
	{
		return (BDERR_BADBLOCK);
	}

	if (rdb->rdb_BlockBytes != BD_BLOCKBYTES)
	{
		return (BDERR_BADBLOCKSIZE);
	}

	if (rdb->rdb_RDBBlocksHi < rdb->rdb_RDBBlocksLo)
	{
		bd->bd_Reason = "inverted RDB block range";
		return (BDERR_BADBLOCK);
	}

	bd->bd_RdbBlock  = block;
	bd->bd_RdbLo     = rdb->rdb_RDBBlocksLo;
	bd->bd_RdbHi     = rdb->rdb_RDBBlocksHi;
	bd->bd_FirstPart = rdb->rdb_PartitionList;

	return (BDERR_OK);
}

STATIC LONG ReadPartitions(struct BootDev * bd)
{
	const struct PartitionBlock * pb = (const struct PartitionBlock *)bd->bd_Buf;
	ULONG next = bd->bd_FirstPart;

	bd->bd_NumParts = 0;

	while (next != BD_NIL)
	{
		const ULONG * env = pb->pb_Environment;
		struct BootPart * bp;
		ULONG i;
		LONG err;

		if (CheckSignal(SIGBREAKF_CTRL_C))
		{
			return (BDERR_BREAK);
		}

		bd->bd_ErrBlock = next;

		if (bd->bd_NumParts >= BD_MAXPARTS)
		{
			return (BDERR_TOOMANY);
		}

		if (next < bd->bd_RdbLo || next > bd->bd_RdbHi || next > BD_MAXBLOCK)
		{
			return (BDERR_RANGE);
		}

		for (i = 0; i < bd->bd_NumParts; i++)
		{
			if (bd->bd_Parts[i].bp_Block == next)
			{
				return (BDERR_LOOP);
			}
		}

		if ((err = ReadBlock(bd, next)) != BDERR_OK)
		{
			return (err);
		}

		if (!CheckBlock(bd, next, IDNAME_PARTITION, PB_ENVSTART + 1))
		{
			return (BDERR_BADBLOCK);
		}

		/* The environment must be sized sanely and covered by the checksum */
		if (env[DE_TABLESIZE] < DE_UPPERCYL || env[DE_TABLESIZE] > BD_MAXENV ||
			PB_ENVSTART + env[DE_TABLESIZE] + 1 > pb->pb_SummedLongs)
		{
			bd->bd_Reason = "bad environment size";
			return (BDERR_BADBLOCK);
		}

		bp = &bd->bd_Parts[bd->bd_NumParts++];

		bp->bp_Block     = next;
		bp->bp_Flags     = pb->pb_Flags;
		bp->bp_TableSize = env[DE_TABLESIZE];
		bp->bp_BootPri   = (env[DE_TABLESIZE] >= DE_BOOTPRI) ?
			(LONG)env[DE_BOOTPRI] : 0;
		bp->bp_LowCyl    = env[DE_LOWCYL];
		bp->bp_HighCyl   = env[DE_UPPERCYL];
		bp->bp_DosType   = (env[DE_TABLESIZE] >= DE_DOSTYPE) ?
			env[DE_DOSTYPE] : 0;

		CopyBStr(bp->bp_Name, BD_NAMELEN, pb->pb_DriveName);

		next = pb->pb_Next;
	}

	return (BDERR_OK);
}

/* The target is the one RDB partition with the cylinder range of the mounted
** partition. */

STATIC LONG FindTarget(struct BootDev * bd)
{
	ULONG i;
	BOOL found = FALSE;

	for (i = 0; i < bd->bd_NumParts; i++)
	{
		if (bd->bd_Parts[i].bp_LowCyl == bd->bd_LowCyl &&
			bd->bd_Parts[i].bp_HighCyl == bd->bd_HighCyl)
		{
			if (found)
			{
				return (BDERR_AMBIGUOUS);
			}

			bd->bd_Target = i;
			found = TRUE;
		}
	}

	return (found ? BDERR_OK : BDERR_NOMATCH);
}

/*****************************************************************************
 *
 * Step 3: plan, safety checks and report
 *
 *****************************************************************************/

/* Partitions other than 'except' that would still boot. */

STATIC ULONG CountBootable(const struct BootDev * bd, ULONG except)
{
	ULONG i;
	ULONG count = 0;

	for (i = 0; i < bd->bd_NumParts; i++)
	{
		if (i != except && BootsFrom(bd->bd_Parts[i].bp_Flags))
		{
			count++;
		}
	}

	return (count);
}

STATIC LONG MakePlan(struct BootDev * bd, const struct BootChange * bc,
	struct BootPlan * pl)
{
	const struct BootPart * t = &bd->bd_Parts[bd->bd_Target];

	pl->pl_Flags   = t->bp_Flags;
	pl->pl_BootPri = t->bp_BootPri;

	if (bc->bc_Bootable > 0)
	{
		pl->pl_Flags |= PBFF_BOOTABLE;
	}
	else if (bc->bc_Bootable == 0)
	{
		pl->pl_Flags &= ~PBFF_BOOTABLE;
	}

	if (bc->bc_HasPri)
	{
		if (t->bp_TableSize < DE_BOOTPRI)
		{
			return (BDERR_NOPRISLOT);
		}

		pl->pl_BootPri = bc->bc_BootPri;
	}

	if ((bc->bc_Bootable > 0 || bc->bc_HasPri) && (t->bp_Flags & PBFF_NOMOUNT))
	{
		return (BDERR_NOMOUNT);
	}

	if (bc->bc_Bootable == 0 && BootsFrom(t->bp_Flags) &&
		CountBootable(bd, bd->bd_Target) == 0)
	{
		return (BDERR_LASTBOOT);
	}

	return (BDERR_OK);
}

STATIC ULONG EffFlags(const struct BootDev * bd,
	const struct BootPlan * pl, ULONG i)
{
	return ((pl != NULL && i == bd->bd_Target) ?
		pl->pl_Flags : bd->bd_Parts[i].bp_Flags);
}

STATIC LONG EffPri(const struct BootDev * bd,
	const struct BootPlan * pl, ULONG i)
{
	return ((pl != NULL && i == bd->bd_Target) ?
		pl->pl_BootPri : bd->bd_Parts[i].bp_BootPri);
}

/* Does the target boot, and strictly before every other partition? 'pl' is
** NULL for the current state. */

STATIC BOOL IsFirst(const struct BootDev * bd, const struct BootPlan * pl)
{
	ULONG i;

	if (!BootsFrom(EffFlags(bd, pl, bd->bd_Target)))
	{
		return (FALSE);
	}

	for (i = 0; i < bd->bd_NumParts; i++)
	{
		if (i != bd->bd_Target && BootsFrom(EffFlags(bd, pl, i)) &&
			EffPri(bd, pl, i) >= EffPri(bd, pl, bd->bd_Target))
		{
			return (FALSE);
		}
	}

	return (TRUE);
}

/* Boot order inside this RDB: highest BootPri first, chain order among equals.
** Other boot devices (e.g. a PCMCIA card, CC0:) are not known here.
** 'pl' is NULL to show the current state. */

STATIC VOID PrintBootOrder(const struct BootDev * bd,
	const struct BootPlan * pl, const char * title)
{
	ULONG order[BD_MAXPARTS];
	ULONG count = 0;
	ULONG i, j;
	BOOL tie = FALSE;

	for (i = 0; i < bd->bd_NumParts; i++)
	{
		if (BootsFrom(EffFlags(bd, pl, i)))
		{
			for (j = count; j > 0 &&
				EffPri(bd, pl, order[j - 1]) < EffPri(bd, pl, i); j--)
			{
				order[j] = order[j - 1];
			}

			order[j] = i;
			count++;
		}
	}

	Printf("%s\n", title);

	if (count == 0)
	{
		PutStr("  (none: this RDB provides no boot partition)\n");
	}

	for (i = 0; i < count; i++)
	{
		Printf("  %2lu. %s:%s  BootPri %ld\n", i + 1,
			bd->bd_Parts[order[i]].bp_Name,
			order[i] == bd->bd_Target && pl != NULL ? "  <--" : "",
			EffPri(bd, pl, order[i]));

		if (pl != NULL && order[i] != bd->bd_Target &&
			BootsFrom(pl->pl_Flags) &&
			EffPri(bd, pl, order[i]) == pl->pl_BootPri)
		{
			tie = TRUE;
		}
	}

	if (tie)
	{
		PutStr("  Warning: same BootPri as another partition, "
			"their order is not defined by this tool.\n");
	}
}

STATIC VOID PrintTable(const struct BootDev * bd)
{
	ULONG i;

	Printf("Device      : %s unit %lu (OpenDevice flags 0x%lx)\n",
		bd->bd_DevName, bd->bd_Unit, bd->bd_OpenFlags);
	Printf("RDB         : block %lu, 512 bytes/block, blocks %lu-%lu\n",
		bd->bd_RdbBlock, bd->bd_RdbLo, bd->bd_RdbHi);
	PutStr("Partitions  :\n"
		"    Name        Block  LowCyl HighCyl  DosType  Flags             BootPri\n");

	for (i = 0; i < bd->bd_NumParts; i++)
	{
		const struct BootPart * bp = &bd->bd_Parts[i];
		UBYTE type[6];

		FormatDosType(bp->bp_DosType, type);

		Printf("  %s %-10s %5lu %7lu %7lu  %-7s  %-16s  ",
			i == bd->bd_Target ? "*" : " ", bp->bp_Name, bp->bp_Block,
			bp->bp_LowCyl, bp->bp_HighCyl, type, FlagsText(bp->bp_Flags));

		if (bp->bp_TableSize >= DE_BOOTPRI)
		{
			Printf("%ld\n", bp->bp_BootPri);
		}
		else
		{
			PutStr("n/a\n");
		}
	}

	PutStr("\n");
}

STATIC const char * YesNo(ULONG flags)
{
	return ((flags & PBFF_BOOTABLE) ? "Yes" : "No");
}

STATIC VOID PrintPlan(const struct BootDev * bd, const struct BootPlan * pl)
{
	const struct BootPart * t = &bd->bd_Parts[bd->bd_Target];

	Printf("Target      : %s:  (RDB partition \"%s\", block %lu)\n",
		bd->bd_DosName, t->bp_Name, t->bp_Block);

	if ((t->bp_Flags & PBFF_BOOTABLE) != (pl->pl_Flags & PBFF_BOOTABLE))
	{
		Printf("Bootable    : %s -> %s\n", YesNo(t->bp_Flags), YesNo(pl->pl_Flags));
	}
	else
	{
		Printf("Bootable    : %s (unchanged)\n", YesNo(t->bp_Flags));
	}

	if (t->bp_BootPri != pl->pl_BootPri)
	{
		Printf("BootPri     : %ld -> %ld\n", t->bp_BootPri, pl->pl_BootPri);
	}
	else if (t->bp_TableSize >= DE_BOOTPRI)
	{
		Printf("BootPri     : %ld (unchanged)\n", t->bp_BootPri);
	}
	else
	{
		PutStr("BootPri     : n/a (environment too short)\n");
	}

	if (!(pl->pl_Flags & PBFF_BOOTABLE))
	{
		PutStr("Note        : the partition is not bootable, "
			"its BootPri has no effect.\n");
	}

	PutStr("\n");
}

STATIC VOID PrintError(const struct BootDev * bd, LONG err)
{
	PutStr("Error: ");

	switch (err)
	{
		case BDERR_NOMEM:
			PutStr("out of memory");
			break;
		case BDERR_BREAK:
			PutStr("aborted");
			break;
		case BDERR_BADNAME:
			PutStr("the name is empty or too long");
			break;
		case BDERR_NOTFOUND:
			PutStr("no such device or volume");
			break;
		case BDERR_NOTADISK:
			Printf("%s", bd->bd_Reason);
			break;
		case BDERR_OPENDEV:
			Printf("cannot open %s unit %lu", bd->bd_DevName, bd->bd_Unit);
			break;
		case BDERR_READ:
			Printf("cannot read block %lu (device error %ld)",
				bd->bd_ErrBlock, bd->bd_IoError);
			break;
		case BDERR_NORDB:
			PutStr("no RDSK block in the first 16 blocks");
			break;
		case BDERR_BADBLOCKSIZE:
			PutStr("the RDB block size is not 512 bytes");
			break;
		case BDERR_BADBLOCK:
			Printf("block %lu: %s", bd->bd_ErrBlock, bd->bd_Reason);
			break;
		case BDERR_RANGE:
			Printf("partition block %lu is outside the RDB area (%lu-%lu)",
				bd->bd_ErrBlock, bd->bd_RdbLo, bd->bd_RdbHi);
			break;
		case BDERR_LOOP:
			Printf("the partition chain loops back to block %lu",
				bd->bd_ErrBlock);
			break;
		case BDERR_TOOMANY:
			Printf("more than %ld partitions in the RDB", (LONG)BD_MAXPARTS);
			break;
		case BDERR_NOMATCH:
			PutStr("no RDB partition has the cylinder range of this partition");
			break;
		case BDERR_AMBIGUOUS:
			PutStr("several RDB partitions have the cylinder range of this partition");
			break;
		case BDERR_NOMOUNT:
			PutStr("the partition is marked NoMount");
			break;
		case BDERR_NOPRISLOT:
			PutStr("the partition environment is too short to hold a BootPri");
			break;
		case BDERR_LASTBOOT:
			PutStr("it would leave no bootable partition in this RDB");
			break;
		case BDERR_NOSYSTEM:
			Printf("%s: has no S/Startup-Sequence, it does not look like a "
				"system partition", bd->bd_DosName);
			break;
		case BDERR_NOWAYBACK:
			Printf("%s: has no C/Emu68Reboot, nothing on that system could boot "
				"back. Install it there, or use FORCE", bd->bd_DosName);
			break;
		case BDERR_PROTECTED:
			PutStr("the medium is write protected");
			break;
		case BDERR_CHANGED:
			Printf("block %lu changed since it was validated, nothing written",
				bd->bd_ErrBlock);
			break;
		case BDERR_WRITE:
			Printf("writing block %lu failed (device error %ld) or did not "
				"verify. The original block was written back and verified",
				bd->bd_ErrBlock, bd->bd_IoError);
			break;
		case BDERR_DAMAGED:
			Printf("writing block %lu failed AND the original could not be "
				"written back. The RDB may be damaged: DO NOT REBOOT, restore "
				"the RDB from a backup", bd->bd_ErrBlock);
			break;
	}

	PutStr(".\n");
}

/*****************************************************************************
 *
 * Safety check of the target, and the write path
 *
 *****************************************************************************/

/* Does "<dosname>:<path>" exist? No requester, in case the volume is not
** mounted. */

STATIC BOOL FileExists(const struct BootDev * bd, const char * path)
{
	struct Process * process = (struct Process *)FindTask(NULL);
	APTR oldwindow = process->pr_WindowPtr;
	char name[BD_NAMELEN + 32];
	ULONG len = strlen((const char *)bd->bd_DosName);
	BPTR lock;

	memcpy(name, bd->bd_DosName, len);
	name[len++] = ':';
	strcpy(name + len, path);

	process->pr_WindowPtr = (APTR)-1;
	lock = Lock((STRPTR)name, ACCESS_READ);
	process->pr_WindowPtr = oldwindow;

	if (lock == 0)
	{
		return (FALSE);
	}

	UnLock(lock);

	return (TRUE);
}

/* The machine cannot be left without a screen on a system that does not
** know how to come back: refuse a target that is not a system, or that has
** no Emu68Reboot to switch back with. */

STATIC LONG CheckWayBack(const struct BootDev * bd)
{
	if (!FileExists(bd, "S/Startup-Sequence"))
	{
		return (BDERR_NOSYSTEM);
	}

	if (!FileExists(bd, "C/Emu68Reboot"))
	{
		return (BDERR_NOWAYBACK);
	}

	return (BDERR_OK);
}

/* Keeps the target block as it is now, validated. */

STATIC LONG SaveOriginal(struct BootDev * bd)
{
	ULONG block = bd->bd_Parts[bd->bd_Target].bp_Block;
	LONG err = ReadBlock(bd, block);

	if (err == BDERR_OK)
	{
		if (CheckBlock(bd, block, IDNAME_PARTITION, PB_ENVSTART + 1))
		{
			memcpy(bd->bd_Orig, bd->bd_Buf, BD_BLOCKBYTES);
		}
		else
		{
			err = BDERR_BADBLOCK;
		}
	}

	return (err);
}

/* The original block with pb_Flags and DE_BOOTPRI of the plan, and its
** checksum recomputed. Nothing else changes. */

STATIC VOID BuildNewBlock(struct BootDev * bd)
{
	struct PartitionBlock * pb = (struct PartitionBlock *)bd->bd_New;
	ULONG count;
	ULONG sum = 0;
	ULONG i;

	memcpy(bd->bd_New, bd->bd_Orig, BD_BLOCKBYTES);

	pb->pb_Flags = bd->bd_Plan.pl_Flags;

	/* Only touched when it changes: MakePlan() made sure the slot exists */
	if (bd->bd_Plan.pl_BootPri != bd->bd_Parts[bd->bd_Target].bp_BootPri)
	{
		pb->pb_Environment[DE_BOOTPRI] = (ULONG)bd->bd_Plan.pl_BootPri;
	}

	pb->pb_ChkSum = 0;
	count = pb->pb_SummedLongs;

	for (i = 0; i < count; i++)
	{
		sum += bd->bd_New[i];
	}

	pb->pb_ChkSum = (LONG)(0UL - sum);
}

STATIC LONG CheckNotProtected(struct BootDev * bd)
{
	struct IOStdReq * io = bd->bd_Io;

	io->io_Command = TD_PROTSTATUS;
	io->io_Flags   = 0;
	io->io_Length  = 0;

	/* A driver that does not know the command says nothing: not protected */
	if (DoIO((struct IORequest *)io) == 0 && io->io_Actual != 0)
	{
		return (BDERR_PROTECTED);
	}

	return (BDERR_OK);
}

STATIC LONG WriteBlock(struct BootDev * bd, ULONG block, const ULONG * data)
{
	struct IOStdReq * io = bd->bd_Io;

	bd->bd_ErrBlock = block;

	if (block > BD_MAXBLOCK)
	{
		return (BDERR_RANGE);
	}

	memcpy(bd->bd_Buf, data, BD_BLOCKBYTES);

	io->io_Command = CMD_WRITE;
	io->io_Flags   = 0;
	io->io_Data    = bd->bd_Buf;
	io->io_Length  = BD_BLOCKBYTES;
	io->io_Offset  = block * BD_BLOCKBYTES;

	bd->bd_IoError = DoIO((struct IORequest *)io);

	if (bd->bd_IoError != 0 || io->io_Actual != BD_BLOCKBYTES)
	{
		return (BDERR_WRITE);
	}

	/* Flush the driver's write cache. A driver without CMD_UPDATE may say so:
	** that does not matter, the read back is the proof. */
	io->io_Command = CMD_UPDATE;
	io->io_Length  = 0;
	DoIO((struct IORequest *)io);

	return (BDERR_OK);
}

/* Reads the block back and compares it with 'expected'. */

STATIC LONG VerifyBlock(struct BootDev * bd, ULONG block, const ULONG * expected)
{
	LONG err = ReadBlock(bd, block);

	if (err == BDERR_OK && memcmp(bd->bd_Buf, expected, BD_BLOCKBYTES) != 0)
	{
		err = BDERR_WRITE;
	}

	return (err);
}

/*****************************************************************************
 *
 * Public functions
 *
 *****************************************************************************/

LONG BD_Prepare(CONST_STRPTR target, const struct BootChange * change,
	BOOL verbose, BOOL force, struct BootDev ** out)
{
	struct BootDev * bd;
	LONG err;

	*out = NULL;

	if ((bd = AllocVec(sizeof(struct BootDev), MEMF_PUBLIC | MEMF_CLEAR)) == NULL)
	{
		PutStr("Error: out of memory.\n");
		return (BDERR_NOMEM);
	}

	if ((err = ResolveTarget(bd, target)) == BDERR_OK &&
		(err = OpenTarget(bd)) == BDERR_OK &&
		(err = ReadRdb(bd)) == BDERR_OK &&
		(err = ReadPartitions(bd)) == BDERR_OK &&
		(err = FindTarget(bd)) == BDERR_OK)
	{
		if (change->bc_Bootable < 0 && !change->bc_HasPri)
		{
			/* Nothing requested: show the RDB, the partition marked */
			PrintTable(bd);
			PrintBootOrder(bd, NULL, "Boot order (this RDB only):");
		}
		else
		{
			if (verbose)
			{
				PrintTable(bd);
				PrintBootOrder(bd, NULL, "Boot order now (this RDB only):");
				PutStr("\n");
			}

			if ((err = MakePlan(bd, change, &bd->bd_Plan)) == BDERR_OK)
			{
				const struct BootPart * t = &bd->bd_Parts[bd->bd_Target];

				PrintPlan(bd, &bd->bd_Plan);
				PrintBootOrder(bd, &bd->bd_Plan,
					"Boot order after the change (this RDB only):");

				bd->bd_Change = (BOOL)(bd->bd_Plan.pl_Flags != t->bp_Flags ||
					bd->bd_Plan.pl_BootPri != t->bp_BootPri);

				if (!bd->bd_Change)
				{
					PutStr("\nNothing to change.\n");
				}
				else
				{
					/* Becoming the first to boot: the way back must exist */
					if (!force && IsFirst(bd, &bd->bd_Plan) && !IsFirst(bd, NULL))
					{
						err = CheckWayBack(bd);
					}

					if (err == BDERR_OK)
					{
						err = SaveOriginal(bd);
					}
				}
			}
		}
	}

	if (err != BDERR_OK)
	{
		PrintError(bd, err);
		BD_Close(bd);
		return (err);
	}

	*out = bd;

	return (BDERR_OK);
}

BOOL BD_HasChange(const struct BootDev * bd)
{
	return (bd->bd_Change);
}

LONG BD_Commit(struct BootDev * bd)
{
	ULONG block = bd->bd_Parts[bd->bd_Target].bp_Block;
	LONG err;

	if (!bd->bd_Change)
	{
		return (BDERR_OK);
	}

	/* The block must still be exactly the one that was validated */
	if ((err = ReadBlock(bd, block)) == BDERR_OK &&
		memcmp(bd->bd_Buf, bd->bd_Orig, BD_BLOCKBYTES) != 0)
	{
		err = BDERR_CHANGED;
	}

	if (err == BDERR_OK)
	{
		err = CheckNotProtected(bd);
	}

	if (err != BDERR_OK)
	{
		PrintError(bd, err);
		return (err);
	}

	BuildNewBlock(bd);

	if ((err = WriteBlock(bd, block, bd->bd_New)) == BDERR_OK &&
		(err = VerifyBlock(bd, block, bd->bd_New)) == BDERR_OK &&
		!CheckBlock(bd, block, IDNAME_PARTITION, PB_ENVSTART + 1))
	{
		err = BDERR_WRITE;
	}

	if (err != BDERR_OK)
	{
		/* Put the original back, and check that it is back */
		LONG undo = WriteBlock(bd, block, bd->bd_Orig);

		if (undo == BDERR_OK)
		{
			undo = VerifyBlock(bd, block, bd->bd_Orig);
		}

		err = (undo == BDERR_OK) ? BDERR_WRITE : BDERR_DAMAGED;
		PrintError(bd, err);
		return (err);
	}

	Printf("Block %lu written and verified.\n", block);

	return (BDERR_OK);
}

VOID BD_Close(struct BootDev * bd)
{
	if (bd != NULL)
	{
		CloseTarget(bd);
		FreeVec(bd);
	}
}

/*****************************************************************************
 *
 * END OF FILE
 *
 *****************************************************************************/
