/* SCSI block helpers on top of an iSCSI session. */
#ifndef ISC_SCSI_H
#define ISC_SCSI_H

#include "isc_session.h"

#define ISC_ERR_SCSI -9   /* command finished with a non-GOOD SCSI status */

typedef struct isc_disk {
	u32  block_size;
	u64  blocks;
	int  write_protected;
	int  removable;
	u8   devtype;          /* INQUIRY peripheral device type (0 = disk) */
	char vendor[9];
	char product[17];
	char revision[5];
	/* last failure */
	u8   status;
	u8   sense[32];
	u16  sense_len;
} isc_disk;

/* INQUIRY + READ CAPACITY + write-protect check. */
int  isc_probe(isc_session *s, isc_disk *d);
/* count blocks at lba. Split into cfg->max_xfer sized commands. */
int  isc_read(isc_session *s, isc_disk *d, u64 lba, u32 count, u8 *buf);
int  isc_write(isc_session *s, isc_disk *d, u64 lba, u32 count, const u8 *buf);
int  isc_sync(isc_session *s, isc_disk *d);
/* "MEDIUM ERROR (11/00)" style text for logs. */
void isc_sense_text(const u8 *sense, u32 len, char *out, u32 size);
/* Sense key, or -1 if none. */
int  isc_sense_key(const u8 *sense, u32 len);

#endif
