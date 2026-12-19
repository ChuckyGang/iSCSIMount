#include "isc_scsi.h"

int isc_sense_key(const u8 *sense, u32 len)
{
	if (len < 2) return -1;
	if ((sense[0] & 0x7f) == 0x72 || (sense[0] & 0x7f) == 0x73) return sense[1] & 0x0f;
	if (len < 3) return -1;
	return sense[2] & 0x0f;
}

void isc_sense_text(const u8 *sense, u32 len, char *out, u32 size)
{
	static const char *const keys[16] = {
		"NO SENSE", "RECOVERED ERROR", "NOT READY", "MEDIUM ERROR", "HARDWARE ERROR",
		"ILLEGAL REQUEST", "UNIT ATTENTION", "DATA PROTECT", "BLANK CHECK", "VENDOR SPECIFIC",
		"COPY ABORTED", "ABORTED COMMAND", "EQUAL", "VOLUME OVERFLOW", "MISCOMPARE", "COMPLETED"
	};
	int key = isc_sense_key(sense, len);
	u8 asc = 0, ascq = 0;
	if (key < 0) { isc_strlcpy(out, "no sense data", size); return; }
	if ((sense[0] & 0x7f) >= 0x72) { if (len > 3) { asc = sense[2]; ascq = sense[3]; } }
	else if (len > 13) { asc = sense[12]; ascq = sense[13]; }
	isc_snprintf(out, size, "%s (%02x/%02x)", keys[key], asc, ascq);
}

static void cmd_init(isc_cmd *c, isc_disk *d, u8 dir, u8 *buf, u32 len)
{
	isc_memset(c, 0, sizeof(*c));
	c->dir = dir;
	c->data = buf;
	c->len = len;
	c->sense = d->sense;
	c->sense_max = sizeof(d->sense);
}

static int run(isc_session *s, isc_disk *d, isc_cmd *c)
{
	int rc = isc_command(s, c);
	d->status = c->status;
	d->sense_len = c->sense_len;
	if (rc != ISC_OK) return rc;
	if (c->status != 0) {
		char t[48];
		isc_sense_text(d->sense, d->sense_len, t, sizeof(t));
		isc_snprintf(s->err, sizeof(s->err), "SCSI command 0x%02x failed: status 0x%02x, %s",
		             c->cdb[0], c->status, t);
		isc_logf(s, ISC_LOG_INFO, "%s", s->err);
		return ISC_ERR_SCSI;
	}
	return ISC_OK;
}

static void copy_trim(char *dst, const u8 *src, u32 n)
{
	u32 i;
	for (i = 0; i < n; i++) dst[i] = (src[i] >= 32 && src[i] < 127) ? (char)src[i] : ' ';
	dst[n] = 0;
	while (n && dst[n - 1] == ' ') dst[--n] = 0;
}

int isc_probe(isc_session *s, isc_disk *d)
{
	isc_cmd c;
	u8 buf[64];
	int rc, i;

	isc_memset(d, 0, sizeof(*d));

	/* TEST UNIT READY a few times: clears power-on unit attentions and
	 * waits out "becoming ready". */
	for (i = 0; i < 5; i++) {
		cmd_init(&c, d, ISC_DIR_NONE, NULL, 0);
		c.cdblen = 6;
		rc = run(s, d, &c);
		if (rc == ISC_OK) break;
		if (rc != ISC_ERR_SCSI) return rc;
		if (s->io->sleep_ms(s->ctx, 500)) return ISC_ERR_ABORT;
	}

	cmd_init(&c, d, ISC_DIR_READ, buf, 36);
	c.cdblen = 6;
	c.cdb[0] = 0x12;
	c.cdb[4] = 36;
	if ((rc = run(s, d, &c)) != ISC_OK) return rc;
	if (c.actual < 32) return ISC_ERR_PROTO;
	d->devtype = buf[0] & 0x1f;
	d->removable = (buf[1] & 0x80) != 0;
	copy_trim(d->vendor, buf + 8, 8);
	copy_trim(d->product, buf + 16, 16);
	copy_trim(d->revision, buf + 32, c.actual >= 36 ? 4 : 0);
	if ((buf[0] >> 5) == 3) {
		isc_strlcpy(s->err, "LUN not present on this target", sizeof(s->err));
		return ISC_ERR_NOTFOUND;
	}

	cmd_init(&c, d, ISC_DIR_READ, buf, 8);
	c.cdblen = 10;
	c.cdb[0] = 0x25;
	if ((rc = run(s, d, &c)) != ISC_OK) return rc;
	d->block_size = isc_get32(buf + 4);
	d->blocks = (u64)isc_get32(buf) + 1;
	if (isc_get32(buf) == 0xFFFFFFFFu) {
		cmd_init(&c, d, ISC_DIR_READ, buf, 32);
		c.cdblen = 16;
		c.cdb[0] = 0x9e;
		c.cdb[1] = 0x10;
		c.cdb[13] = 32;
		if ((rc = run(s, d, &c)) != ISC_OK) return rc;
		d->blocks = (((u64)isc_get32(buf) << 32) | isc_get32(buf + 4)) + 1;
		d->block_size = isc_get32(buf + 8);
	}
	if (d->block_size < 256 || d->block_size > 65536 || (d->block_size & (d->block_size - 1))) {
		isc_snprintf(s->err, sizeof(s->err), "unsupported block size %u", d->block_size);
		return ISC_ERR_PROTO;
	}

	/* MODE SENSE(6), header only: WP is bit 7 of the device-specific byte.
	 * Not every target implements it, so failure just means "writable". */
	cmd_init(&c, d, ISC_DIR_READ, buf, 4);
	c.cdblen = 6;
	c.cdb[0] = 0x1a;
	c.cdb[2] = 0x3f;
	c.cdb[4] = 4;
	if (run(s, d, &c) == ISC_OK && c.actual >= 3)
		d->write_protected = (buf[2] & 0x80) != 0;
	d->status = 0;
	d->sense_len = 0;
	return ISC_OK;
}

static int rw(isc_session *s, isc_disk *d, int write, u64 lba, u32 count, u8 *buf)
{
	u32 per = s->cfg->max_xfer / d->block_size;
	isc_cmd c;
	int rc;
	if (per == 0) per = 1;
	if (lba + count > d->blocks || lba + count < lba) {
		isc_snprintf(s->err, sizeof(s->err), "access past the end of the disk");
		return ISC_ERR_PARAM;
	}
	while (count) {
		u32 n = count < per ? count : per;
		cmd_init(&c, d, write ? ISC_DIR_WRITE : ISC_DIR_READ, buf, n * d->block_size);
		if ((lba + n) <= 0xFFFFFFFFull && n <= 0xFFFF) {
			c.cdblen = 10;
			c.cdb[0] = write ? 0x2a : 0x28;
			isc_put32(c.cdb + 2, (u32)lba);
			isc_put16(c.cdb + 7, (u16)n);
		} else {
			c.cdblen = 16;
			c.cdb[0] = write ? 0x8a : 0x88;
			isc_put32(c.cdb + 2, (u32)(lba >> 32));
			isc_put32(c.cdb + 6, (u32)lba);
			isc_put32(c.cdb + 10, n);
		}
		if ((rc = run(s, d, &c)) != ISC_OK) return rc;
		if (c.actual != c.len) {
			isc_snprintf(s->err, sizeof(s->err), "short transfer (%u of %u bytes)", c.actual, c.len);
			return ISC_ERR_PROTO;
		}
		lba += n;
		count -= n;
		buf += n * d->block_size;
	}
	return ISC_OK;
}

int isc_read(isc_session *s, isc_disk *d, u64 lba, u32 count, u8 *buf)
{
	return rw(s, d, 0, lba, count, buf);
}

int isc_write(isc_session *s, isc_disk *d, u64 lba, u32 count, const u8 *buf)
{
	return rw(s, d, 1, lba, count, (u8 *)buf);
}

int isc_sync(isc_session *s, isc_disk *d)
{
	isc_cmd c;
	int rc;
	cmd_init(&c, d, ISC_DIR_NONE, NULL, 0);
	c.cdblen = 10;
	c.cdb[0] = 0x35;
	rc = run(s, d, &c);
	if (rc == ISC_ERR_SCSI && isc_sense_key(d->sense, d->sense_len) == 5)
		return ISC_OK;              /* ILLEGAL REQUEST: no cache to flush */
	return rc;
}
