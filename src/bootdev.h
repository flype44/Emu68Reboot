#ifndef BOOTDEV_H
#define BOOTDEV_H

#include <exec/types.h>

/******************************************************************************
 *
 * bootdev: read and change the boot settings (Bootable flag and BootPri) of
 * one partition, in its Rigid Disk Block.
 *
 * The only thing ever written is ONE PartitionBlock of the RDB. Everything is
 * validated first (BD_Prepare() only reads), and BD_Commit() reads the block
 * again, writes it, reads it back and compares, putting the original back if
 * anything differs.
 *
 *****************************************************************************/

struct BootDev;

/* Error codes (BDERR_OK means success) */

enum
{
	BDERR_OK = 0,
	BDERR_NOMEM,		/* out of memory */
	BDERR_BREAK,		/* aborted with CTRL_C */
	BDERR_BADNAME,		/* target name empty or too long */
	BDERR_NOTFOUND,		/* no such device or volume */
	BDERR_NOTADISK,		/* the DOS entry is not a disk partition */
	BDERR_OPENDEV,		/* OpenDevice() failed */
	BDERR_READ,		/* CMD_READ failed */
	BDERR_NORDB,		/* no RDSK block in blocks 0..15 */
	BDERR_BADBLOCKSIZE,	/* RDB block size is not 512 bytes */
	BDERR_BADBLOCK,		/* bad ID, size or checksum in a RDB block */
	BDERR_RANGE,		/* block number outside the RDB area */
	BDERR_LOOP,		/* partition chain loops */
	BDERR_TOOMANY,		/* more partitions than this tool handles */
	BDERR_NOMATCH,		/* no RDB partition matches the target */
	BDERR_AMBIGUOUS,	/* several RDB partitions match the target */
	BDERR_NOMOUNT,		/* target is marked NoMount */
	BDERR_NOPRISLOT,	/* environment too short to hold a BootPri */
	BDERR_LASTBOOT,		/* would leave no bootable partition */
	BDERR_NOSYSTEM,		/* the target has no S/Startup-Sequence */
	BDERR_NOWAYBACK,	/* the target has no C/Emu68Reboot */
	BDERR_PROTECTED,	/* the medium is write protected */
	BDERR_CHANGED,		/* the block changed since it was validated */
	BDERR_WRITE,		/* write or verify failed, original restored */
	BDERR_DAMAGED		/* write failed AND the original is not back */
};

#define BD_MINPRI (-128)
#define BD_MAXPRI (127)

/* The requested change. Nothing requested means: just show the partition. */

struct BootChange
{
	LONG bc_Bootable;	/* 1: set Bootable, 0: clear it, -1: leave it */
	BOOL bc_HasPri;		/* set DE_BOOTPRI to bc_BootPri */
	LONG bc_BootPri;
};

/*
 * BD_Prepare()
 * Reads and validates everything, then prints what would change (and the
 * boot order before and after), or, if no change is requested, the RDB with
 * the partition marked. NEVER WRITES. On success *bd is a handle for
 * BD_Commit() / BD_Close(); on failure the reason is printed, *bd is NULL.
 *
 * Refused: a damaged RDB, a NoMount partition, no BootPri slot in its
 * environment, clearing the Bootable flag of the last bootable partition,
 * and, unless 'force', making a partition the first one to boot when it has
 * no S/Startup-Sequence or no C/Emu68Reboot: a system without the way back
 * cannot be left without a screen. A BootPri equal to another bootable
 * partition's only gets a warning.
 */

LONG BD_Prepare(CONST_STRPTR target, const struct BootChange * change,
	BOOL verbose, BOOL force, struct BootDev ** bd);

/* TRUE if BD_Commit() would write something. */

BOOL BD_HasChange(const struct BootDev * bd);

/*
 * BD_Commit()
 * Writes the planned change (nothing if there is none), with CMD_UPDATE, and
 * verifies it. On failure the original block is written back and verified;
 * BDERR_DAMAGED means that could not be done. Prints its own diagnostic.
 */

LONG BD_Commit(struct BootDev * bd);

/* Releases the handle (NULL is accepted). */

VOID BD_Close(struct BootDev * bd);

#endif /* BOOTDEV_H */
