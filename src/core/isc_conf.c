#include "isc_conf.h"

typedef struct line_it { const char *p, *end; } line_it;

/* Next line as [*ls, *le). Returns 0 at end. */
static int next_line(line_it *it, const char **ls, const char **le)
{
	if (it->p >= it->end) return 0;
	*ls = it->p;
	while (it->p < it->end && *it->p != '\n') it->p++;
	*le = it->p;
	if (*le > *ls && (*le)[-1] == '\r') (*le)--;
	if (it->p < it->end) it->p++;
	return 1;
}

/* Next KEY=VALUE token in [*p, end). key/val copied out, NUL-terminated. */
static int next_tok(const char **pp, const char *end, char *key, u32 ksz, char *val, u32 vsz)
{
	const char *p = *pp;
	u32 k = 0, v = 0;
	while (p < end && (*p == ' ' || *p == '\t')) p++;
	if (p >= end || *p == '#' || *p == ';') return 0;
	while (p < end && *p != '=' && *p != ' ' && *p != '\t') { if (k + 1 < ksz) key[k++] = *p; p++; }
	key[k] = 0;
	if (p < end && *p == '=') {
		p++;
		if (p < end && *p == '"') {
			p++;
			while (p < end && *p != '"') { if (v + 1 < vsz) val[v++] = *p; p++; }
			if (p < end) p++;
		} else {
			while (p < end && *p != ' ' && *p != '\t') { if (v + 1 < vsz) val[v++] = *p; p++; }
		}
	}
	val[v] = 0;
	*pp = p;
	return 1;
}

static int set_u32(const char *v, u32 *out)
{
	return isc_parse_u32(v, out) ? -1 : 0;
}

/* Apply one key. Returns 0 ok, -1 bad. */
static int apply(isc_config *c, const char *k, const char *v)
{
	if (!isc_strcasecmp(k, "HOST")) {
		/* HOST=name:port */
		u32 i = 0;
		char h[ISC_HOST_MAX];
		while (v[i] && v[i] != ':' && i + 1 < sizeof(h)) { h[i] = v[i]; i++; }
		h[i] = 0;
		isc_strlcpy(c->host, h, sizeof(c->host));
		if (v[i] == ':') return set_u32(v + i + 1, &c->port);
		return 0;
	}
	if (!isc_strcasecmp(k, "PORT"))        return set_u32(v, &c->port);
	if (!isc_strcasecmp(k, "TARGET"))      { isc_strlcpy(c->target, v, sizeof(c->target)); return 0; }
	if (!isc_strcasecmp(k, "LUN"))         return set_u32(v, &c->lun);
	if (!isc_strcasecmp(k, "USER"))        { isc_strlcpy(c->chap_user, v, sizeof(c->chap_user)); return 0; }
	if (!isc_strcasecmp(k, "SECRET"))      { isc_strlcpy(c->chap_secret, v, sizeof(c->chap_secret)); return 0; }
	if (!isc_strcasecmp(k, "INITIATOR"))   { isc_strlcpy(c->initiator, v, sizeof(c->initiator)); return 0; }
	if (!isc_strcasecmp(k, "TIMEOUT"))     return set_u32(v, &c->cmd_timeout);
	if (!isc_strcasecmp(k, "RECONNECT"))   return set_u32(v, &c->reconnect);
	if (!isc_strcasecmp(k, "MAXTRANSFER")) {
		int r = set_u32(v, &c->max_xfer);
		if (!r && c->max_xfer < 4096) c->max_xfer = 4096;
		return r;
	}
	if (!isc_strcasecmp(k, "DEBUG"))       return set_u32(v, &c->debug);
	if (!isc_strcasecmp(k, "MOUNT")) {
		if (!isc_strcasecmp(v, "YES") || !isc_strcasecmp(v, "ON") || !isc_strcmp(v, "1")) c->automount = 1;
		else if (!isc_strcasecmp(v, "NO") || !isc_strcasecmp(v, "OFF") || !isc_strcmp(v, "0")) c->automount = 0;
		else return -1;
		return 0;
	}
	return -1;
}

/* Parse one line. *unit = -1 if no UNIT key. Returns -1 on a bad key. */
static int parse_line(const char *ls, const char *le, isc_config *c, s32 *unit, char *bad, u32 badsz)
{
	char key[32], val[ISC_NAME_MAX];
	const char *p = ls;
	*unit = -1;
	while (next_tok(&p, le, key, sizeof(key), val, sizeof(val))) {
		if (!key[0]) continue;
		if (!isc_strcasecmp(key, "UNIT")) {
			u32 u;
			if (isc_parse_u32(val, &u)) { isc_strlcpy(bad, key, badsz); return -1; }
			*unit = (s32)u;
		} else if (apply(c, key, val)) {
			isc_strlcpy(bad, key, badsz);
			return -1;
		}
	}
	return 0;
}

static int line_unit(const char *ls, const char *le, s32 *unit)
{
	isc_config tmp;
	char bad[32];
	isc_config_defaults(&tmp);
	return parse_line(ls, le, &tmp, unit, bad, sizeof(bad));
}

/* Globals: every line without UNIT=. */
static int globals(const char *text, u32 len, isc_config *base, char *err, u32 errsize)
{
	line_it it = { text, text + len };
	const char *ls, *le;
	u32 n = 0;
	isc_config_defaults(base);
	while (next_line(&it, &ls, &le)) {
		s32 u;
		isc_config tmp = *base;
		char bad[32];
		n++;
		if (parse_line(ls, le, &tmp, &u, bad, sizeof(bad))) {
			if (err) isc_snprintf(err, errsize, "line %u: unknown or bad %s", n, bad);
			return -1;
		}
		if (u < 0) *base = tmp;
	}
	return 0;
}

int isc_conf_unit(const char *text, u32 len, u32 unit, isc_config *out, char *err, u32 errsize)
{
	line_it it = { text, text + len };
	const char *ls, *le;
	isc_config base;
	if (globals(text, len, &base, err, errsize)) return -1;
	while (next_line(&it, &ls, &le)) {
		s32 u;
		isc_config tmp = base;
		char bad[32];
		parse_line(ls, le, &tmp, &u, bad, sizeof(bad));
		if (u >= 0 && (u32)u == unit) {
			*out = tmp;
			if (!out->host[0] || !out->target[0]) {
				if (err) isc_snprintf(err, errsize, "unit %u needs HOST and TARGET", unit);
				return -1;
			}
			return 1;
		}
	}
	if (err) isc_snprintf(err, errsize, "unit %u is not in the config", unit);
	return 0;
}

int isc_conf_each(const char *text, u32 len, isc_conf_cb cb, void *ud)
{
	line_it it = { text, text + len };
	const char *ls, *le;
	isc_config base;
	int n = 0;
	if (globals(text, len, &base, NULL, 0)) return -1;
	while (next_line(&it, &ls, &le)) {
		s32 u;
		isc_config tmp = base;
		char bad[32];
		parse_line(ls, le, &tmp, &u, bad, sizeof(bad));
		if (u >= 0) { cb(ud, (u32)u, &tmp); n++; }
	}
	return n;
}

void isc_conf_initiator(const char *text, u32 len, char *out, u32 size)
{
	isc_config base;
	if (globals(text, len, &base, NULL, 0)) isc_config_defaults(&base);
	isc_strlcpy(out, base.initiator, size);
}

u32 isc_conf_free_unit(const char *text, u32 len)
{
	u32 cand;
	for (cand = 0; cand < 1000; cand++) {
		line_it it = { text, text + len };
		const char *ls, *le;
		int used = 0;
		while (!used && next_line(&it, &ls, &le)) {
			s32 u;
			line_unit(ls, le, &u);
			if (u >= 0 && (u32)u == cand) used = 1;
		}
		if (!used) return cand;
	}
	return cand;
}

/* ------------------------------------------------------------ writing */

typedef struct obuf { char *p; u32 len, cap; int full; } obuf;

static void ob_put(obuf *o, const char *s, u32 n)
{
	if (o->len + n + 1 > o->cap) { o->full = 1; return; }
	isc_memcpy(o->p + o->len, s, n);
	o->len += n;
	o->p[o->len] = 0;
}

static void ob_str(obuf *o, const char *s) { ob_put(o, s, isc_strlen(s)); }

static void ob_kv(obuf *o, const char *k, const char *v)
{
	int quote = 0;
	const char *q;
	for (q = v; *q; q++) if (*q == ' ' || *q == '\t' || *q == '#' || *q == ';') quote = 1;
	if (!*v) quote = 1;
	ob_str(o, " ");
	ob_str(o, k);
	ob_str(o, quote ? "=\"" : "=");
	ob_str(o, v);
	if (quote) ob_str(o, "\"");
}

static void ob_ku(obuf *o, const char *k, u32 v)
{
	char n[12];
	isc_snprintf(n, sizeof(n), "%u", v);
	ob_kv(o, k, n);
}

static void unit_line(obuf *o, u32 unit, const isc_config *c, const isc_config *base)
{
	char n[12];
	isc_snprintf(n, sizeof(n), "UNIT=%u", unit);
	ob_str(o, n);
	ob_kv(o, "HOST", c->host);
	if (c->port != 3260) ob_ku(o, "PORT", c->port);
	ob_kv(o, "TARGET", c->target);
	ob_ku(o, "LUN", c->lun);
	if (c->chap_user[0]) ob_kv(o, "USER", c->chap_user);
	if (c->chap_secret[0]) ob_kv(o, "SECRET", c->chap_secret);
	if (c->cmd_timeout != base->cmd_timeout) ob_ku(o, "TIMEOUT", c->cmd_timeout);
	if (c->reconnect != base->reconnect) ob_ku(o, "RECONNECT", c->reconnect);
	if (c->max_xfer != base->max_xfer) ob_ku(o, "MAXTRANSFER", c->max_xfer);
	if (c->debug != base->debug) ob_ku(o, "DEBUG", c->debug);
	if (c->automount) ob_kv(o, "MOUNT", "YES");
	ob_str(o, "\n");
}

static int is_initiator_line(const char *ls, const char *le)
{
	const char *p = ls;
	char key[32], val[ISC_NAME_MAX];
	int found = 0, other = 0;
	while (next_tok(&p, le, key, sizeof(key), val, sizeof(val))) {
		if (!isc_strcasecmp(key, "INITIATOR")) found = 1;
		else if (key[0]) other = 1;
	}
	return found && !other;
}

int isc_conf_update(const char *text, u32 len, u32 unit, const isc_config *cfg,
                    const char *initiator, char *out, u32 outsize)
{
	line_it it = { text, text + len };
	const char *ls, *le;
	obuf o = { out, 0, outsize, 0 };
	isc_config base;
	int done_unit = 0, done_init = 0;

	if (globals(text, len, &base, NULL, 0)) isc_config_defaults(&base);
	if (initiator) isc_strlcpy(base.initiator, initiator, sizeof(base.initiator));
	if (outsize) out[0] = 0;

	if (len == 0) {
		ob_str(&o, "# iSCSI units for iscsi.device. Written by iSCSIMount; hand edits are kept.\n");
	}
	while (next_line(&it, &ls, &le)) {
		s32 u;
		line_unit(ls, le, &u);
		if (u >= 0 && (u32)u == unit) {
			if (cfg && !done_unit) unit_line(&o, unit, cfg, &base);
			done_unit = 1;
			continue;
		}
		if (initiator && u < 0 && is_initiator_line(ls, le)) {
			if (!done_init) { ob_str(&o, "INITIATOR="); ob_str(&o, initiator); ob_str(&o, "\n"); }
			done_init = 1;
			continue;
		}
		ob_put(&o, ls, (u32)(le - ls));
		ob_str(&o, "\n");
	}
	if (initiator && !done_init) {
		/* Put it before the first line that is not a comment, so it is a
		 * global for every unit line. */
		char line[ISC_NAME_MAX + 16];
		u32 n, i, at = 0;
		if (o.full) return -1;
		while (at < o.len) {
			u32 e = at, j = at;
			while (e < o.len && out[e] != '\n') e++;
			while (j < e && (out[j] == ' ' || out[j] == '\t')) j++;
			if (j < e && out[j] != '#' && out[j] != ';') break;
			at = e < o.len ? e + 1 : e;
		}
		isc_snprintf(line, sizeof(line), "INITIATOR=%s\n", initiator);
		n = isc_strlen(line);
		if (o.len + n + 1 > o.cap) return -1;
		i = o.len + 1;
		while (i-- > at) out[i + n] = out[i];
		isc_memcpy(out + at, line, n);
		o.len += n;
	}
	if (cfg && !done_unit) unit_line(&o, unit, cfg, &base);
	if (o.full) return -1;
	return (int)o.len;
}
