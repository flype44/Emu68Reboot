/*
 * ChangeBootPri
 */

#include <exec/memory.h>
#include <devices/trackdisk.h>
#include <devices/hardblocks.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/filehandler.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/utility.h>
#include <stdio.h>
#include <string.h>

static const char vers[] = "$VER: ChangeBootPri 1.0";

#define TEMPLATE "PARTITION/A,BOOTPRI/N,FLAGS/K/N,BOOT/S,NOBOOT/S,MOUNT/S,NOMOUNT/S," \
                 "DOSTYPE/K,QUIET/S,NEWNAME/K,MASK/K,MAXTRANSFER/K,MEM=BUFMEMTYPE/K," \
                 "DEVICE/K,UNIT/K/N"
enum { A_PART, A_BOOTPRI, A_FLAGS, A_BOOT, A_NOBOOT, A_MOUNT, A_NOMOUNT, A_DOSTYPE,
       A_QUIET, A_NEWNAME, A_MASK, A_MAXTRANSFER, A_BUFMEMTYPE, A_DEVICE, A_UNIT, A_NUM };

/* $0764 : copie + majuscules, retire un ':' final */
static long copy_devname(char *dst, const char *src);
/* $079e : FindDosEntry ; si volume -> Lock("vol:") -> fl_Task->mp_SigTask->ln_Name ;
 *         si assign -> dol_Task->mp_SigTask->ln_Name ; refait FindDosEntry(LDF_DEVICES) */
static struct DosList *find_device(struct DosList *dl, const char *name, ULONG flags);
static struct IOExtTD *open_dev(const char *name, ULONG unit, ULONG flags); /* $0938 */
static void close_dev(struct IOExtTD *io);                                   /* $099a */
static LONG do_io(struct IOExtTD *io, APTR buf, ULONG off_lo, ULONG off_hi,
                  ULONG len, UWORD cmd);   /* $09c8 : io_Actual = off_hi (style TD64) */
static const char *ioerr_string(LONG err);                                    /* $0a90 */
static void bstr2cstr(char *dst, const UBYTE *bstr);                          /* $0170 */
static void cstr2bstr(UBYTE *bstr, const char *src);                          /* $01a0 */

int main(void)
{
    LONG  args[A_NUM] = {0};
    struct RDArgs *rda;
    char  partname[20], name[32];
    char *device = NULL;
    ULONG unit = 0, devflags = 0, blocksize = 512;
    BOOL  found = FALSE;

    if (!(rda = ReadArgs(TEMPLATE, args, NULL))) {
        PrintFault(IoErr(), NULL);
        return 0;
    }

    copy_devname(partname, (char *)args[A_PART]);

    if (args[A_DEVICE] || args[A_UNIT]) {
        if (args[A_DEVICE] && args[A_UNIT]) {
            device = (char *)args[A_DEVICE];
            unit   = *(LONG *)args[A_UNIT];
        } else
            Printf("both device and unit are required\n");
    } else {
        struct DosList *dl = LockDosList(LDF_READ|LDF_DEVICES|LDF_VOLUMES|LDF_ASSIGNS);
        dl = find_device(dl, partname, LDF_DEVICES|LDF_VOLUMES|LDF_ASSIGNS);
        if (dl) {
            struct FileSysStartupMsg *fssm = BADDR(dl->dol_misc.dol_handler.dol_Startup);
            struct DosEnvec *env = BADDR(fssm->fssm_Environ);
            bstr2cstr(partname, BADDR(dl->dol_Name));     /* nom canonique */
            blocksize = env->de_SizeBlock << 2;
            if (!blocksize) blocksize = 512;
            device   = (char *)BADDR(fssm->fssm_Device) + 1;
            unit     = fssm->fssm_Unit;
            devflags = fssm->fssm_Flags;
        }
        UnLockDosList(LDF_READ|LDF_DEVICES|LDF_VOLUMES|LDF_ASSIGNS);
        if (!dl) Printf("unknown device %s:\n", partname);
    }

    if (device) {
        ULONG *buf = AllocVec(blocksize, 0);
        if (!buf) {
            PrintFault(ERROR_NO_FREE_STORE, NULL);
        } else {
            struct IOExtTD *io = open_dev(device, unit, devflags);
            if (!io) {
                Printf("cannot open %s unit %ld\n", device, unit);
            } else {
                LONG err = 0, blk;
                buf[0] = 0;
                /* recherche du RDSK : blocs 0..16 (inclus) */
                for (blk = 0; blk <= 16 && !err && buf[0] != IDNAME_RIGIDDISK; blk++)
                    err = do_io(io, buf, blk * blocksize, 0, blocksize, CMD_READ);

                if (err)
                    Printf("Error reading block %ld: %ld%s\n", blk, err, ioerr_string(err));
                else if (blk > 16)
                    Printf("RDB not found\n");
                else {
                    blk = ((struct RigidDiskBlock *)buf)->rdb_PartitionList;
                    while (!err && blk != -1) {
                        struct PartitionBlock *pb = (struct PartitionBlock *)buf;
                        err = do_io(io, buf, blk * blocksize, 0, blocksize, CMD_READ);
                        if (err) {
                            Printf("Error reading block %ld: %ld%s\n", blk, err, ioerr_string(err));
                        } else if (pb->pb_ID != IDNAME_PARTITION) {
                            Printf("Block %ld is no partition block\n", blk);
                            blk = -1;
                        } else {
                            bstr2cstr(name, pb->pb_DriveName);
                            if (Stricmp(name, partname) != 0) {
                                blk = pb->pb_Next;
                                continue;
                            }
                            found = TRUE;
                            {
                                BOOL changed = FALSE;
                                ULONG *e = pb->pb_Environment;
                                if (args[A_BOOTPRI])     { e[DE_BOOTPRI] = *(LONG *)args[A_BOOTPRI]; changed = TRUE; }
                                if (args[A_DOSTYPE])     { sscanf((char *)args[A_DOSTYPE], "%lx", &e[DE_DOSTYPE]); changed = TRUE; }
                                if (args[A_MASK])        { sscanf((char *)args[A_MASK], "%lx", &e[DE_MASK]); changed = TRUE; }
                                if (args[A_MAXTRANSFER]) { sscanf((char *)args[A_MAXTRANSFER], "%lx", &e[DE_MAXTRANSFER]); changed = TRUE; }
                                if (args[A_BUFMEMTYPE])  { sscanf((char *)args[A_BUFMEMTYPE], "%lx", &e[DE_BUFMEMTYPE]); changed = TRUE; }
                                if (args[A_FLAGS])       { pb->pb_Flags = *(LONG *)args[A_FLAGS]; changed = TRUE; }
                                if (args[A_BOOT])        { pb->pb_Flags |=  PBFF_BOOTABLE; changed = TRUE; }
                                if (args[A_NOBOOT])      { pb->pb_Flags &= ~PBFF_BOOTABLE; changed = TRUE; }
                                if (args[A_MOUNT])       { pb->pb_Flags &= ~PBFF_NOMOUNT;  changed = TRUE; }
                                if (args[A_NOMOUNT])     { pb->pb_Flags |=  PBFF_NOMOUNT;  changed = TRUE; }
                                if (args[A_NEWNAME])     { cstr2bstr(pb->pb_DriveName, (char *)args[A_NEWNAME]); changed = TRUE; }

                                if (changed) {
                                    LONG sum = 0, i, n = pb->pb_SummedLongs;
                                    pb->pb_ChkSum = 0;
                                    for (i = 0; i < n; i++) sum -= ((LONG *)pb)[i];
                                    pb->pb_ChkSum = sum;
                                    /* NB : pas de CMD_UPDATE après l'écriture */
                                    err = do_io(io, buf, blk * blocksize, 0, blocksize, CMD_WRITE);
                                    if (err)
                                        Printf("Error writing block %ld: %ld%s\n", blk, err, ioerr_string(err));
                                }
                            }
                            if (!args[A_QUIET]) {
                                bstr2cstr(name, pb->pb_DriveName);
                                Printf("%s:\n", name);
                                Printf("  Device      = %s\n", device);
                                Printf("  Unit        = %ld\n", unit);
                                Printf(pb->pb_Flags & PBFF_BOOTABLE ? "  Bootable\n" : "  Not Bootable\n");
                                Printf(pb->pb_Flags & PBFF_NOMOUNT  ? "  No AutoMount\n" : "  AutoMount\n");
                                Printf("  BootPri     = %ld\n",    pb->pb_Environment[DE_BOOTPRI]);
                                Printf("  DosType     = 0x%08lx\n", pb->pb_Environment[DE_DOSTYPE]);
                                Printf("  Mask        = 0x%lx\n",  pb->pb_Environment[DE_MASK]);
                                Printf("  MaxTransfer = 0x%lx\n",  pb->pb_Environment[DE_MAXTRANSFER]);
                                Printf("  BufMemType  = 0x%lx\n",  pb->pb_Environment[DE_BUFMEMTYPE]);
                            }
                            blk = -1;
                        }
                    }
                    if (!err && !found)
                        Printf("partition not found\n");
                }
                close_dev(io);
            }
            FreeVec(buf);
        }
    }
    FreeArgs(rda);
    return 0;
}