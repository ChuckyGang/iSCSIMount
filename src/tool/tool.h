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

#define TOOL_LINK_OFF  0     /* nobody uses the unit: no connection */
#define TOOL_LINK_ON   1
#define TOOL_LINK_LOST 2     /* in use, but the connection is down */

typedef struct tool_unit {
	u32  unit;
	isc_config cfg;
	int  mounted;            /* DOS devices on it */
	char names[80];          /* "DH5: DH6:" */
	int  link;               /* TOOL_LINK_* */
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

/* Everything there is to tell about a unit, as lines "label", "text". */
enum { TI_NAS, TI_TARGET, TI_DISK, TI_VOLUMES, TI_STATE, TI_READ, TI_WRITTEN, TI_NOW, TI_RESPONSE,
       TI_ERRORS, TI_LINES };
typedef struct tool_info {
	char text[TI_LINES][120];
	int  link;
	int  nas;                /* last probe: 0 not done, 1 answers, 2 does not */
	/* previous sample, for TI_NOW */
	int  have_prev;
	u32  prev_ms;
	u64  prev_read, prev_write;
} tool_info;
/* Zero *t before the first call; call again for fresh numbers. probe: also
 * try whether the NAS answers (takes up to 3 seconds). */
int  tool_unit_info(u32 unit, tool_info *t, int probe, char *err, u32 errsz);
/* TOOL_LINK_* now, without a login. */
int  tool_link(u32 unit);
/* Read speed test (reads only): sequential for up to 5 s, then single
 * blocks all over the disk. */
int  tool_speed_test(u32 unit, char *msg, u32 msgsz);

/* Mount the MOUNT=YES units as soon as their NAS answers (iSCSIStartup and
 * MOUNTALL WAIT). Every unit is mounted once: one that the user unmounts
 * later is left alone. */
typedef struct tool_auto_unit {
	u32  unit;
	char host[ISC_HOST_MAX];
	u32  port;
	int  waiting;            /* not dealt with yet */
	int  hold;               /* steps to skip after a failed mount */
	char err[200];           /* why the last mount failed, "" = NAS not reached */
} tool_auto_unit;

typedef struct tool_auto {
	int n;
	tool_auto_unit u[TOOL_MAX_UNITS];
} tool_auto;

/* Collect the units to mount. Returns how many, -1 = config error. */
int  tool_auto_init(tool_auto *a, char *err, u32 errsz);
/* One quiet round: try each NAS, mount what can be reached. cb hears only
 * about mounts, failed ones included. Returns how many still wait. */
int  tool_auto_step(tool_auto *a, tool_progress cb, void *ud);

/* "1.2 GB" */
void tool_size_text(u64 blocks, u32 bs, char *out, u32 size);

#endif
