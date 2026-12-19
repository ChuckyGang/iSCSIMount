/* Config file (DEVS:iSCSI.config on the Amiga):
 *
 *   # global defaults, apply to all units below
 *   INITIATOR=iqn.2026-12.nu.thegang:a3000
 *   UNIT=0 HOST=192.168.1.10 TARGET=iqn.2003-01.org.linux-iscsi.nas:amiga LUN=0
 *   UNIT=1 HOST=nas:3260 TARGET=iqn... USER=amiga SECRET="my chap secret"
 *
 * Keys: UNIT HOST PORT TARGET LUN USER SECRET INITIATOR TIMEOUT RECONNECT
 *       MAXTRANSFER DEBUG MOUNT (YES/NO: mounted by "iSCSIMount MOUNTALL"). Values may be "quoted". # or ; starts a comment.
 */
#ifndef ISC_CONF_H
#define ISC_CONF_H

#include "isc_session.h"

#define ISC_CONF_NAME "DEVS:iSCSI.config"

/* Fill *out for unit; returns 1 found, 0 no such unit, -1 syntax error (err). */
int isc_conf_unit(const char *text, u32 len, u32 unit, isc_config *out, char *err, u32 errsize);

/* Calls cb for every UNIT line (config already merged with globals). */
typedef void (*isc_conf_cb)(void *ud, u32 unit, const isc_config *cfg);
int isc_conf_each(const char *text, u32 len, isc_conf_cb cb, void *ud);

/* Global INITIATOR= value (or the built-in default). */
void isc_conf_initiator(const char *text, u32 len, char *out, u32 size);

/* Rewrite text with unit's line replaced (cfg != NULL) or removed (cfg == NULL),
 * and the global INITIATOR line set if initiator != NULL. Returns new length,
 * or -1 if it does not fit in outsize. */
int isc_conf_update(const char *text, u32 len, u32 unit, const isc_config *cfg,
                    const char *initiator, char *out, u32 outsize);

/* Lowest unit number not used in text. */
u32 isc_conf_free_unit(const char *text, u32 len);

#endif
