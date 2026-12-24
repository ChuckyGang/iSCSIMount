/* Platform layer under iSCSIMount: src/tool/plat_amiga.c on the Amiga,
 * host/plat_host.c on Linux (where "mounting" is recorded in a state file
 * so the tests can check it). Everything above it is portable. */
#ifndef PLAT_H
#define PLAT_H

#include "isc_session.h"
#include "rdb.h"

/* Network context for the core (Amiga: opens bsdsocket.library for this
 * task). NULL + err when there is no TCP/IP stack. */
void *plat_net_new(char *err, u32 errsz);
void  plat_net_free(void *ctx);
const isc_io *plat_io(void);
/* Set while a long operation runs so Stop / Ctrl-C can break it. */
void  plat_net_set_abort(void *ctx, volatile s32 *flag);

/* Config file text. Missing file = OK with *len 0. */
int   plat_conf_load(char *buf, u32 size, u32 *len, char *err, u32 errsz);
int   plat_conf_save(const char *buf, u32 len, char *err, u32 errsz);
const char *plat_conf_name(void);

/* Block access to a configured unit (Amiga: through iscsi.device, which
 * also proves the device can open it). */
void *plat_unit_open(u32 unit, char *err, u32 errsz);
void  plat_unit_geometry(void *h, u32 *block_size, u64 *blocks);
int   plat_unit_read(void *h, u32 lba, u32 count, u8 *buf);
void  plat_unit_close(void *h);

/* Mount one partition of unit as DOS device; name in/out (may be changed
 * when taken). Loads the filesystem from the RDB when the system has none
 * for the DosType. */
int   plat_mount(u32 unit, const rdb_info *rdb, const rdb_part *p, char *name, u32 namesz,
                 char *err, u32 errsz);
/* DOS devices on unit: count, names "DH5: DH6:" into names. */
int   plat_mounted(u32 unit, char *names, u32 size);
/* Unmount every DOS device on unit. */
int   plat_unmount(u32 unit, char *err, u32 errsz);
/* Short connection state of a unit that is in use ("", if unknown). */
void  plat_unit_state(u32 unit, char *out, u32 size);

void *plat_alloc(u32 size);       /* zeroed */
void  plat_free(void *p);
void  plat_puts(const char *s);
u32   plat_random(void);
int   plat_break(void);           /* Ctrl-C pressed (CLI) */
void  plat_sleep(u32 seconds);    /* returns early on Ctrl-C */
int   plat_startup_installed(void);   /* is iSCSIStartup in WBStartup? */

#endif
