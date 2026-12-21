# **Emu68Reboot** version 1.2.0

## **NAME**

```
	EMU68REBOOT - Reboots your Amiga.
```

## **FORMAT**

```
	EMU68REBOOT [<DELAY seconds>] [DISKFLUSH] [KILLEXEC] [COLDREBOOT] [HELP]
	EMU68REBOOT PARTITION <partition> [BOOTABLE 0|1] [SETPRIORITY <priority>] [CHECK] [VERBOSE] [FORCE]
```

## **TEMPLATE**

```
	DELAY/N,DISKFLUSH/S,KILLEXEC/S,COLDREBOOT/S,
	PARTITION/K,BOOTABLE/K/N,SETPRIORITY/K/N,CHECK/S,VERBOSE/S,FORCE/S,HELP/S
```

## **PATH**

```
	C:EMU68REBOOT
```

## **PREAMBULE**

```
	EMU68REBOOT is an AmigaOS CLI command for PiStorm/Emu68 setups. Unlike a
	plain AmigaOS reboot, it fully reboots the Raspberry Pi host running
	Emu68 -- reloading its firmware and re-reading the SD card's boot
	configuration -- instead of only resetting the emulated Amiga side.
	It requires the Emu68 JIT baremetal emulator to work properly, unless
	the COLDREBOOT option is used.
```

## **FUNCTION**

```
	EMU68REBOOT can be used in scripts to fully reboot an Amiga fitted with a
	PiStorm accelerator card. Alternatively, if asked, it can perform a
	standard AmigaOS reboot instead, through Exec's ColdReboot() function.

	By default this is a very low-level operation: it tells the Raspberry Pi
	to reboot by forcing its firmware to reinitialize the hardware.

	It is particularly useful after updating the Emu68/PiStorm firmware, or
	after editing configuration files on the Raspberry Pi's primary BOOT
	partition.

	Just like the AmigaOS REBOOT command (V45+), it waits for any ongoing
	drive write operation to finish before rebooting, to avoid file system
	validation issues. As with the real REBOOT command, this wait has no
	timeout: it polls once a second for as long as any volume still reports
	itself as validating, and can only be interrupted with CTRL_C, which
	cancels the reboot entirely.

	The DELAY option inserts an extra pause, in seconds, before that
	disk-activity wait begins.

	The DISKFLUSH option asks every mounted volume to write back any pending
	cached modifications (e.g. delayed writes on file systems such as PFS or
	SFS) before the disk-activity wait begins. This is a best-effort
	operation: failures on individual volumes are silently ignored.

	The KILLEXEC option clears the ExecBase pointer before rebooting the RPi.

	Just like the official REBOOT command, it also sets the Gary/Gayle-
	compatible "coldboot" hardware flag (bit 7 of $DE0002) right before
	rebooting, forcing a genuine cold hardware reinit on the next boot on
	real A600/A1200/CD32 machines. On any other model (A500/A1000/A2000/
	CDTV), this is a harmless no-op, since none of them decode that address.

	The COLDREBOOT option performs a standard AmigaOS reboot instead of a
	Raspberry Pi reboot.

	If no option is given, the command reboots the Raspberry Pi.

	The HELP option displays a short help text.

	The PARTITION option names a partition (a device name such as DH1, or a
	volume name such as OSBK:) and shows its boot settings in the Rigid Disk
	Block (RDB): every partition of the RDB, and the boot order. The
	partition is identified by its cylinder range, not by its name. It never
	reboots, and it cannot be combined with DELAY, DISKFLUSH, KILLEXEC or
	COLDREBOOT: rebooting is a separate command, so that a script decides
	the sequence. Several partitions can stay bootable, the highest
	SETPRIORITY boots first and the others are the fallback.

	BOOTABLE 1 makes the partition bootable, BOOTABLE 0 not bootable.
	SETPRIORITY sets its boot priority (-128 to 127); it only matters for a
	bootable partition. Both can be given at once. The change is written at
	once: only one PartitionBlock is ever written, and only its Bootable flag
	and its BootPri change. The RDB is fully validated first (IDs, sizes,
	checksums, bounded partition chain). The block is read again right before
	the write (it must be unchanged since it was validated), the medium must
	not be write protected, CMD_UPDATE is sent after the write, the block is
	read back and compared, and if anything differs the original is written
	back and verified. If that fails too the command says so: do not reboot.

	It refuses to go on if the RDB is damaged, if the partition is NoMount,
	if its environment has no BootPri slot, or if BOOTABLE 0 would leave no
	bootable partition in the RDB. A BootPri equal to another bootable
	partition's only gets a warning, the order between them is not defined.
	A partition that would become the first one to boot is also refused if it
	has no S/Startup-Sequence or no C/Emu68Reboot, since a system that cannot
	switch back leaves you without a way out if you have no screen on the
	video port; FORCE skips that check.

	CHECK is a dry run: it shows the plan and the checks, and writes nothing.
	VERBOSE also lists every partition of the RDB with a change. Boot devices
	outside this RDB (e.g. a PCMCIA card) are not part of the displayed boot
	order.
```

## **RETURN CODES**

```
	FAIL    (20) Bad argument, the disk-activity wait cancelled with CTRL_C,
	             or the RDB write failed
	ERROR   (10) Can't open devicetree.resource, the watchdog of the board
	             is not in the DeviceTree (nothing is written, no reboot),
	             or PARTITION refused
	             (unknown partition, damaged RDB, failed safety check;
	             nothing was written)
	SUCCESS (0)  No error
```

## **EXAMPLES**

```
	1> C:EMU68REBOOT
```

Waits for disk activity to finish, then reboots the Raspberry Pi.

```
	1> C:EMU68REBOOT DELAY 5
```

Waits 5 seconds, then for disk activity to finish, then reboots the Raspberry Pi.

```
	1> C:EMU68REBOOT DISKFLUSH
```

Flushes pending file system writes, then waits for disk activity to finish,
then reboots the Raspberry Pi.

```
	1> C:EMU68REBOOT KILLEXEC
```

Clears ExecBase, then reboots the Raspberry Pi.

```
	1> C:EMU68REBOOT COLDREBOOT
```

Waits for disk activity to finish, then performs a standard AmigaOS reboot.

```
	1> C:EMU68REBOOT PARTITION DH1
```

Shows the RDB, DH1 marked, and the boot order. Nothing is written.

```
	1> C:EMU68REBOOT PARTITION DH1 BOOTABLE 1 SETPRIORITY 1 CHECK
```

Shows what would change, writes nothing.

```
	1> C:EMU68REBOOT PARTITION DH0 SETPRIORITY 1
	1> C:EMU68REBOOT PARTITION DH1 SETPRIORITY 2
	1> C:EMU68REBOOT DISKFLUSH COLDREBOOT
```

Both partitions stay bootable: DH1 now has the higher priority, then the
machine reboots on it.

```
	1> C:EMU68REBOOT HELP
	Emu68Reboot 1.1 (9.9.2026) [SAS/C 6.59] Philippe CARPENTIER
	DELAY/N,DISKFLUSH/S,KILLEXEC/S,COLDREBOOT/S,HELP/S

	DELAY      : Delay in seconds, before waiting for disk activity
	DISKFLUSH  : Flush pending file system writes before waiting for disk activity
	KILLEXEC   : Kill ExecBase before rebooting
	COLDREBOOT : AmigaOS standard reboot
	HELP       : Print this help
```

## **SEE ALSO**

```
	REBOOT, EMU68INFO HARDRESET
```
