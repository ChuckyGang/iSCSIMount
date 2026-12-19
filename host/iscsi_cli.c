/* iscsi-cli: Linux test driver for the portable core.
 *
 *   iscsi-cli discover HOST[:PORT]
 *   iscsi-cli [target options] info
 *   iscsi-cli [target options] read LBA COUNT OUTFILE
 *   iscsi-cli [target options] write LBA INFILE
 *   iscsi-cli [target options] stress SECONDS     (random write+readback)
 *   iscsi-cli [target options] idle SECONDS       (poll like the device does when idle)
 *   iscsi-cli conf FILE UNIT                       (print the parsed unit)
 *
 * target options: -h HOST[:PORT] -t IQN [-l LUN] [-U USER -S SECRET]
 *                 [-i INITIATOR] [-T TIMEOUT] [-R RECONNECT] [-x MAXXFER] [-d LEVEL]
 *                 or -c CONFIGFILE -u UNIT
 */
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "isc_conf.h"
#include "isc_scsi.h"
#include "net_posix.h"

static u8 scratch[16384];

static void on_sig(int sig) { (void)sig; posix_abort_flag = 1; }

static void print_target(void *ud, const char *t, const char *a)
{
	(void)ud;
	printf("%s %s\n", t, a);
}

static char *slurp(const char *path, size_t *len)
{
	FILE *f = fopen(path, "rb");
	char *b;
	long n;
	if (!f) return NULL;
	fseek(f, 0, SEEK_END);
	n = ftell(f);
	fseek(f, 0, SEEK_SET);
	b = malloc((size_t)n + 1);
	if (fread(b, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(b); return NULL; }
	fclose(f);
	b[n] = 0;
	*len = (size_t)n;
	return b;
}

static u32 rnd32(void)
{
	static u32 x = 0x12345678;
	x ^= x << 13; x ^= x >> 17; x ^= x << 5;
	return x;
}

int main(int argc, char **argv)
{
	isc_config cfg;
	isc_session s;
	isc_disk d;
	int i, rc;
	const char *conf = NULL;
	u32 unit = 0;

	signal(SIGINT, on_sig);
	signal(SIGPIPE, SIG_IGN);
	isc_config_defaults(&cfg);

	for (i = 1; i < argc && argv[i][0] == '-' && argv[i][1] && !argv[i][2] && i + 1 < argc; i += 2) {
		const char *v = argv[i + 1];
		switch (argv[i][1]) {
		case 'h': {
			const char *c = strchr(v, ':');
			if (c) { snprintf(cfg.host, sizeof(cfg.host), "%.*s", (int)(c - v), v); cfg.port = (u32)atoi(c + 1); }
			else snprintf(cfg.host, sizeof(cfg.host), "%s", v);
			break;
		}
		case 't': snprintf(cfg.target, sizeof(cfg.target), "%s", v); break;
		case 'l': cfg.lun = (u32)atoi(v); break;
		case 'U': snprintf(cfg.chap_user, sizeof(cfg.chap_user), "%s", v); break;
		case 'S': snprintf(cfg.chap_secret, sizeof(cfg.chap_secret), "%s", v); break;
		case 'i': snprintf(cfg.initiator, sizeof(cfg.initiator), "%s", v); break;
		case 'T': cfg.cmd_timeout = (u32)atoi(v); break;
		case 'R': cfg.reconnect = (u32)atoi(v); break;
		case 'x': cfg.max_xfer = (u32)atoi(v); break;
		case 'd': cfg.debug = (u32)atoi(v); break;
		case 'c': conf = v; break;
		case 'u': unit = (u32)atoi(v); break;
		default: fprintf(stderr, "unknown option %s\n", argv[i]); return 20;
		}
	}
	if (i >= argc) { fprintf(stderr, "usage: see iscsi_cli.c\n"); return 20; }

	if (!strcmp(argv[i], "conf") && i + 2 < argc) {
		size_t len;
		char *t = slurp(argv[i + 1], &len), err[100];
		isc_config c;
		if (!t) return 20;
		rc = isc_conf_unit(t, (u32)len, (u32)atoi(argv[i + 2]), &c, err, sizeof(err));
		if (rc != 1) { printf("error: %s\n", err); return 10; }
		printf("initiator=%s host=%s port=%u target=%s lun=%u user=%s secret=%s timeout=%u reconnect=%u maxxfer=%u debug=%u\n",
		       c.initiator, c.host, c.port, c.target, c.lun, c.chap_user, c.chap_secret,
		       c.cmd_timeout, c.reconnect, c.max_xfer, c.debug);
		return 0;
	}

	if (conf) {
		size_t len;
		char *t = slurp(conf, &len), err[100];
		if (!t) { fprintf(stderr, "cannot read %s\n", conf); return 20; }
		if (isc_conf_unit(t, (u32)len, unit, &cfg, err, sizeof(err)) != 1) {
			fprintf(stderr, "%s\n", err);
			return 20;
		}
		free(t);
	}

	isc_init(&s, &cfg, &posix_io, NULL, scratch, sizeof(scratch), 0x1000 + unit);

	if (!strcmp(argv[i], "discover") && i + 1 < argc) {
		const char *v = argv[i + 1], *c = strchr(v, ':');
		if (c) { snprintf(cfg.host, sizeof(cfg.host), "%.*s", (int)(c - v), v); cfg.port = (u32)atoi(c + 1); }
		else snprintf(cfg.host, sizeof(cfg.host), "%s", v);
		rc = isc_discover(&s, print_target, NULL);
		if (rc) { fprintf(stderr, "discover: %s: %s\n", isc_strerror(rc), s.err); return 10; }
		return 0;
	}

	rc = isc_login(&s);
	if (rc) { fprintf(stderr, "login: %s: %s\n", isc_strerror(rc), s.err); return 10; }
	rc = isc_probe(&s, &d);
	if (rc) { fprintf(stderr, "probe: %s: %s\n", isc_strerror(rc), s.err); return 10; }

	if (!strcmp(argv[i], "info")) {
		printf("vendor=%s product=%s rev=%s type=%u removable=%d wp=%d block=%u blocks=%llu\n",
		       d.vendor, d.product, d.revision, d.devtype, d.removable, d.write_protected,
		       d.block_size, (unsigned long long)d.blocks);
	} else if (!strcmp(argv[i], "read") && i + 3 < argc) {
		u64 lba = strtoull(argv[i + 1], NULL, 0);
		u32 cnt = (u32)strtoul(argv[i + 2], NULL, 0);
		u8 *buf = malloc((size_t)cnt * d.block_size);
		FILE *f;
		rc = isc_read(&s, &d, lba, cnt, buf);
		if (rc) { fprintf(stderr, "read: %s: %s\n", isc_strerror(rc), s.err); return 10; }
		f = fopen(argv[i + 3], "wb");
		fwrite(buf, d.block_size, cnt, f);
		fclose(f);
	} else if (!strcmp(argv[i], "write") && i + 2 < argc) {
		u64 lba = strtoull(argv[i + 1], NULL, 0);
		size_t len;
		char *buf = slurp(argv[i + 2], &len);
		if (!buf || len % d.block_size) { fprintf(stderr, "input must be whole blocks\n"); return 20; }
		rc = isc_write(&s, &d, lba, (u32)(len / d.block_size), (u8 *)buf);
		if (rc) { fprintf(stderr, "write: %s: %s\n", isc_strerror(rc), s.err); return 10; }
		rc = isc_sync(&s, &d);
		if (rc) { fprintf(stderr, "sync: %s: %s\n", isc_strerror(rc), s.err); return 10; }
	} else if (!strcmp(argv[i], "stress") && i + 1 < argc) {
		time_t end = time(NULL) + atoi(argv[i + 1]);
		u32 maxblk = 1024 * 1024 / d.block_size, ops = 0;
		u8 *w = malloc(1024 * 1024), *r = malloc(1024 * 1024);
		while (time(NULL) < end && !posix_abort_flag) {
			u32 cnt = 1 + rnd32() % maxblk, k;
			u64 lba;
			if (cnt > d.blocks) cnt = (u32)d.blocks;
			lba = rnd32() % (d.blocks - cnt + 1);
			for (k = 0; k < cnt * d.block_size; k++) w[k] = (u8)rnd32();
			if ((rc = isc_write(&s, &d, lba, cnt, w))) { fprintf(stderr, "stress write: %s: %s\n", isc_strerror(rc), s.err); return 10; }
			memset(r, 0xAA, (size_t)cnt * d.block_size);
			if ((rc = isc_read(&s, &d, lba, cnt, r))) { fprintf(stderr, "stress read: %s: %s\n", isc_strerror(rc), s.err); return 10; }
			if (memcmp(w, r, (size_t)cnt * d.block_size)) { fprintf(stderr, "MISMATCH at lba %llu cnt %u\n", (unsigned long long)lba, cnt); return 10; }
			ops++;
		}
		printf("stress ok: %u ops, %u reconnects\n", ops, s.reconnects);
	} else if (!strcmp(argv[i], "idle") && i + 1 < argc) {
		time_t end = time(NULL) + atoi(argv[i + 1]);
		u8 blk[4096];
		while (time(NULL) < end && !posix_abort_flag) {
			struct pollfd pfd;
			if (!s.up) break;
			pfd.fd = (int)s.sock; pfd.events = POLLIN;
			if (poll(&pfd, 1, 200) == 1) isc_poll(&s);
		}
		rc = isc_read(&s, &d, 0, 1, blk);
		if (rc) { fprintf(stderr, "read after idle: %s: %s\n", isc_strerror(rc), s.err); return 10; }
		printf("idle ok, up=%d reconnects=%u\n", s.up, s.reconnects);
	} else {
		fprintf(stderr, "unknown command %s\n", argv[i]);
		return 20;
	}
	isc_logout(&s);
	return 0;
}
