/******************************************************************************
 * 
 * Project: Emu68Reboot
 * Author:  Philippe CARPENTIER
 * 
 * Flush Tests:
 * Echo "Hello world!" >  Hello.txt && Emu68Reboot
 * Echo "Hello world!" >  Hello.txt && Emu68Reboot DISKFLUSH
 * Echo "Hello world!" >> Hello.txt && Emu68Reboot 
 * Echo "Hello world!" >> Hello.txt && Emu68Reboot DISKFLUSH
 * 
 *****************************************************************************/

#include <dos/dos.h>
#include <dos/dosextens.h>
#include <exec/exec.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/devicetree.h>
#include <string.h>

#include "LE32.h"
#include "main.h"
#include "bootdev.h"

/* The options of ReadArgs() are LONGs that this file compares with NULL, as
** SAS/C allows (its NULL is 0L). gcc's NULL is a pointer: give it the same. */

#ifdef __GNUC__
#undef NULL
#define NULL 0L
#endif

/*****************************************************************************
 * 
 * DEFINES
 * 
 *****************************************************************************/

/* The watchdog registers of the power management block of the SoC. Where the
** m68k sees that block depends on the board and on the build of Emu68
** (0xF2100000 on a Pi 3 or a Pi 4, 0xF5200000 on a CM5 with Emu68 1.1.0-beta.2
** of 10.12.2026): FindWatchdog() takes it from the DeviceTree. */

#define PM_WDOG_MAGIC   (0x5A000000)
#define PM_RSTC_FULLRST (0x00000020)
#define PM_RSTC(pm) ((volatile ULONG*)((pm) + 0x1C))
#define PM_RSTS(pm) ((volatile ULONG*)((pm) + 0x20))
#define PM_WDOG(pm) ((volatile ULONG*)((pm) + 0x24))

#define GARY_COLDBOOT_REG ((volatile UBYTE *)0x00DE0002)
#define GARY_COLDBOOT_BIT 0x80

#define TEMPLATE "DELAY/N,DISKFLUSH/S,KILLEXEC/S,COLDREBOOT/S," \
	"PARTITION/K,BOOTABLE/K/N,SETPRIORITY/K/N,CHECK/S,VERBOSE/S,FORCE/S,HELP/S"

typedef enum {
	OPT_DELAY,
	OPT_DISKFLUSH,
	OPT_KILLEXEC,
	OPT_COLDREBOOT,
	OPT_PARTITION,
	OPT_BOOTABLE,
	OPT_SETPRIORITY,
	OPT_CHECK,
	OPT_VERBOSE,
	OPT_FORCE,
	OPT_HELP,
	OPT_COUNT
} OPT_ARGS;

/*****************************************************************************
 * 
 * GLOBALS
 * 
 *****************************************************************************/

STRPTR VerString = VERSTRING;

APTR DeviceTreeBase = NULL;

extern struct ExecBase   * SysBase;
extern struct DosLibrary * DOSBase;

/*****************************************************************************
 * 
 * Help()
 * 
 *****************************************************************************/

STATIC VOID Help(VOID)
{
	Printf("%s\n%s\n\n%s\n", VerString + 6, TEMPLATE,
	"DELAY      : Delay in seconds, before waiting for disk activity\n"
	"DISKFLUSH  : Flush pending file system writes before waiting for disk activity\n"
	"KILLEXEC   : Kill ExecBase before rebooting\n"
	"COLDREBOOT : AmigaOS standard reboot\n"
	"PARTITION  : Partition (device or volume name, e.g. DH1 or OSBK:) whose boot settings\n"
	"              in the RDB are shown, or changed with BOOTABLE and SETPRIORITY.\n"
	"              Never reboots: the change is written at once\n"
	"BOOTABLE   : With PARTITION, 1 makes it bootable, 0 not bootable\n"
	"SETPRIORITY: With PARTITION, its boot priority (-128 to 127)\n"
	"CHECK      : With PARTITION, dry run: show what would change, write nothing\n"
	"VERBOSE    : With PARTITION, also list every partition of the RDB\n"
	"FORCE      : With PARTITION, allow making first a partition that has no\n"
	"              S/Startup-Sequence or no C/Emu68Reboot\n"
	"HELP       : Print this help\n"
	);
}

/*****************************************************************************
 *
 * FlushPendingDiskWrites()
 * Best-effort: asks every mounted volume to write back cached modifications
 * (e.g. delayed writes on PFS/SFS). Failures are silently ignored, since
 * ACTION_FLUSH is not guaranteed to be honored by every file system.
 *
 *****************************************************************************/

STATIC VOID FlushPendingDiskWrites(VOID)
{
	struct DosList * dol;

	dol = LockDosList(LDF_VOLUMES | LDF_READ);

	while (dol = NextDosEntry(dol, LDF_VOLUMES | LDF_READ))
	{
		if (CheckSignal(SIGBREAKF_CTRL_C))
		{
			break;
		}

		if (dol->dol_Task)
		{
			DoPkt(dol->dol_Task, ACTION_FLUSH, 0, 0, 0, 0, 0);
		}
	}

	UnLockDosList(LDF_VOLUMES | LDF_READ);
}

/*****************************************************************************
 *
 * WaitForDiskActivity()
 * Returns FALSE if aborted by CTRL_C (no reboot should happen in that case).
 * Returns TRUE once every mounted volume is confirmed idle.
 *
 *****************************************************************************/

STATIC BOOL WaitForDiskActivity(VOID)
{
	for (;;)
	{
		struct DosList * dol;
		BOOL busy = FALSE;

		if (CheckSignal(SIGBREAKF_CTRL_C))
		{
			return (FALSE);
		}

		dol = LockDosList(LDF_VOLUMES | LDF_READ);

		while (dol = NextDosEntry(dol, LDF_VOLUMES | LDF_READ))
		{
			if (dol->dol_Task)
			{
				struct InfoData info;

				if (DoPkt(dol->dol_Task, ACTION_DISK_INFO, 
					MKBADDR(&info), 0, 0, 0, 0))
				{
					if (info.id_DiskState == ID_VALIDATING)
					{
						busy = TRUE;
						break;
					}
				}
			}
		}

		UnLockDosList(LDF_VOLUMES | LDF_READ);

		if (!busy)
		{
			return (TRUE);
		}

		Delay(50);
	}
}

/*****************************************************************************
 *
 * IsCompatible()
 * TRUE when "name" is one of the strings of the "compatible" property.
 *
 *****************************************************************************/

STATIC BOOL IsCompatible(APTR key, CONST_STRPTR name)
{
	APTR prop = DT_FindProperty(key, "compatible");
	CONST_STRPTR s = prop ? (CONST_STRPTR)DT_GetPropValue(prop) : NULL;
	LONG left = prop ? (LONG)DT_GetPropLen(prop) : 0;

	while (s != NULL && left > 0)
	{
		LONG len = strlen(s) + 1;

		if (strcmp(s, name) == 0)
		{
			return (TRUE);
		}

		s += len;
		left -= len;
	}

	return (FALSE);
}

/*****************************************************************************
 *
 * Cells()
 * A one cell property such as #address-cells, 1 without it.
 *
 *****************************************************************************/

STATIC ULONG Cells(APTR key, CONST_STRPTR name)
{
	APTR prop = DT_FindProperty(key, name);

	if (prop != NULL && DT_GetPropLen(prop) >= 4)
	{
		return (*(const ULONG *)DT_GetPropValue(prop));
	}

	return (1);
}

/*****************************************************************************
 *
 * FindWatchdog()
 * The m68k address of the power management block that holds the watchdog,
 * or 0 when the DeviceTree does not give it. Nothing is assumed:
 *
 * 1. The block is the node /aliases/watchdog points to, when it is one of
 *    the BCM2835 family ones (same registers on the BCM2711 and BCM2712).
 *    Its "reg" is an address on the bus of its parent, the soc node.
 *
 * 2. The "ranges" of the soc node turn it into a CPU address. On a Pi 3 or
 *    a Pi 4 Emu68 patched them: that address is the m68k one.
 *
 * 3. On the Pi 5 family the CPU address is above 4 GB, and Emu68 lists the
 *    windows it maps for the m68k in /emu68/bcm2712-mmio (CPU address in two
 *    cells, m68k address, size). An Emu68 that has neither gives nothing:
 *    the board is then not rebooted from here.
 *
 *****************************************************************************/

STATIC ULONG FindWatchdog(VOID)
{
	ULONG result = 0;
	APTR aliases, root, node = NULL;

	if (aliases = DT_OpenKey("/aliases"))
	{
		APTR prop = DT_FindProperty(aliases, "watchdog");

		if (prop != NULL)
		{
			node = DT_OpenKey((CONST_STRPTR)DT_GetPropValue(prop));
		}

		DT_CloseKey(aliases);
	}

	if (node == NULL)
	{
		return (0);
	}

	root = DT_OpenKey("/");

	if (root != NULL && (IsCompatible(node, "brcm,bcm2835-pm-wdt") ||
		IsCompatible(node, "brcm,bcm2835-pm") ||
		IsCompatible(node, "brcm,bcm2711-pm") ||
		IsCompatible(node, "brcm,bcm2712-pm")))
	{
		APTR soc      = DT_GetParent(node);
		APTR p_reg    = DT_FindProperty(node, "reg");
		APTR p_ranges = soc ? DT_FindProperty(soc, "ranges") : NULL;

		if (p_reg != NULL && p_ranges != NULL)
		{
			ULONG bus_cells  = Cells(soc, "#address-cells");
			ULONG size_cells = Cells(soc, "#size-cells");
			ULONG cpu_cells  = Cells(root, "#address-cells");
			ULONG entry      = bus_cells + cpu_cells + size_cells;
			const ULONG * reg = (const ULONG *)DT_GetPropValue(p_reg);
			const ULONG * r   = (const ULONG *)DT_GetPropValue(p_ranges);
			ULONG count = 0, i;
			ULONG bus = 0;

			if (bus_cells >= 1 && bus_cells <= 2 && cpu_cells >= 1 && cpu_cells <= 2 &&
				size_cells >= 1 && DT_GetPropLen(p_reg) >= 4 * bus_cells)
			{
				bus   = reg[bus_cells - 1];
				count = DT_GetPropLen(p_ranges) / (4 * entry);
			}

			for (i = 0; i < count && result == 0; i++, r += entry)
			{
				ULONG range_bus  = r[bus_cells - 1];
				ULONG range_size = r[entry - 1];
				ULONG cpu_hi, cpu_lo;

				if (bus < range_bus || bus - range_bus >= range_size)
				{
					continue;
				}

				cpu_lo = r[bus_cells + cpu_cells - 1] + (bus - range_bus);
				cpu_hi = (cpu_cells == 2) ? r[bus_cells] : 0;

				if (cpu_lo < r[bus_cells + cpu_cells - 1])
				{
					cpu_hi++;
				}

				if (cpu_hi == 0)
				{
					/* Pi 3, Pi 4: the ranges hold the m68k address */
					result = cpu_lo;
				}
				else
				{
					/* Pi 5 family: the window of Emu68 that holds it */
					APTR mmio = DT_OpenKey("/emu68/bcm2712-mmio");

					if (mmio != NULL)
					{
						APTR w_prop = NULL;

						while (result == 0 && (w_prop = DT_GetProperty(mmio, w_prop)))
						{
							const ULONG * w = (const ULONG *)DT_GetPropValue(w_prop);

							if (DT_GetPropLen(w_prop) == 16 && w[0] == cpu_hi &&
								cpu_lo >= w[1] && cpu_lo - w[1] < w[3])
							{
								result = cpu_lo - w[1] + w[2];
							}
						}

						DT_CloseKey(mmio);
					}
				}
			}
		}
	}

	if (root != NULL)
	{
		DT_CloseKey(root);
	}

	DT_CloseKey(node);

	return (result);
}

/*****************************************************************************
 *
 * Emu68Reboot()
 * pm: the m68k address of the power management block (FindWatchdog()).
 *
 *****************************************************************************/

STATIC VOID Emu68Reboot(BOOL kill, ULONG pm)
{
	ULONG rsts;
	
	/* Disable AmigaOS interrupts */
	Disable();
	
	/* Clear AmigaOS ExecBase address */
	if (kill != FALSE)
	{
		*((volatile ULONG *)(0x00000004)) = NULL;
	}
	
	/* RPi-Watchdog mechanism */
	rsts = asm_le32(*PM_RSTS(pm)) & ~0xfffffaaa;
	*PM_RSTS(pm) = asm_le32(PM_WDOG_MAGIC | rsts);
	*PM_WDOG(pm) = asm_le32(PM_WDOG_MAGIC | 10);
	*PM_RSTC(pm) = asm_le32(PM_WDOG_MAGIC | PM_RSTC_FULLRST);
	
	/* Infinite loop */
	for (;;);
}

/*****************************************************************************
 *
 * PartitionCommand()
 * PARTITION, BOOTABLE, SETPRIORITY, CHECK, VERBOSE, FORCE.
 * Shows or changes the boot settings of one partition in the RDB. The change
 * is written at once, and this never reboots: the reboot is a command of its
 * own (DISKFLUSH, COLDREBOOT...), so that the sequence is up to the script.
 *
 *****************************************************************************/

STATIC ULONG PartitionCommand(const LONG * opts)
{
	struct BootChange change;
	struct BootDev * bd;
	LONG err;

	change.bc_Bootable = -1;
	change.bc_HasPri   = FALSE;
	change.bc_BootPri  = 0;

	if (opts[OPT_PARTITION] == NULL)
	{
		PutStr("BOOTABLE, SETPRIORITY, CHECK, VERBOSE and FORCE need PARTITION.\n");
		return (RETURN_FAIL);
	}

	if (opts[OPT_DELAY] != NULL || opts[OPT_DISKFLUSH] != NULL ||
		opts[OPT_KILLEXEC] != NULL || opts[OPT_COLDREBOOT] != NULL)
	{
		PutStr("PARTITION never reboots: DELAY, DISKFLUSH, KILLEXEC and "
			"COLDREBOOT cannot be used with it.\n");
		return (RETURN_FAIL);
	}

	if (opts[OPT_BOOTABLE] != NULL)
	{
		change.bc_Bootable = *(LONG *)opts[OPT_BOOTABLE];

		if (change.bc_Bootable != 0 && change.bc_Bootable != 1)
		{
			PutStr("BOOTABLE must be 0 or 1.\n");
			return (RETURN_FAIL);
		}
	}

	if (opts[OPT_SETPRIORITY] != NULL)
	{
		change.bc_HasPri  = TRUE;
		change.bc_BootPri = *(LONG *)opts[OPT_SETPRIORITY];

		if (change.bc_BootPri < BD_MINPRI || change.bc_BootPri > BD_MAXPRI)
		{
			Printf("SETPRIORITY must be between %ld and %ld.\n",
				(LONG)BD_MINPRI, (LONG)BD_MAXPRI);
			return (RETURN_FAIL);
		}
	}

	err = BD_Prepare((CONST_STRPTR)opts[OPT_PARTITION], &change,
		(BOOL)(opts[OPT_VERBOSE] != NULL), (BOOL)(opts[OPT_FORCE] != NULL), &bd);

	if (err != BDERR_OK)
	{
		if (err == BDERR_BREAK)
		{
			return (RETURN_FAIL);
		}

		return (RETURN_ERROR);
	}

	if (opts[OPT_CHECK] != NULL)
	{
		if (BD_HasChange(bd))
		{
			PutStr("\nDry run: nothing was written.\n");
		}
	}
	else
	{
		err = BD_Commit(bd);
	}

	BD_Close(bd);

	if (err != BDERR_OK)
	{
		return (RETURN_FAIL);
	}

	return (RETURN_OK);
}

/*****************************************************************************
 * 
 * Entry point
 * 
 *****************************************************************************/

ULONG main(ULONG argc, STRPTR * argv)
{
	ULONG rc;
	LONG opts[OPT_COUNT];
	struct RDArgs * rdargs;
	
	opts[OPT_DELAY     ] = 0L;
	opts[OPT_DISKFLUSH ] = 0L;
	opts[OPT_KILLEXEC  ] = 0L;
	opts[OPT_COLDREBOOT] = 0L;
	opts[OPT_PARTITION ] = 0L;
	opts[OPT_BOOTABLE  ] = 0L;
	opts[OPT_SETPRIORITY] = 0L;
	opts[OPT_CHECK     ] = 0L;
	opts[OPT_VERBOSE   ] = 0L;
	opts[OPT_FORCE     ] = 0L;
	opts[OPT_HELP      ] = 0L;
	
	if (rdargs = (struct RDArgs *)ReadArgs(TEMPLATE, opts, NULL))
	{
		rc = RETURN_OK;
		
		if (opts[OPT_HELP] != NULL)
		{
			Help();
		}
		else if (opts[OPT_PARTITION] != NULL || opts[OPT_BOOTABLE] != NULL ||
			opts[OPT_SETPRIORITY] != NULL || opts[OPT_CHECK] != NULL ||
			opts[OPT_VERBOSE] != NULL || opts[OPT_FORCE] != NULL)
		{
			rc = PartitionCommand(opts);
		}
		else
		{
			ULONG seconds = 1;

			/* DELAY */
			if (opts[OPT_DELAY] != NULL)
			{
				seconds = *(ULONG *)opts[OPT_DELAY];

				if (seconds < 1)
				{
					seconds = 1;
				}
			}

			Delay(seconds * 50);

			/* DISKFLUSH */
			if (opts[OPT_DISKFLUSH] != NULL)
			{
				FlushPendingDiskWrites();
			}

			/* Wait for any ongoing drive write/validation to finish. */
			if (WaitForDiskActivity())
			{
				/* Force a genuine cold-boot hardware reinit on the
				** next reset, on real Gayle-equipped Amiga. */
				*GARY_COLDBOOT_REG |= GARY_COLDBOOT_BIT;

				/* COLDREBOOT */
				if (opts[OPT_COLDREBOOT] != NULL)
				{
					ColdReboot();
				}

				/* EMU68REBOOT */
				if (DeviceTreeBase = (struct Library *)OpenResource(DEVICETREE_NAME))
				{
					ULONG pm = FindWatchdog();

					if (pm != 0)
					{
						Emu68Reboot((BOOL)(opts[OPT_KILLEXEC] != NULL), pm);
					}
					else
					{
						PutStr("The watchdog of this board was not found in the DeviceTree: not rebooted.\n");
						rc = RETURN_ERROR;
					}
				}
				else
				{
					Printf("Cant open " DEVICETREE_NAME "!\n");
					rc = RETURN_ERROR;
				}
			}
			else
			{
				PutStr("Aborted, reboot cancelled.\n");
				rc = RETURN_FAIL;
			}
		}
		
		FreeArgs(rdargs);
	}
	else
	{
		PutStr("Bad argument, use HELP for more information.\n");
		rc = RETURN_FAIL;
	}
	
	return (rc);
}

/*****************************************************************************
 * 
 * END OF FILE
 * 
 *****************************************************************************/
