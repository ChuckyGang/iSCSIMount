/* iSCSIMount logic: scan a portal, keep the config file, mount units.
 * Portable; the platform specifics live behind plat.h. */
#include "tool.h"
#include "isc_conf.h"
#include "plat.h"
#include "rdb.h"

#define CONF_MAX 16384
#define DEFAULT_INITIATOR_PREFIX "iqn.2026-12.nu.thegang:amiga-"

/* ------------------------------------------------------------ helpers */

void tool_size_text(u64 blocks, u32 bs, char *out, u32 size)
{
	static const char *const units[] = { "KB", "MB", "GB", "TB", "PB" };
	u64 kb = blocks;
	u32 b, rem = 0, i = 0;
	/* kb = blocks * bs / 1024 using shifts only (no 64-bit division here). */
	for (b = bs; b > 1024; b >>= 1) kb <<= 1;
	for (b = bs; b < 1024; b <<= 1) kb >>= 1;
	while (kb >= 10240 && i < 4) {
		rem = (u32)(kb & 1023);
		kb >>= 10;
		i++;
	}
	if (i && kb < 100)
		isc_snprintf(out, size, "%u.%u %s", (u32)kb, (rem * 10) >> 10, units[i]);
	else
		isc_snprintf(out, size, "%u %s", (u32)kb, units[i]);
}

static char *conf_read(u32 *len, char *err, u32 errsz)
{
	char *buf = (char *)plat_alloc(CONF_MAX);
	if (!buf) { isc_strlcpy(err, "out of memory", errsz); return NULL; }
	if (plat_conf_load(buf, CONF_MAX - 1, len, err, errsz)) { plat_free(buf); return NULL; }
	buf[*len] = 0;
	return buf;
}

/* Rewrite the config with unit set to cfg (or removed if cfg NULL). */
static int conf_write_unit(u32 unit, const isc_config *cfg, const char *initiator, char *err, u32 errsz)
{
	u32 len;
	char *in = conf_read(&len, err, errsz), *out;
	int n, rc = -1;
	char ini[ISC_NAME_MAX];
	if (!in) return -1;
	out = (char *)plat_alloc(CONF_MAX);
	if (!out) { plat_free(in); isc_strlcpy(err, "out of memory", errsz); return -1; }
	/* Make sure a generated initiator name gets written down once. */
	if (!initiator) {
		tool_initiator(ini, sizeof(ini));
		initiator = ini;
	}
	n = isc_conf_update(in, len, unit, cfg, initiator, out, CONF_MAX);
	if (n < 0) isc_strlcpy(err, "config file too big", errsz);
	else rc = plat_conf_save(out, (u32)n, err, errsz);
	plat_free(in);
	plat_free(out);
	return rc;
}

void tool_initiator(char *out, u32 size)
{
	static char generated[ISC_NAME_MAX];
	char err[80];
	u32 len;
	char *t = conf_read(&len, err, sizeof(err));
	int has = 0;
	if (t) {
		/* INITIATOR given explicitly? */
		const char *p = t;
		while (*p) {
			while (*p == ' ' || *p == '\t') p++;
			if (!isc_strncasecmp(p, "INITIATOR=", 10)) has = 1;
			while (*p && *p != '\n') p++;
			if (*p) p++;
		}
		if (has) isc_conf_initiator(t, len, out, size);
		plat_free(t);
	}
	if (has) return;
	if (!generated[0]) {
		/* Save it right away: the user puts this name in the NAS ACL, so
		 * it must be the same the next time. */
		isc_snprintf(generated, sizeof(generated), DEFAULT_INITIATOR_PREFIX "%06x", plat_random() & 0xFFFFFF);
		tool_set_initiator(generated, err, sizeof(err));
	}
	isc_strlcpy(out, generated, size);
}

int tool_set_initiator(const char *name, char *err, u32 errsz)
{
	u32 len;
	char *in, *out;
	int n, rc = -1;
	if (isc_strncasecmp(name, "iqn.", 4) && isc_strncasecmp(name, "eui.", 4)) {
		isc_strlcpy(err, "an iSCSI name starts with iqn. or eui.", errsz);
		return -1;
	}
	in = conf_read(&len, err, errsz);
	if (!in) return -1;
	out = (char *)plat_alloc(CONF_MAX);
	if (out) {
		n = isc_conf_update(in, len, 0xFFFFFFFFu, NULL, name, out, CONF_MAX);
		if (n < 0) isc_strlcpy(err, "config file too big", errsz);
		else rc = plat_conf_save(out, (u32)n, err, errsz);
		plat_free(out);
	}
	plat_free(in);
	return rc;
}

/* --------------------------------------------------------------- scan */

typedef struct scan_ctx {
	char names[TOOL_MAX_LUNS][ISC_NAME_MAX];
	int  n;
} scan_ctx;

static void scan_cb(void *ud, const char *target, const char *address)
{
	scan_ctx *c = (scan_ctx *)ud;
	int i;
	(void)address;
	for (i = 0; i < c->n; i++) if (!isc_strcmp(c->names[i], target)) return;
	if (c->n < TOOL_MAX_LUNS) isc_strlcpy(c->names[c->n++], target, ISC_NAME_MAX);
}

static int find_unit_for(const tool_lun *l)
{
	tool_unit *u = (tool_unit *)plat_alloc(sizeof(tool_unit) * TOOL_MAX_UNITS);
	int n = 0, i, r = -1;
	char err[80];
	if (!u) return -1;
	if (!tool_units(u, TOOL_MAX_UNITS, &n, err, sizeof(err))) {
		for (i = 0; i < n; i++)
			if (!isc_strcasecmp(u[i].cfg.host, l->host) && u[i].cfg.port == l->port &&
			    !isc_strcmp(u[i].cfg.target, l->target) && u[i].cfg.lun == l->lun) {
				r = (int)u[i].unit;
				break;
			}
	}
	plat_free(u);
	return r;
}

int tool_scan(const char *host, u32 port, const char *user, const char *secret,
              tool_lun *out, int max, int *count, tool_progress cb, void *ud,
              volatile s32 *abort_flag, char *err, u32 errsz)
{
	isc_config *cfg;
	isc_session *s;
	scan_ctx *sc;
	u8 *scratch;
	void *net;
	int rc, t, inited = 0;
	char msg[160];

	*count = 0;
	net = plat_net_new(err, errsz);
	if (!net) return -1;
	plat_net_set_abort(net, abort_flag);
	cfg = (isc_config *)plat_alloc(sizeof(*cfg));
	s = (isc_session *)plat_alloc(sizeof(*s));
	sc = (scan_ctx *)plat_alloc(sizeof(*sc));
	scratch = (u8 *)plat_alloc(16384);
	if (!cfg || !s || !sc || !scratch) {
		isc_strlcpy(err, "out of memory", errsz);
		rc = -1;
		goto out;
	}
	isc_config_defaults(cfg);
	tool_initiator(cfg->initiator, sizeof(cfg->initiator));
	isc_strlcpy(cfg->host, host, sizeof(cfg->host));
	cfg->port = port ? port : 3260;
	if (user) isc_strlcpy(cfg->chap_user, user, sizeof(cfg->chap_user));
	if (secret) isc_strlcpy(cfg->chap_secret, secret, sizeof(cfg->chap_secret));
	cfg->cmd_timeout = 10;
	cfg->reconnect = 1;          /* scanning: don't sit in reconnect loops */

	if (cb) { isc_snprintf(msg, sizeof(msg), "Asking %s for its targets...", host); cb(ud, msg); }
	isc_init(s, cfg, plat_io(), net, scratch, 16384, plat_random());
	inited = 1;
	rc = isc_discover(s, scan_cb, sc);
	if (rc != ISC_OK) {
		isc_snprintf(err, errsz, "%s", s->err[0] ? s->err : isc_strerror(rc));
		/* The NAS must know this Amiga's name: say which one it is. */
		if (rc == ISC_ERR_AUTH && isc_strncasecmp(err, "login refused: this initiator", 29) == 0)
			isc_snprintf(err, errsz, "The NAS does not allow this Amiga. Allow the initiator name %s on the NAS.",
			             cfg->initiator);
		rc = -1;
		goto out;
	}
	if (sc->n == 0) {
		isc_strlcpy(err, "the portal answered but offers no targets to this initiator", errsz);
		rc = -1;
		goto out;
	}

	for (t = 0; t < sc->n && *count < max; t++) {
		u8 lunbuf[8 + 8 * 16];
		u32 luns[16], nluns = 0, i;
		isc_cmd c;
		isc_disk d;

		if (abort_flag && *abort_flag) break;
		if (cb) { isc_snprintf(msg, sizeof(msg), "Opening %s...", sc->names[t]); cb(ud, msg); }
		isc_strlcpy(cfg->target, sc->names[t], sizeof(cfg->target));
		cfg->lun = 0;
		rc = isc_login(s);
		if (rc != ISC_OK) {
			tool_lun *l = &out[(*count)++];
			isc_memset(l, 0, sizeof(*l));
			isc_strlcpy(l->target, sc->names[t], sizeof(l->target));
			isc_strlcpy(l->host, cfg->host, sizeof(l->host));
			l->port = cfg->port;
			l->unit = -1;
			isc_strlcpy(l->note, s->err[0] ? s->err : isc_strerror(rc), sizeof(l->note));
			continue;
		}
		/* REPORT LUNS; targets that refuse it get LUN 0. */
		isc_memset(&c, 0, sizeof(c));
		c.cdblen = 12;
		c.cdb[0] = 0xa0;
		isc_put32(c.cdb + 6, sizeof(lunbuf));
		c.dir = ISC_DIR_READ;
		c.data = lunbuf;
		c.len = sizeof(lunbuf);
		if (isc_command(s, &c) == ISC_OK && c.status == 0 && c.actual >= 8) {
			u32 bytes = isc_get32(lunbuf);
			for (i = 0; i < bytes / 8 && 8 + i * 8 + 8 <= c.actual && nluns < 16; i++) {
				const u8 *e = lunbuf + 8 + i * 8;
				u32 v = ((e[0] & 0xc0) == 0x40) ? (((u32)(e[0] & 0x3f) << 8) | e[1]) : e[1];
				luns[nluns++] = v;
			}
		}
		if (!nluns) luns[nluns++] = 0;

		for (i = 0; i < nluns && *count < max; i++) {
			tool_lun *l = &out[(*count)++];
			isc_memset(l, 0, sizeof(*l));
			isc_strlcpy(l->target, sc->names[t], sizeof(l->target));
			isc_strlcpy(l->host, cfg->host, sizeof(l->host));
			l->port = cfg->port;
			l->lun = luns[i];
			cfg->lun = luns[i];
			rc = isc_probe(s, &d);
			if (rc == ISC_OK && d.devtype == 0) {
				l->ok = 1;
				isc_strlcpy(l->vendor, d.vendor, sizeof(l->vendor));
				isc_strlcpy(l->product, d.product, sizeof(l->product));
				l->block_size = d.block_size;
				l->blocks = d.blocks;
				l->write_protected = d.write_protected;
			} else if (rc == ISC_OK) {
				isc_snprintf(l->note, sizeof(l->note), "not a disk (device type %u)", d.devtype);
			} else {
				isc_strlcpy(l->note, s->err[0] ? s->err : isc_strerror(rc), sizeof(l->note));
			}
			l->unit = find_unit_for(l);
		}
		isc_logout(s);
	}
	rc = 0;
	if (cb) cb(ud, "");
out:
	if (inited) isc_drop(s);
	if (scratch) plat_free(scratch);
	if (sc) plat_free(sc);
	if (s) plat_free(s);
	if (cfg) plat_free(cfg);
	plat_net_free(net);
	return rc;
}

/* -------------------------------------------------------------- units */

typedef struct units_ctx { tool_unit *out; int max, n; } units_ctx;

static void units_cb(void *ud, u32 unit, const isc_config *cfg)
{
	units_ctx *c = (units_ctx *)ud;
	tool_unit *u;
	if (c->n >= c->max) return;
	u = &c->out[c->n++];
	isc_memset(u, 0, sizeof(*u));
	u->unit = unit;
	u->cfg = *cfg;
}

int tool_units(tool_unit *out, int max, int *count, char *err, u32 errsz)
{
	u32 len;
	char *t = conf_read(&len, err, errsz);
	units_ctx c;
	int i;
	*count = 0;
	if (!t) return -1;
	c.out = out; c.max = max; c.n = 0;
	if (isc_conf_each(t, len, units_cb, &c) < 0) {
		char e2[100];
		isc_config tmp;
		isc_conf_unit(t, len, 0xFFFFFFFFu, &tmp, e2, sizeof(e2));
		isc_snprintf(err, errsz, "%s: %s", plat_conf_name(), e2);
		plat_free(t);
		return -1;
	}
	plat_free(t);
	for (i = 0; i < c.n; i++) {
		out[i].mounted = plat_mounted(out[i].unit, out[i].names, sizeof(out[i].names));
		if (out[i].mounted) plat_unit_state(out[i].unit, out[i].state, sizeof(out[i].state));
	}
	*count = c.n;
	return 0;
}

int tool_add_unit(const tool_lun *l, const char *user, const char *secret, int automount,
                  u32 *unit, char *err, u32 errsz)
{
	isc_config cfg;
	int existing = find_unit_for(l);
	u32 len;
	char *t;

	isc_config_defaults(&cfg);
	isc_strlcpy(cfg.host, l->host, sizeof(cfg.host));
	cfg.port = l->port;
	isc_strlcpy(cfg.target, l->target, sizeof(cfg.target));
	cfg.lun = l->lun;
	if (user) isc_strlcpy(cfg.chap_user, user, sizeof(cfg.chap_user));
	if (secret) isc_strlcpy(cfg.chap_secret, secret, sizeof(cfg.chap_secret));
	cfg.automount = automount ? 1 : 0;

	if (existing >= 0) {
		*unit = (u32)existing;
	} else {
		t = conf_read(&len, err, errsz);
		if (!t) return -1;
		*unit = isc_conf_free_unit(t, len);
		plat_free(t);
	}
	return conf_write_unit(*unit, &cfg, NULL, err, errsz);
}

static int get_unit_cfg(u32 unit, isc_config *cfg, char *err, u32 errsz)
{
	u32 len;
	char *t = conf_read(&len, err, errsz);
	int r;
	if (!t) return -1;
	r = isc_conf_unit(t, len, unit, cfg, err, errsz);
	plat_free(t);
	return r == 1 ? 0 : -1;
}

int tool_remove_unit(u32 unit, char *err, u32 errsz)
{
	char names[80];
	if (plat_mounted(unit, names, sizeof(names))) {
		isc_snprintf(err, errsz, "unit %u is mounted (%s): unmount it first", unit, names);
		return -1;
	}
	return conf_write_unit(unit, NULL, NULL, err, errsz);
}

int tool_set_automount(u32 unit, int on, char *err, u32 errsz)
{
	isc_config cfg;
	if (get_unit_cfg(unit, &cfg, err, errsz)) return -1;
	cfg.automount = on ? 1 : 0;
	return conf_write_unit(unit, &cfg, NULL, err, errsz);
}

/* -------------------------------------------------------------- mount */

typedef struct rd_ctx { void *h; } rd_ctx;

static int rd_fn(void *ud, u32 lba, u32 count, u8 *buf)
{
	return plat_unit_read(((rd_ctx *)ud)->h, lba, count, buf);
}

static void *alloc_fn(u32 size) { return plat_alloc(size); }

static int fs_dostype(u32 t)
{
	u32 top = t & 0xFFFFFF00u;
	return top == 0x444F5300u /* DOS */ || top == 0x50465300u /* PFS */ ||
	       top == 0x53465300u /* SFS */ || top == 0x50445300u /* PDS */;
}

int tool_mount(u32 unit, char *msg, u32 msgsz)
{
	rdb_info *ri;
	u8 *buf;
	void *h;
	u32 bs;
	u64 blocks;
	int i, mounted = 0, failed = 0;
	char err[160], names[80];

	msg[0] = 0;
	if (plat_mounted(unit, names, sizeof(names))) {
		isc_snprintf(msg, msgsz, "Unit %u is already mounted as %s", unit, names);
		return 0;
	}
	h = plat_unit_open(unit, err, sizeof(err));
	if (!h) {
		isc_snprintf(msg, msgsz, "Cannot open unit %u: %s", unit, err);
		return -1;
	}
	plat_unit_geometry(h, &bs, &blocks);
	ri = (rdb_info *)plat_alloc(sizeof(*ri));
	buf = (u8 *)plat_alloc(bs < 512 ? 512 : bs);
	if (!ri || !buf) {
		isc_strlcpy(msg, "out of memory", msgsz);
		plat_unit_close(h);
		if (ri) plat_free(ri);
		if (buf) plat_free(buf);
		return -1;
	}
	{
		rd_ctx rc = { h };
		if (rdb_read(rd_fn, &rc, bs, buf, 1, alloc_fn, ri)) {
			isc_snprintf(msg, msgsz, "Unit %u: cannot read the disk", unit);
			failed = 1;
		}
	}
	/* h stays open until the handlers have opened the unit themselves: on
	 * the Amiga closing it now would end the session, and the first
	 * handler would have to log in all over again. */

	/* iSCSIStartup and the window can be at it at the same time: the other
	 * one may have mounted the unit while we were logging in. */
	if (!failed && plat_mounted(unit, names, sizeof(names))) {
		isc_snprintf(msg, msgsz, "Unit %u is already mounted as %s", unit, names);
		plat_unit_close(h);
		for (i = 0; i < ri->nfs; i++) if (ri->fs[i].code) plat_free(ri->fs[i].code);
		plat_free(ri);
		plat_free(buf);
		return 0;
	}

	if (!failed && ri->found) {
		for (i = 0; i < ri->nparts; i++) {
			rdb_part *p = &ri->parts[i];
			char name[32];
			if (p->flags & 2) continue;            /* NOMOUNT */
			isc_strlcpy(name, p->name, sizeof(name));
			if (plat_mount(unit, ri, p, name, sizeof(name), err, sizeof(err))) {
				u32 l = isc_strlen(msg);
				isc_snprintf(msg + l, msgsz - l, "%s%s: %s", l ? "; " : "", p->name, err);
				failed++;
			} else {
				u32 l = isc_strlen(msg);
				isc_snprintf(msg + l, msgsz - l, "%s%s:", l ? ", " : "Mounted ", name);
				mounted++;
			}
		}
		if (!ri->nparts)
			isc_snprintf(msg, msgsz, "Unit %u: no partitions yet", unit);
	} else if (!failed && fs_dostype(ri->boot_dostype)) {
		/* A filesystem on the bare disk, no RDB: mount it whole. */
		rdb_part *p = &ri->parts[0];
		char name[32];
		u32 cylsec = blocks >= 2016 ? 1008 : 1;
		isc_memset(p, 0, sizeof(*p));
		isc_snprintf(p->name, sizeof(p->name), "ISC%u", unit);
		p->envlen = 17;
		p->env[0] = 16;
		p->env[1] = bs / 4;
		p->env[3] = cylsec == 1008 ? 16 : 1;
		p->env[4] = 1;
		p->env[5] = cylsec == 1008 ? 63 : 1;
		p->env[6] = 2;
		p->env[9] = 0;
		p->env[10] = (blocks > 0xFFFFFFFFull ? 0xFFFFFFFFu : (u32)blocks) / cylsec - 1;
		p->env[11] = 30;
		p->env[12] = 0;
		p->env[13] = 0x00FFFFFF;
		p->env[14] = 0x7FFFFFFE;
		p->env[15] = 0;
		p->env[16] = ri->boot_dostype;
		isc_strlcpy(name, p->name, sizeof(name));
		if (plat_mount(unit, ri, p, name, sizeof(name), err, sizeof(err))) {
			isc_snprintf(msg, msgsz, "Unit %u (%s, no RDB): %s", unit, ri->boot_dostype_text, err);
			failed = 1;
		} else {
			isc_snprintf(msg, msgsz, "Mounted %s: (whole disk, %s)", name, ri->boot_dostype_text);
			mounted = 1;
		}
	} else if (!failed) {
		isc_snprintf(msg, msgsz, "Unit %u: no partitions yet", unit);
	}

	plat_unit_close(h);
	for (i = 0; i < ri->nfs; i++) if (ri->fs[i].code) plat_free(ri->fs[i].code);
	plat_free(ri);
	plat_free(buf);
	/* A blank disk is no error: there is just nothing to mount yet. */
	if (!mounted && !failed) return 0;
	return failed ? (mounted ? 1 : -1) : 0;
}

int tool_unmount(u32 unit, char *msg, u32 msgsz)
{
	char names[80], err[120];
	if (!plat_mounted(unit, names, sizeof(names))) {
		isc_snprintf(msg, msgsz, "Unit %u is not mounted", unit);
		return 0;
	}
	if (plat_unmount(unit, err, sizeof(err))) {
		isc_snprintf(msg, msgsz, "Unit %u: %s", unit, err);
		return -1;
	}
	isc_snprintf(msg, msgsz, "Unmounted %s", names);
	return 0;
}

int tool_mount_all(tool_progress cb, void *ud)
{
	tool_unit *u = (tool_unit *)plat_alloc(sizeof(tool_unit) * TOOL_MAX_UNITS);
	int n = 0, i, bad = 0;
	char msg[200], err[120];
	if (!u) return -1;
	if (tool_units(u, TOOL_MAX_UNITS, &n, err, sizeof(err))) {
		if (cb) cb(ud, err);
		plat_free(u);
		return -1;
	}
	for (i = 0; i < n; i++) {
		if (!u[i].cfg.automount || u[i].mounted) continue;
		if (tool_mount(u[i].unit, msg, sizeof(msg))) bad++;
		if (cb) cb(ud, msg);
	}
	plat_free(u);
	return bad ? -1 : 0;
}

/* ------------------------------------------------- mount when reachable */

#define AUTO_CONNECT_MS 3000
#define AUTO_HOLD       10       /* steps */

int tool_auto_init(tool_auto *a, char *err, u32 errsz)
{
	tool_unit *u = (tool_unit *)plat_alloc(sizeof(tool_unit) * TOOL_MAX_UNITS);
	int n = 0, i;
	isc_memset(a, 0, sizeof(*a));
	if (!u) { isc_strlcpy(err, "out of memory", errsz); return -1; }
	if (tool_units(u, TOOL_MAX_UNITS, &n, err, errsz)) { plat_free(u); return -1; }
	for (i = 0; i < n; i++) {
		tool_auto_unit *w;
		if (!u[i].cfg.automount || u[i].mounted) continue;
		w = &a->u[a->n++];
		w->unit = u[i].unit;
		isc_strlcpy(w->host, u[i].cfg.host, sizeof(w->host));
		w->port = u[i].cfg.port;
		w->waiting = 1;
	}
	plat_free(u);
	return a->n;
}

/* Does the NAS take connections? No TCP/IP stack counts as "no". */
static int portal_answers(const char *host, u32 port)
{
	const isc_io *io = plat_io();
	char err[80];
	void *net = plat_net_new(err, sizeof(err));
	long sock = -1;
	int rc;
	if (!net) return ISC_ERR_NET;
	rc = io->connect(net, host, port, AUTO_CONNECT_MS, &sock);
	if (rc == ISC_OK) io->close(net, sock);
	plat_net_free(net);
	return rc;
}

/* Still in the config, still marked and not mounted by somebody else? */
static int auto_wanted(u32 unit)
{
	isc_config cfg;
	char tmp[160];
	if (get_unit_cfg(unit, &cfg, tmp, sizeof(tmp)) || !cfg.automount) return 0;
	return !plat_mounted(unit, tmp, sizeof(tmp));
}

int tool_auto_step(tool_auto *a, tool_progress cb, void *ud)
{
	const tool_auto_unit *down = NULL;   /* NAS that did not answer this round */
	int i, left = 0;
	for (i = 0; i < a->n; i++) {
		tool_auto_unit *w = &a->u[i];
		if (!w->waiting) continue;
		left++;
		if (w->hold > 0) { w->hold--; continue; }
		if (down && down->port == w->port && !isc_strcasecmp(down->host, w->host)) continue;
		if (portal_answers(w->host, w->port) != ISC_OK) {
			w->err[0] = 0;
			down = w;
			continue;
		}
		/* The config is read here and not every round: waiting must not
		 * keep the disk busy. */
		if (auto_wanted(w->unit)) {
			char msg[300];
			int r = tool_mount(w->unit, msg, sizeof(msg));
			if (cb) cb(ud, msg);
			if (r < 0) {
				isc_strlcpy(w->err, msg, sizeof(w->err));
				w->hold = AUTO_HOLD;
				continue;
			}
		}
		w->waiting = 0;
		left--;
	}
	return left;
}
