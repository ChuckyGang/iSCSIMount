/* Rigid Disk Block reader (read only): partitions and filesystems of an
 * iSCSI LUN, so iSCSIMount can mount them. Portable (Amiga + Linux). */
#ifndef RDB_H
#define RDB_H

#include "isc_types.h"

#define RDB_MAX_PARTS 16
#define RDB_MAX_FS    8
#define RDB_ENV_MAX   20

typedef struct rdb_part {
	char name[32];          /* drive name, e.g. "DH0" */
	u32  flags;             /* bit 0 bootable, bit 1 no automount */
	u32  devflags;
	u32  env[RDB_ENV_MAX];  /* DosEnvec longwords, env[0] = de_TableSize */
	u32  envlen;            /* longwords present */
} rdb_part;

typedef struct rdb_fs {
	u32  dostype;
	u32  version;
	u32  patchflags;
	u32  type, task, lock, handler, stacksize;
	s32  priority;
	u32  startup, globalvec;
	u8  *code;              /* LSEG data (hunk file), allocated by the caller's alloc */
	u32  code_size;
} rdb_fs;

typedef struct rdb_info {
	int  found;
	u32  rdb_block;
	u32  cylinders, sectors, heads;
	int  nparts;
	rdb_part parts[RDB_MAX_PARTS];
	int  nfs;
	rdb_fs fs[RDB_MAX_FS];
	char boot_dostype_text[12];   /* if no RDB: what block 0 looks like, e.g. "DOS\\3" */
	u32  boot_dostype;
} rdb_info;

/* Read count blocks at lba (block size bs) into buf. 0 = ok. */
typedef int (*rdb_read_fn)(void *ud, u32 lba, u32 count, u8 *buf);
typedef void *(*rdb_alloc_fn)(u32 size);

/* bs = device block size. buf must be at least bs bytes. load_code: also
 * read LSEG filesystem code (needs alloc). Returns 0 ok (found or not),
 * -1 on read error. */
int rdb_read(rdb_read_fn rd, void *ud, u32 bs, u8 *buf, int load_code, rdb_alloc_fn alloc, rdb_info *out);

/* "DOS\3"-style text of a DosType. */
void rdb_dostype_text(u32 dostype, char *out, u32 size);

/* Envec index names (dos/filehandler.h) */
#define RDE_TABLESIZE 0
#define RDE_SIZEBLOCK 1
#define RDE_NUMHEADS 3
#define RDE_SECSPERBLK 4
#define RDE_BLKSPERTRACK 5
#define RDE_RESERVEDBLKS 6
#define RDE_LOWCYL 9
#define RDE_UPPERCYL 10
#define RDE_NUMBUFFERS 11
#define RDE_BUFMEMTYPE 12
#define RDE_MAXTRANSFER 13
#define RDE_MASK 14
#define RDE_BOOTPRI 15
#define RDE_DOSTYPE 16

#endif
