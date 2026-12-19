/* iSCSIMount logic shared by the window and the command line. */
#ifndef TOOL_H
#define TOOL_H

#include "isc_session.h"
#include "isc_scsi.h"

#define TOOL_MAX_LUNS  32
#define TOOL_MAX_UNITS 32

typedef struct tool_lun {
	char target[ISC_NAME_MAX];
	char host[ISC_HOST_MAX];
	u32  port;
	u32  lun;
	int  ok;                 /* 0: could not be opened, see note */
	char vendor[9], product[17];
	u32  block_size;
	u64  blocks;
	int  write_protected;
	int  unit;               /* configured unit for it, or -1 */
	char note[120];
} tool_lun;

typedef struct tool_unit {
	u32  unit;
	isc_config cfg;
	int  mounted;            /* DOS devices on it */
	char names[80];          /* "DH5: DH6:" */
	char state[60];
} tool_unit;

typedef void (*tool_progress)(void *ud, const char *msg);

/* Discovery on portal, then log in to every target to list its LUNs. */
int  tool_scan(const char *host, u32 port, const char *user, const char *secret,
               tool_lun *out, int max, int *count, tool_progress cb, void *ud,
               volatile s32 *abort_flag, char *err, u32 errsz);

/* Units from the config file (also fills mount state). */
int  tool_units(tool_unit *out, int max, int *count, char *err, u32 errsz);

/* Add (or update) a unit for this LUN. *unit = its number. */
int  tool_add_unit(const tool_lun *l, const char *user, const char *secret, int automount,
                   u32 *unit, char *err, u32 errsz);
int  tool_remove_unit(u32 unit, char *err, u32 errsz);
int  tool_set_automount(u32 unit, int on, char *err, u32 errsz);

/* This Amiga's iSCSI name; generated (and saved on the next change) if the
 * config has none. */
void tool_initiator(char *out, u32 size);
int  tool_set_initiator(const char *name, char *err, u32 errsz);

/* Mount the partitions of unit (RDB), or the whole disk if it holds a
 * filesystem without RDB. msg: what happened, for the user. */
int  tool_mount(u32 unit, char *msg, u32 msgsz);
int  tool_unmount(u32 unit, char *msg, u32 msgsz);
/* Mount every unit with MOUNT=YES that is not mounted yet. */
int  tool_mount_all(tool_progress cb, void *ud);

/* "1.2 GB" */
void tool_size_text(u64 blocks, u32 bs, char *out, u32 size);

#endif
