/* plat.h on Linux, for the tests and the Linux window.
 *
 * Config file: $ISCSI_CONF (default ./iSCSI.config).
 * Units are opened with the core directly (no device).
 * "Mounting" appends "unit name dostype lowcyl highcyl fs-source" lines to
 * $ISCSI_MOUNTS (default ./iscsi-mounts.txt). Like on the Amiga, DOS\x
 * types are always available; any other DosType needs a filesystem with
 * code in the RDB. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>

#include "isc_conf.h"
#include "isc_scsi.h"
#include "net_posix.h"
#include "plat.h"

static const char *conf_path(void)
{
	const char *e = getenv("ISCSI_CONF");
	return e ? e : "iSCSI.config";
}

static const char *mounts_path(void)
{
	const char *e = getenv("ISCSI_MOUNTS");
	return e ? e : "iscsi-mounts.txt";
}

const char *plat_conf_name(void) { return conf_path(); }

void *plat_net_new(char *err, u32 errsz)
{
	(void)err; (void)errsz;
	return (void *)1;   /* posix_io keeps no per-task state */
}
void plat_net_free(void *ctx) { (void)ctx; }
const isc_io *plat_io(void) { return &posix_io; }
void plat_net_set_abort(void *ctx, volatile s32 *flag) { (void)ctx; (void)flag; }

int plat_conf_load(char *buf, u32 size, u32 *len, char *err, u32 errsz)
{
	FILE *f = fopen(conf_path(), "rb");
	*len = 0;
	if (!f) return 0;
	*len = (u32)fread(buf, 1, size, f);
	fclose(f);
	(void)err; (void)errsz;
	return 0;
}

int plat_conf_save(const char *buf, u32 len, char *err, u32 errsz)
{
	FILE *f = fopen(conf_path(), "wb");
	if (!f || fwrite(buf, 1, len, f) != len) {
		isc_snprintf(err, errsz, "cannot write %s", conf_path());
		if (f) fclose(f);
		return -1;
	}
	fclose(f);
	return 0;
}

/* ---------------------------------------------------------------- units */

typedef struct hunit {
	isc_config cfg;
	isc_session s;
	isc_disk d;
	u8 scratch[16384];
} hunit;

void *plat_unit_open(u32 unit, char *err, u32 errsz)
{
	hunit *h = calloc(1, sizeof(*h));
	char text[16384];
	u32 len;
	int rc;
	if (!h) return NULL;
	plat_conf_load(text, sizeof(text) - 1, &len, err, errsz);
	text[len] = 0;
	if (isc_conf_unit(text, len, unit, &h->cfg, err, errsz) != 1) { free(h); return NULL; }
	isc_init(&h->s, &h->cfg, &posix_io, NULL, h->scratch, sizeof(h->scratch), 0x5000 + unit);
	rc = isc_login(&h->s);
	if (rc == ISC_OK) rc = isc_probe(&h->s, &h->d);
	if (rc != ISC_OK) {
		isc_snprintf(err, errsz, "%s", h->s.err[0] ? h->s.err : isc_strerror(rc));
		isc_drop(&h->s);
		free(h);
		return NULL;
	}
	return h;
}

void plat_unit_geometry(void *p, u32 *bs, u64 *blocks)
{
	hunit *h = p;
	*bs = h->d.block_size;
	*blocks = h->d.blocks;
}

int plat_unit_read(void *p, u32 lba, u32 count, u8 *buf)
{
	hunit *h = p;
	return isc_read(&h->s, &h->d, lba, count, buf) ? -1 : 0;
}

void plat_unit_close(void *p)
{
	hunit *h = p;
	isc_logout(&h->s);
	free(h);
}

/* --------------------------------------------------------------- mounts */

static int name_taken(const char *name)
{
	FILE *f = fopen(mounts_path(), "r");
	char line[256], n[64];
	unsigned u;
	int taken = 0;
	if (!f) return 0;
	while (fgets(line, sizeof(line), f))
		if (sscanf(line, "%u %63s", &u, n) == 2 && !strcasecmp(n, name)) taken = 1;
	fclose(f);
	return taken;
}

int plat_mount(u32 unit, const rdb_info *rdb, const rdb_part *p, char *name, u32 namesz,
               char *err, u32 errsz)
{
	u32 dt = p->env[16];
	const char *src = "system";
	char dts[16];
	FILE *f;
	int i;
	if ((dt & 0xFFFFFF00u) != 0x444F5300u) {
		src = NULL;
		for (i = 0; i < rdb->nfs; i++)
			if (rdb->fs[i].dostype == dt && rdb->fs[i].code_size) src = "rdb";
		if (!src) {
			rdb_dostype_text(dt, dts, sizeof(dts));
			isc_snprintf(err, errsz, "no filesystem for %s on this system or in the RDB", dts);
			return -1;
		}
	}
	if (name_taken(name)) {
		char alt[40];
		for (i = 1; i < 10; i++) {
			isc_snprintf(alt, sizeof(alt), "%s_%d", p->name, i);
			if (!name_taken(alt)) break;
		}
		isc_strlcpy(name, alt, namesz);
	}
	f = fopen(mounts_path(), "a");
	if (!f) { isc_snprintf(err, errsz, "cannot write %s", mounts_path()); return -1; }
	rdb_dostype_text(dt, dts, sizeof(dts));
	fprintf(f, "%u %s %s %u %u %s\n", unit, name, dts, p->env[9], p->env[10], src);
	fclose(f);
	return 0;
}

int plat_mounted(u32 unit, char *names, u32 size)
{
	FILE *f = fopen(mounts_path(), "r");
	char line[256], n[64];
	unsigned u;
	int c = 0;
	names[0] = 0;
	if (!f) return 0;
	while (fgets(line, sizeof(line), f)) {
		if (sscanf(line, "%u %63s", &u, n) == 2 && u == unit) {
			if (c) isc_strlcat(names, " ", size);
			isc_strlcat(names, n, size);
			isc_strlcat(names, ":", size);
			c++;
		}
	}
	fclose(f);
	return c;
}

int plat_unmount(u32 unit, char *err, u32 errsz)
{
	FILE *f = fopen(mounts_path(), "r");
	char *keep = NULL, line[256];
	size_t kl = 0;
	unsigned u;
	if (!f) return 0;
	while (fgets(line, sizeof(line), f)) {
		if (sscanf(line, "%u", &u) == 1 && u == unit) continue;
		keep = realloc(keep, kl + strlen(line) + 1);
		memcpy(keep + kl, line, strlen(line) + 1);
		kl += strlen(line);
	}
	fclose(f);
	f = fopen(mounts_path(), "w");
	if (!f) { isc_snprintf(err, errsz, "cannot write %s", mounts_path()); free(keep); return -1; }
	if (keep) fputs(keep, f);
	fclose(f);
	free(keep);
	return 0;
}

/* Made-up numbers for a mounted unit, so the tests can check the sums. */
int plat_unit_info(u32 unit, plat_info *i)
{
	char names[80];
	if (!plat_mounted(unit, names, sizeof(names))) return 0;
	memset(i, 0, sizeof(*i));
	i->connected = !getenv("ISCSI_FAKE_LOST");
	i->reconnects = 2;
	strcpy(i->vendor, "PYTGT");
	strcpy(i->product, "TESTDISK");
	strcpy(i->revision, "1.0");
	i->block_size = 512;
	i->blocks = 131072;
	i->stats = 1;
	i->connected_secs = 3725;
	i->heard_secs = 4;
	i->tick_freq = 709379;
	i->reads = 1000;
	i->writes = 10;
	i->read_bytes = 6ull << 30;               /* 6 GB in 1000 s */
	i->read_ticks = 709379ull * 1000;
	i->write_bytes = 1 << 20;                 /* 1 MB in 2 s */
	i->write_ticks = 709379ull * 2;
	i->max_ticks = 709379 / 4;
	return 1;
}

u32 plat_timer_start(void) { return 0; }
void plat_timer_again(u32 seconds) { (void)seconds; }
void plat_timer_stop(void) { }

void *plat_alloc(u32 size) { return calloc(1, size ? size : 1); }
void plat_free(void *p) { free(p); }
void plat_puts(const char *s) { fputs(s, stdout); fflush(stdout); }

u32 plat_random(void)
{
	u32 v = (u32)time(NULL) ^ ((u32)getpid() << 16);
	int fd = open("/dev/urandom", O_RDONLY);
	if (fd >= 0) { if (read(fd, &v, sizeof(v)) != sizeof(v)) v ^= 0x5a5a5a5a; close(fd); }
	return v;
}

int plat_break(void) { return posix_abort_flag; }

void plat_sleep(u32 seconds)
{
	while (seconds-- && !posix_abort_flag) sleep(1);
}

int plat_startup_installed(void) { return 1; }
