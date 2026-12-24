/* iSCSI initiator core: login (None/CHAP), discovery, SCSI commands with
 * immediate data and R2T, NOP-In answers, async events, reconnect.
 * See isc_session.h for the scope. PDU field offsets follow RFC 7143. */
#include "isc_session.h"
#include "isc_md5.h"

#define OP_NOP_OUT     0x00
#define OP_SCSI_CMD    0x01
#define OP_LOGIN_REQ   0x03
#define OP_TEXT_REQ    0x04
#define OP_DATA_OUT    0x05
#define OP_LOGOUT_REQ  0x06
#define OP_NOP_IN      0x20
#define OP_SCSI_RSP    0x21
#define OP_LOGIN_RSP   0x23
#define OP_TEXT_RSP    0x24
#define OP_DATA_IN     0x25
#define OP_LOGOUT_RSP  0x26
#define OP_R2T         0x31
#define OP_ASYNC       0x32
#define OP_REJECT      0x3f
#define OP_IMMEDIATE   0x40

#define F_FINAL        0x80
#define LF_TRANSIT     0x80
#define LF_CONTINUE    0x40

#define STAGE_SEC      0
#define STAGE_OP       1
#define STAGE_FFP      3

#define RSV_TAG        0xFFFFFFFFu
#define OUR_MRDSL      262144u
#define OUR_MAXBURST   262144u
#define OUR_FIRSTBURST 65536u

#define REDIRECT       100   /* internal: login redirected, try again */

void isc_config_defaults(isc_config *c)
{
	isc_memset(c, 0, sizeof(*c));
	isc_strlcpy(c->initiator, "iqn.2026-12.nu.thegang:amiga", sizeof(c->initiator));
	c->port = 3260;
	c->cmd_timeout = 30;
	c->reconnect = 120;
	c->max_xfer = 256 * 1024;
}

const char *isc_strerror(int rc)
{
	switch (rc) {
	case ISC_OK:           return "OK";
	case ISC_ERR_NET:      return "network error";
	case ISC_ERR_TIMEOUT:  return "timeout";
	case ISC_ERR_PROTO:    return "protocol error";
	case ISC_ERR_LOGIN:    return "login refused";
	case ISC_ERR_ABORT:    return "aborted";
	case ISC_ERR_PARAM:    return "bad parameter";
	case ISC_ERR_AUTH:     return "authentication failed";
	case ISC_ERR_NOTFOUND: return "target not found";
	}
	return "unknown error";
}

void isc_logf(isc_session *s, int level, const char *fmt, ...)
{
	char buf[200];
	va_list ap;
	if (!s->io->log || level > (int)s->cfg->debug) return;
	va_start(ap, fmt);
	isc_vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	s->io->log(s->ctx, level, buf);
}

static int seterr(isc_session *s, int rc, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	isc_vsnprintf(s->err, sizeof(s->err), fmt, ap);
	va_end(ap);
	isc_logf(s, ISC_LOG_INFO, "%s", s->err);
	return rc;
}

void isc_init(isc_session *s, const isc_config *cfg, const isc_io *io, void *ctx,
              u8 *scratch, u32 scratch_size, u32 isid_seed)
{
	isc_memset(s, 0, sizeof(*s));
	s->cfg = cfg;
	s->io = io;
	s->ctx = ctx;
	s->sock = -1;
	s->scratch = scratch;
	s->scratch_size = scratch_size;
	s->cmdsn = 1;
	/* Random-format ISID (T=10b). Stable for a given seed, so a reconnect
	 * after a lost connection reinstates (replaces) the old session on the
	 * target instead of leaving a stale one behind. */
	s->isid[0] = 0x80;
	s->isid[1] = (u8)(isid_seed >> 24);
	s->isid[2] = (u8)(isid_seed >> 16);
	s->isid[3] = (u8)(isid_seed >> 8);
	s->isid[4] = (u8)isid_seed;
	s->isid[5] = 0x01;
}

/* ---------------------------------------------------------------- I/O */

static u32 tmo(isc_session *s)
{
	return (s->cfg->cmd_timeout ? s->cfg->cmd_timeout : 30) * 1000u;
}

static int tx(isc_session *s, const void *b, u32 n)
{
	if (!n) return ISC_OK;
	return s->io->send(s->ctx, s->sock, b, n, tmo(s));
}

static int rx(isc_session *s, void *b, u32 n)
{
	if (!n) return ISC_OK;
	return s->io->recv(s->ctx, s->sock, b, n, tmo(s));
}

static int rx_discard(isc_session *s, u32 n)
{
	u8 tmp[256];
	while (n) {
		u32 c = n > sizeof(tmp) ? sizeof(tmp) : n;
		int rc = rx(s, tmp, c);
		if (rc) return rc;
		n -= c;
	}
	return ISC_OK;
}

static u32 pad4(u32 n) { return (4 - (n & 3)) & 3; }
static u32 dsl(isc_session *s) { return isc_get24(s->hdr + 5); }

static int send_pdu(isc_session *s, u8 *hdr, const void *data, u32 len)
{
	static const u8 zero[4] = { 0, 0, 0, 0 };
	int rc;
	hdr[4] = 0;
	isc_put24(hdr + 5, len);
	if ((rc = tx(s, hdr, 48)) != ISC_OK) return rc;
	if (len) {
		if ((rc = tx(s, data, len)) != ISC_OK) return rc;
		if ((rc = tx(s, zero, pad4(len))) != ISC_OK) return rc;
	}
	return ISC_OK;
}

static int rx_hdr(isc_session *s)
{
	int rc = rx(s, s->hdr, 48);
	if (rc) return rc;
	if (s->hdr[4]) return rx_discard(s, (u32)s->hdr[4] * 4);   /* AHS: not used by us */
	return ISC_OK;
}

/* Read the current PDU's data segment (plus padding) into dst, keeping at
 * most cap bytes; the rest is skipped. *kept = bytes stored. */
static int rx_data(isc_session *s, u8 *dst, u32 cap, u32 *kept)
{
	u32 n = dsl(s), keep = n < cap ? n : cap;
	int rc;
	if (kept) *kept = keep;
	if ((rc = rx(s, dst, keep)) != ISC_OK) return rc;
	return rx_discard(s, n - keep + pad4(n));
}

static void upd_window(isc_session *s)
{
	u32 exp = isc_get32(s->hdr + 28), max = isc_get32(s->hdr + 32);
	if ((s32)(max - exp + 1) >= 0 && (s32)(max - s->maxcmdsn) > 0)
		s->maxcmdsn = max;
}

static void upd_statsn(isc_session *s)
{
	u32 next = isc_get32(s->hdr + 24) + 1;
	if ((s32)(next - s->expstatsn) > 0) s->expstatsn = next;
}

static u32 next_itt(isc_session *s)
{
	if (++s->itt == RSV_TAG) s->itt = 1;
	return s->itt;
}

static void put_lun(u8 *p, u32 lun)
{
	isc_memset(p, 0, 8);
	if (lun < 256) { p[1] = (u8)lun; }
	else { p[0] = (u8)(0x40 | ((lun >> 8) & 0x3f)); p[1] = (u8)lun; }   /* flat space */
}

void isc_drop(isc_session *s)
{
	if (s->sock != -1) s->io->close(s->ctx, s->sock);
	s->sock = -1;
	s->up = 0;
}

/* PDUs that can arrive at any time. Returns ISC_OK if handled (caller
 * keeps waiting), or an error. */
static int handle_other(isc_session *s)
{
	u8 op = s->hdr[0] & 0x3f;
	u32 kept, ttt;
	int rc;
	u8 out[48];

	switch (op) {
	case OP_NOP_IN:
		upd_window(s);
		if (isc_get32(s->hdr + 16) != RSV_TAG) upd_statsn(s);
		ttt = isc_get32(s->hdr + 20);
		if ((rc = rx_data(s, s->scratch, s->scratch_size, &kept)) != ISC_OK) return rc;
		if (ttt == RSV_TAG) return ISC_OK;
		/* Target ping: answer with a NOP-Out carrying its TTT (and the
		 * ping data back if it fit). */
		isc_memset(out, 0, sizeof(out));
		out[0] = OP_NOP_OUT | OP_IMMEDIATE;
		out[1] = F_FINAL;
		isc_memcpy(out + 8, s->hdr + 8, 8);
		isc_put32(out + 16, RSV_TAG);
		isc_put32(out + 20, ttt);
		isc_put32(out + 24, s->cmdsn);
		isc_put32(out + 28, s->expstatsn);
		isc_logf(s, ISC_LOG_DEBUG, "NOP-In ping, answering");
		return send_pdu(s, out, s->scratch, kept == dsl(s) ? kept : 0);

	case OP_ASYNC: {
		u8 ev = s->hdr[36];
		upd_statsn(s);
		upd_window(s);
		if ((rc = rx_data(s, s->scratch, 0, NULL)) != ISC_OK) return rc;
		if (ev == 1) {
			isc_logf(s, ISC_LOG_INFO, "target asks for logout");
			s->logout_requested = 1;
		} else if (ev == 2 || ev == 3) {
			return seterr(s, ISC_ERR_NET, "target is dropping the connection");
		}
		return ISC_OK;
	}

	case OP_REJECT: {
		u8 reason = s->hdr[2];
		rx_data(s, s->scratch, 0, NULL);
		return seterr(s, ISC_ERR_PROTO, "target rejected a PDU (reason 0x%02x)", reason);
	}

	default:
		isc_logf(s, ISC_LOG_DEBUG, "ignoring PDU opcode 0x%02x", op);
		return rx_data(s, s->scratch, 0, NULL);
	}
}

/* --------------------------------------------------------- text keys */

typedef struct tbuf { u8 *p; u32 len, cap; } tbuf;

static void tb_add(tbuf *t, const char *key, const char *val)
{
	u32 kl = isc_strlen(key), vl = isc_strlen(val);
	if (t->len + kl + vl + 2 > t->cap) return;
	isc_memcpy(t->p + t->len, key, kl); t->len += kl;
	t->p[t->len++] = '=';
	isc_memcpy(t->p + t->len, val, vl); t->len += vl;
	t->p[t->len++] = 0;
}

static void tb_addu(tbuf *t, const char *key, u32 v)
{
	char n[12];
	isc_snprintf(n, sizeof(n), "%u", v);
	tb_add(t, key, n);
}

/* Walk key=value pairs in buf[0..len). Returns pointer past the pair or NULL. */
static const char *next_pair(const char *p, const char *end, const char **key, u32 *klen, const char **val)
{
	const char *eq;
	while (p < end && !*p) p++;
	if (p >= end) return NULL;
	*key = p;
	for (eq = p; eq < end && *eq && *eq != '='; eq++) ;
	*klen = (u32)(eq - p);
	*val = (eq < end && *eq == '=') ? eq + 1 : eq;
	while (p < end && *p) p++;
	return p + 1;
}

static int keyis(const char *k, u32 kl, const char *name)
{
	return isc_strlen(name) == kl && !isc_strncasecmp(k, name, kl);
}

static int hexval(int c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

static int b64val(int c)
{
	if (c >= 'A' && c <= 'Z') return c - 'A';
	if (c >= 'a' && c <= 'z') return c - 'a' + 26;
	if (c >= '0' && c <= '9') return c - '0' + 52;
	if (c == '+') return 62;
	if (c == '/') return 63;
	return -1;
}

/* Decode an iSCSI binary value (0x... hex or 0b... base64). Returns length or -1. */
static int decode_binary(const char *v, u8 *out, u32 cap)
{
	u32 n = 0;
	if (v[0] == '0' && (v[1] == 'x' || v[1] == 'X')) {
		u32 len;
		v += 2;
		len = isc_strlen(v);
		if (len & 1) {   /* odd digit count: leading nibble */
			int h = hexval(*v++);
			if (h < 0 || n >= cap) return -1;
			out[n++] = (u8)h;
		}
		for (; *v; v += 2) {
			int h = hexval(v[0]), l = hexval(v[1]);
			if (h < 0 || l < 0 || n >= cap) return -1;
			out[n++] = (u8)((h << 4) | l);
		}
		return (int)n;
	}
	if (v[0] == '0' && (v[1] == 'b' || v[1] == 'B')) {
		u32 acc = 0, bits = 0;
		for (v += 2; *v && *v != '='; v++) {
			int d = b64val(*v);
			if (d < 0) return -1;
			acc = (acc << 6) | (u32)d;
			bits += 6;
			if (bits >= 8) {
				bits -= 8;
				if (n >= cap) return -1;
				out[n++] = (u8)(acc >> bits);
			}
		}
		return (int)n;
	}
	return -1;
}

/* -------------------------------------------------------------- login */

static int login_send(isc_session *s, u8 flags, u32 itt, const u8 *text, u32 len)
{
	u8 h[48];
	isc_memset(h, 0, sizeof(h));
	h[0] = OP_LOGIN_REQ | OP_IMMEDIATE;
	h[1] = flags;
	isc_memcpy(h + 8, s->isid, 6);
	isc_put16(h + 14, s->tsih);
	isc_put32(h + 16, itt);
	isc_put32(h + 24, s->cmdsn);
	isc_put32(h + 28, s->expstatsn);
	return send_pdu(s, h, text, len);
}

/* Receive a complete login response (following C-bit continuations) into
 * s->scratch. *len = text length. */
static int login_recv(isc_session *s, u32 itt, u32 *len)
{
	u32 have = 0, kept;
	int rc;
	for (;;) {
		if ((rc = rx_hdr(s)) != ISC_OK) return rc;
		if ((s->hdr[0] & 0x3f) != OP_LOGIN_RSP) {
			if ((s->hdr[0] & 0x3f) == OP_REJECT)
				return handle_other(s);
			return seterr(s, ISC_ERR_PROTO, "unexpected PDU 0x%02x during login", s->hdr[0] & 0x3f);
		}
		s->expstatsn = isc_get32(s->hdr + 24) + 1;
		if ((rc = rx_data(s, s->scratch + have, s->scratch_size - 1 - have, &kept)) != ISC_OK) return rc;
		have += kept;
		if (s->hdr[36]) break;                         /* error status: no continuation */
		if (!(s->hdr[1] & LF_CONTINUE)) break;
		/* Partial text: ask for the rest with an empty request, same stage. */
		if ((rc = login_send(s, (u8)(s->hdr[1] & 0x0c), itt, NULL, 0)) != ISC_OK) return rc;
	}
	s->scratch[have] = 0;
	*len = have;
	return ISC_OK;
}

static void parse_address(isc_session *s, const char *v)
{
	char host[ISC_HOST_MAX];
	u32 i = 0, port = 3260;
	if (*v == '[') {                                   /* [ipv6]:port */
		v++;
		while (*v && *v != ']' && i + 1 < sizeof(host)) host[i++] = *v++;
		if (*v == ']') v++;
	} else {
		while (*v && *v != ':' && *v != ',' && i + 1 < sizeof(host)) host[i++] = *v++;
	}
	host[i] = 0;
	if (*v == ':') {
		char num[8];
		u32 j = 0;
		v++;
		while (*v >= '0' && *v <= '9' && j + 1 < sizeof(num)) num[j++] = *v++;
		num[j] = 0;
		if (isc_parse_u32(num, &port)) port = 3260;
	}
	if (host[0]) {
		isc_strlcpy(s->host, host, sizeof(s->host));
		s->port = port;
	}
}

static int known_key(const char *k, u32 kl)
{
	static const char *const keys[] = {
		"TargetAlias", "TargetPortalGroupTag", "TargetAddress", "TargetName",
		"AuthMethod", "CHAP_A", "CHAP_I", "CHAP_C", "CHAP_N", "CHAP_R",
		"HeaderDigest", "DataDigest", "MaxConnections", "InitialR2T", "ImmediateData",
		"MaxRecvDataSegmentLength", "MaxBurstLength", "FirstBurstLength",
		"DefaultTime2Wait", "DefaultTime2Retain", "MaxOutstandingR2T",
		"DataPDUInOrder", "DataSequenceInOrder", "ErrorRecoveryLevel",
		"IFMarker", "OFMarker", "SessionType", NULL
	};
	int i;
	for (i = 0; keys[i]; i++) if (keyis(k, kl, keys[i])) return 1;
	return 0;
}

static void chap_response(isc_session *s, tbuf *t, u32 id, const u8 *chal, u32 clen)
{
	isc_md5 m;
	u8 dig[16], idb = (u8)id;
	char hex[2 + 32 + 1];
	int i;
	isc_md5_init(&m);
	isc_md5_update(&m, &idb, 1);
	isc_md5_update(&m, s->cfg->chap_secret, isc_strlen(s->cfg->chap_secret));
	isc_md5_update(&m, chal, clen);
	isc_md5_final(&m, dig);
	hex[0] = '0'; hex[1] = 'x';
	for (i = 0; i < 16; i++) isc_snprintf(hex + 2 + i * 2, 3, "%02x", dig[i]);
	tb_add(t, "CHAP_N", s->cfg->chap_user);
	tb_add(t, "CHAP_R", hex);
}

static int do_login(isc_session *s)
{
	u8 req[1024];
	u8 chal[256];
	tbuf t;
	u32 itt, len = 0, chap_id = 0, chal_len = 0;
	int rc, round, stage = STAGE_SEC, want_chap, chap_state = 0, auth_chap = 0, op_sent = 0;
	int have_id = 0, have_chal = 0;
	u8 flags;

	isc_drop(s);
	rc = s->io->connect(s->ctx, s->host, s->port, tmo(s), &s->sock);
	if (rc != ISC_OK) {
		s->sock = -1;
		return seterr(s, rc == ISC_ERR_ABORT ? rc : ISC_ERR_NET,
		              "cannot connect to %s:%u", s->host, s->port);
	}

	itt = next_itt(s);
	s->tsih = 0;
	s->expstatsn = 0;
	s->logout_requested = 0;
	s->tx_mrdsl = 8192;
	s->first_burst = OUR_FIRSTBURST;
	s->max_burst = OUR_MAXBURST;
	s->immediate_data = 1;
	s->initial_r2t = 1;
	s->rx_mrdsl = s->discovery ? (s->scratch_size < 8192 ? s->scratch_size : 8192) : OUR_MRDSL;

	want_chap = s->cfg->chap_user[0] && s->cfg->chap_secret[0];

	t.p = req; t.len = 0; t.cap = sizeof(req);
	tb_add(&t, "InitiatorName", s->cfg->initiator);
	tb_add(&t, "SessionType", s->discovery ? "Discovery" : "Normal");
	if (!s->discovery) tb_add(&t, "TargetName", s->cfg->target);
	tb_add(&t, "AuthMethod", want_chap ? "CHAP,None" : "None");
	flags = want_chap ? (STAGE_SEC << 2) : (LF_TRANSIT | (STAGE_SEC << 2) | STAGE_OP);

	for (round = 0; round < 16; round++) {
		const char *p, *end, *k, *v;
		u32 kl;
		u8 cls, det, rf;
		tbuf ans;
		u8 ansbuf[256];

		if ((rc = login_send(s, flags, itt, req, t.len)) != ISC_OK)
			return seterr(s, rc, "connection lost during login");
		if ((rc = login_recv(s, itt, &len)) != ISC_OK) {
			if (rc == ISC_ERR_PROTO) return rc;
			return seterr(s, rc, "no login answer from %s", s->host);
		}

		cls = s->hdr[36];
		det = s->hdr[37];
		if (cls == 1) {
			/* Redirect: TargetAddress tells where to go. */
			p = (const char *)s->scratch; end = p + len;
			while ((p = next_pair(p, end, &k, &kl, &v)) != NULL)
				if (keyis(k, kl, "TargetAddress")) parse_address(s, v);
			isc_drop(s);
			isc_logf(s, ISC_LOG_INFO, "login redirected to %s:%u", s->host, s->port);
			return REDIRECT;
		}
		if (cls == 2) {
			if (det == 1 || det == 2)
				return seterr(s, ISC_ERR_AUTH, "login refused: %s",
				              det == 1 ? "authentication failed (check CHAP user/secret)"
				                       : "this initiator is not allowed (check the target ACL)");
			if (det == 3 || det == 4)
				return seterr(s, ISC_ERR_NOTFOUND, "target %s not found", s->cfg->target);
			return seterr(s, ISC_ERR_LOGIN, "login refused (status 0x%02x%02x)", cls, det);
		}
		if (cls != 0)
			return seterr(s, ISC_ERR_NET, "target busy or out of resources (status 0x%02x%02x)", cls, det);

		upd_window(s);
		/* MaxCmdSN arrives with every response; trust the final one. */
		s->maxcmdsn = isc_get32(s->hdr + 32);

		ans.p = ansbuf; ans.len = 0; ans.cap = sizeof(ansbuf);
		p = (const char *)s->scratch; end = p + len;
		while ((p = next_pair(p, end, &k, &kl, &v)) != NULL) {
			u32 n;
			if (keyis(k, kl, "AuthMethod")) {
				if (!isc_strcasecmp(v, "CHAP")) auth_chap = 1;
				else if (!isc_strcasecmp(v, "Reject") || !isc_strcasecmp(v, "NotUnderstood"))
					return seterr(s, ISC_ERR_AUTH, "target refuses the offered authentication");
			} else if (keyis(k, kl, "CHAP_A")) {
				if (isc_strcmp(v, "5"))
					return seterr(s, ISC_ERR_AUTH, "target wants CHAP algorithm %s, only MD5 (5) is supported", v);
			} else if (keyis(k, kl, "CHAP_I")) {
				have_id = !isc_parse_u32(v, &chap_id);
			} else if (keyis(k, kl, "CHAP_C")) {
				int cl = decode_binary(v, chal, sizeof(chal));
				if (cl <= 0) return seterr(s, ISC_ERR_PROTO, "bad CHAP challenge");
				chal_len = (u32)cl;
				have_chal = 1;
			} else if (keyis(k, kl, "MaxRecvDataSegmentLength")) {
				if (!isc_parse_u32(v, &n) && n >= 512) s->tx_mrdsl = n;
			} else if (keyis(k, kl, "FirstBurstLength")) {
				if (!isc_parse_u32(v, &n) && n >= 512) s->first_burst = n;
			} else if (keyis(k, kl, "MaxBurstLength")) {
				if (!isc_parse_u32(v, &n) && n >= 512) s->max_burst = n;
			} else if (keyis(k, kl, "ImmediateData")) {
				s->immediate_data = !isc_strcasecmp(v, "Yes");
			} else if (keyis(k, kl, "InitialR2T")) {
				s->initial_r2t = !isc_strcasecmp(v, "Yes");
			} else if (keyis(k, kl, "HeaderDigest") || keyis(k, kl, "DataDigest")) {
				if (isc_strcasecmp(v, "None"))
					return seterr(s, ISC_ERR_LOGIN, "target insists on digests (CRC32C), not supported");
			} else if (!known_key(k, kl) && ans.len + kl + 16 < ans.cap) {
				/* A key the target proposes that we don't know. */
				isc_memcpy(ans.p + ans.len, k, kl); ans.len += kl;
				isc_memcpy(ans.p + ans.len, "=NotUnderstood", 15); ans.len += 15;
			}
		}

		rf = s->hdr[1];
		if (rf & LF_TRANSIT) stage = rf & 3;
		if (stage == STAGE_FFP) {
			s->tsih = isc_get16(s->hdr + 14);
			if (s->first_burst > s->max_burst) s->first_burst = s->max_burst;
			isc_logf(s, ISC_LOG_INFO, "logged in to %s (TSIH %u, MRDSL %u, immediate %u, burst %u/%u)",
			         s->discovery ? "discovery" : s->cfg->target, s->tsih, s->tx_mrdsl,
			         s->immediate_data, s->first_burst, s->max_burst);
			return ISC_OK;
		}

		t.len = 0;
		if (stage == STAGE_SEC) {
			if (!auth_chap) {
				if (want_chap) {
					/* Target picked None: fine, go on. */
				}
				flags = LF_TRANSIT | (STAGE_SEC << 2) | STAGE_OP;
			} else if (!want_chap) {
				return seterr(s, ISC_ERR_AUTH, "target requires CHAP: set a CHAP user and secret");
			} else if (chap_state == 0) {
				tb_add(&t, "CHAP_A", "5");
				flags = STAGE_SEC << 2;
				chap_state = 1;
			} else if (chap_state == 1) {
				if (!have_id || !have_chal)
					return seterr(s, ISC_ERR_PROTO, "CHAP challenge missing");
				chap_response(s, &t, chap_id, chal, chal_len);
				flags = LF_TRANSIT | (STAGE_SEC << 2) | STAGE_OP;
				chap_state = 2;
			} else {
				flags = LF_TRANSIT | (STAGE_SEC << 2) | STAGE_OP;
			}
		} else {
			if (!op_sent) {
				tb_add(&t, "HeaderDigest", "None");
				tb_add(&t, "DataDigest", "None");
				tb_addu(&t, "MaxRecvDataSegmentLength", s->rx_mrdsl);
				if (!s->discovery) {
					tb_add(&t, "MaxConnections", "1");
					tb_add(&t, "InitialR2T", "Yes");
					tb_add(&t, "ImmediateData", "Yes");
					tb_addu(&t, "MaxBurstLength", OUR_MAXBURST);
					tb_addu(&t, "FirstBurstLength", OUR_FIRSTBURST);
					tb_add(&t, "DefaultTime2Wait", "2");
					tb_add(&t, "DefaultTime2Retain", "0");
					tb_add(&t, "MaxOutstandingR2T", "1");
					tb_add(&t, "DataPDUInOrder", "Yes");
					tb_add(&t, "DataSequenceInOrder", "Yes");
					tb_add(&t, "ErrorRecoveryLevel", "0");
				}
				op_sent = 1;
			}
			flags = LF_TRANSIT | (STAGE_OP << 2) | STAGE_FFP;
		}
		if (ans.len && t.len + ans.len <= t.cap) {
			isc_memcpy(t.p + t.len, ans.p, ans.len);
			t.len += ans.len;
		}
	}
	return seterr(s, ISC_ERR_PROTO, "login did not finish");
}

static int login_any(isc_session *s)
{
	int rc = ISC_ERR_NET, i;
	isc_strlcpy(s->host, s->cfg->host, sizeof(s->host));
	s->port = s->cfg->port ? s->cfg->port : 3260;
	for (i = 0; i < 5; i++) {
		rc = do_login(s);
		if (rc != REDIRECT) break;
	}
	if (rc == REDIRECT) rc = seterr(s, ISC_ERR_LOGIN, "too many login redirects");
	if (rc != ISC_OK) {
		isc_drop(s);
	} else {
		s->up = 1;
		s->logins++;
		s->login_ms = s->heard_ms = s->io->now_ms(s->ctx);
	}
	return rc;
}

int isc_login(isc_session *s)
{
	s->discovery = 0;
	return login_any(s);
}

void isc_logout(isc_session *s)
{
	u8 h[48];
	u32 itt, start;
	if (s->up) {
		itt = next_itt(s);
		isc_memset(h, 0, sizeof(h));
		h[0] = OP_LOGOUT_REQ | OP_IMMEDIATE;
		h[1] = F_FINAL | 0;                 /* reason 0: close the session */
		isc_put32(h + 16, itt);
		isc_put32(h + 24, s->cmdsn);
		isc_put32(h + 28, s->expstatsn);
		if (send_pdu(s, h, NULL, 0) == ISC_OK) {
			start = s->io->now_ms(s->ctx);
			while (s->io->now_ms(s->ctx) - start < 5000) {
				if (rx_hdr(s) != ISC_OK) break;
				if ((s->hdr[0] & 0x3f) == OP_LOGOUT_RSP) {
					rx_data(s, s->scratch, 0, NULL);
					break;
				}
				if (handle_other(s) != ISC_OK) break;
			}
		}
	}
	isc_drop(s);
}

/* ---------------------------------------------------------- commands */

static int wait_window(isc_session *s)
{
	int tries;
	u8 h[48];
	for (tries = 0; (s32)(s->cmdsn - s->maxcmdsn) > 0; tries++) {
		u32 itt;
		int rc;
		if (tries >= 20) return seterr(s, ISC_ERR_TIMEOUT, "target command window stays closed");
		/* Ping: the NOP-In answer carries a fresh MaxCmdSN. */
		itt = next_itt(s);
		isc_memset(h, 0, sizeof(h));
		h[0] = OP_NOP_OUT | OP_IMMEDIATE;
		h[1] = F_FINAL;
		isc_put32(h + 16, itt);
		isc_put32(h + 20, RSV_TAG);
		isc_put32(h + 24, s->cmdsn);
		isc_put32(h + 28, s->expstatsn);
		if ((rc = send_pdu(s, h, NULL, 0)) != ISC_OK) return rc;
		for (;;) {
			if ((rc = rx_hdr(s)) != ISC_OK) return rc;
			if ((s->hdr[0] & 0x3f) == OP_NOP_IN && isc_get32(s->hdr + 16) == itt) {
				upd_window(s);
				upd_statsn(s);
				if ((rc = rx_data(s, s->scratch, 0, NULL)) != ISC_OK) return rc;
				break;
			}
			if ((rc = handle_other(s)) != ISC_OK) return rc;
		}
		if ((s32)(s->cmdsn - s->maxcmdsn) > 0 && s->io->sleep_ms(s->ctx, 100))
			return ISC_ERR_ABORT;
	}
	return ISC_OK;
}

static int send_data_out(isc_session *s, isc_cmd *c, u32 itt, u32 ttt, u32 off, u32 want)
{
	u8 h[48];
	u32 datasn = 0;
	int rc;
	while (want) {
		u32 n = want < s->tx_mrdsl ? want : s->tx_mrdsl;
		isc_memset(h, 0, sizeof(h));
		h[0] = OP_DATA_OUT;
		h[1] = (n == want) ? F_FINAL : 0;
		put_lun(h + 8, s->cfg->lun);
		isc_put32(h + 16, itt);
		isc_put32(h + 20, ttt);
		isc_put32(h + 28, s->expstatsn);
		isc_put32(h + 36, datasn++);
		isc_put32(h + 40, off);
		if ((rc = send_pdu(s, h, c->data + off, n)) != ISC_OK) return rc;
		off += n;
		want -= n;
	}
	return ISC_OK;
}

int isc_exec(isc_session *s, isc_cmd *c)
{
	u8 h[48];
	u32 itt, imm = 0, got = 0, kept;
	int rc;

	c->status = 0;
	c->actual = 0;
	c->sense_len = 0;
	if (!s->up) return seterr(s, ISC_ERR_NET, "not connected");
	if (c->len && !c->data) return ISC_ERR_PARAM;
	if (c->cdblen == 0 || c->cdblen > 16) return ISC_ERR_PARAM;

	if ((rc = wait_window(s)) != ISC_OK) return rc;

	itt = next_itt(s);
	isc_memset(h, 0, sizeof(h));
	h[0] = OP_SCSI_CMD;
	h[1] = F_FINAL | 1;   /* ATTR = simple */
	if (c->len && c->dir == ISC_DIR_READ) h[1] |= 0x40;
	if (c->len && c->dir == ISC_DIR_WRITE) h[1] |= 0x20;
	put_lun(h + 8, s->cfg->lun);
	isc_put32(h + 16, itt);
	isc_put32(h + 20, c->dir == ISC_DIR_NONE ? 0 : c->len);
	isc_put32(h + 24, s->cmdsn);
	isc_put32(h + 28, s->expstatsn);
	isc_memcpy(h + 32, c->cdb, c->cdblen);

	if (c->dir == ISC_DIR_WRITE && s->immediate_data) {
		imm = c->len;
		if (imm > s->first_burst) imm = s->first_burst;
		if (imm > s->tx_mrdsl) imm = s->tx_mrdsl;
	}
	if ((rc = send_pdu(s, h, c->data, imm)) != ISC_OK) return rc;
	s->cmdsn++;

	for (;;) {
		u8 op;
		if ((rc = rx_hdr(s)) != ISC_OK) {
			if (rc == ISC_ERR_TIMEOUT) seterr(s, rc, "command 0x%02x timed out", c->cdb[0]);
			return rc;
		}
		op = s->hdr[0] & 0x3f;

		if ((op == OP_DATA_IN || op == OP_SCSI_RSP || op == OP_R2T) && isc_get32(s->hdr + 16) != itt) {
			/* Left over from an earlier, abandoned command. */
			if ((rc = rx_data(s, s->scratch, 0, NULL)) != ISC_OK) return rc;
			continue;
		}

		if (op == OP_DATA_IN) {
			u32 off = isc_get32(s->hdr + 40), n = dsl(s);
			upd_window(s);
			if (c->dir != ISC_DIR_READ || off > c->len || n > c->len - off)
				return seterr(s, ISC_ERR_PROTO, "Data-In outside the buffer (off %u len %u)", off, n);
			if ((rc = rx(s, c->data + off, n)) != ISC_OK) return rc;
			if ((rc = rx_discard(s, pad4(n))) != ISC_OK) return rc;
			got += n;
			if (s->hdr[1] & 0x01) {                    /* S: status included */
				u32 resid = (s->hdr[1] & 0x02) ? isc_get32(s->hdr + 44) : 0;
				upd_statsn(s);
				c->status = s->hdr[3];
				c->actual = resid <= c->len ? c->len - resid : 0;
				if (c->actual > got) c->actual = got;
				return ISC_OK;
			}
			continue;
		}

		if (op == OP_R2T) {
			u32 ttt = isc_get32(s->hdr + 20), off = isc_get32(s->hdr + 40), want = isc_get32(s->hdr + 44);
			upd_window(s);
			if ((rc = rx_data(s, s->scratch, 0, NULL)) != ISC_OK) return rc;
			if (c->dir != ISC_DIR_WRITE || off > c->len || want > c->len - off)
				return seterr(s, ISC_ERR_PROTO, "R2T outside the buffer (off %u len %u)", off, want);
			if ((rc = send_data_out(s, c, itt, ttt, off, want)) != ISC_OK) return rc;
			continue;
		}

		if (op == OP_SCSI_RSP) {
			u8 resp = s->hdr[2], fl = s->hdr[1];
			u32 resid = isc_get32(s->hdr + 44);
			upd_statsn(s);
			upd_window(s);
			c->status = s->hdr[3];
			if ((rc = rx_data(s, s->scratch, s->scratch_size, &kept)) != ISC_OK) return rc;
			if (kept >= 2 && c->sense && c->sense_max) {
				u32 sl = isc_get16(s->scratch);
				if (sl > kept - 2) sl = kept - 2;
				if (sl > c->sense_max) sl = c->sense_max;
				isc_memcpy(c->sense, s->scratch + 2, sl);
				c->sense_len = (u16)sl;
			}
			if (resp != 0)
				return seterr(s, ISC_ERR_PROTO, "target failure (response 0x%02x)", resp);
			if (c->dir == ISC_DIR_NONE) c->actual = 0;
			else {
				c->actual = (fl & 0x02) ? (resid <= c->len ? c->len - resid : 0) : c->len;
				if (c->dir == ISC_DIR_READ && c->actual > got) c->actual = got;
			}
			return ISC_OK;
		}

		if ((rc = handle_other(s)) != ISC_OK) return rc;
	}
}

static int is_unit_attention(const isc_cmd *c)
{
	if (c->status != 0x02 || c->sense_len < 3) return 0;
	if ((c->sense[0] & 0x7f) == 0x72 || (c->sense[0] & 0x7f) == 0x73)
		return (c->sense[1] & 0x0f) == 6;           /* descriptor format */
	return (c->sense[2] & 0x0f) == 6;               /* fixed format */
}

int isc_command(isc_session *s, isc_cmd *c)
{
	u8 own_sense[32];
	u8 *user_sense = c->sense;
	u16 user_max = c->sense_max;
	u32 fail_start = 0, delay = 500;
	int failing = 0, ua = 0, busy = 0, rc;
	int had_sense_buf = c->sense != NULL;

	if (!had_sense_buf) { c->sense = own_sense; c->sense_max = sizeof(own_sense); }

	for (;;) {
		if (s->io->aborted(s->ctx)) { rc = ISC_ERR_ABORT; break; }

		if (!s->up) {
			rc = isc_login(s);
			if (rc != ISC_OK) {
				if (rc == ISC_ERR_ABORT) break;
				goto failed;
			}
			if (failing) {
				s->reconnects++;
				isc_logf(s, ISC_LOG_ERR, "session to %s restored", s->cfg->target);
			}
		}

		rc = isc_exec(s, c);
		if (rc == ISC_OK) {
			failing = 0;
			s->heard_ms = s->io->now_ms(s->ctx);
			if (is_unit_attention(c) && ua++ < 8)
				continue;                               /* reset/power-on report: just retry */
			if ((c->status == 0x08 || c->status == 0x28) && busy++ < 50) {   /* BUSY, TASK SET FULL */
				if (s->io->sleep_ms(s->ctx, 200)) { rc = ISC_ERR_ABORT; break; }
				continue;
			}
			if (s->logout_requested) isc_logout(s);    /* reconnect on the next command */
			break;
		}
		if (rc == ISC_ERR_PARAM) break;
		isc_drop(s);           /* also on abort: the exchange is half done */
		if (rc == ISC_ERR_ABORT) break;
failed:
		if (!failing) {
			failing = 1;
			fail_start = s->io->now_ms(s->ctx);
			delay = 500;
			isc_logf(s, ISC_LOG_ERR, "session lost (%s), reconnecting", s->err[0] ? s->err : isc_strerror(rc));
		}
		if (s->cfg->reconnect && s->io->now_ms(s->ctx) - fail_start >= s->cfg->reconnect * 1000u) {
			isc_logf(s, ISC_LOG_ERR, "giving up after %u s: %s", s->cfg->reconnect, s->err);
			break;
		}
		if (s->io->sleep_ms(s->ctx, delay)) { rc = ISC_ERR_ABORT; break; }
		if (delay < 4000) delay *= 2;
	}

	if (!had_sense_buf) { c->sense = user_sense; c->sense_max = user_max; c->sense_len = 0; }
	return rc;
}

int isc_poll(isc_session *s)
{
	int rc;
	u8 op;
	if (!s->up) return ISC_ERR_NET;
	rc = rx_hdr(s);
	if (rc == ISC_OK) {
		op = s->hdr[0] & 0x3f;
		if (op == OP_DATA_IN || op == OP_SCSI_RSP || op == OP_R2T || op == OP_LOGOUT_RSP)
			rc = rx_data(s, s->scratch, 0, NULL);
		else
			rc = handle_other(s);
	}
	if (rc != ISC_OK) {
		isc_logf(s, ISC_LOG_INFO, "idle connection closed (%s)", isc_strerror(rc));
		isc_drop(s);
		return rc;
	}
	s->heard_ms = s->io->now_ms(s->ctx);
	if (s->logout_requested) isc_logout(s);
	return ISC_OK;
}

/* ---------------------------------------------------------- discovery */

int isc_discover(isc_session *s, isc_target_cb cb, void *ud)
{
	static const char req[] = "SendTargets=All";
	u8 h[48];
	u32 itt, ttt = RSV_TAG, have = 0, kept;
	const char *p, *end, *k, *v, *target = NULL;
	u32 kl;
	int rc, rounds = 0, target_listed = 0;

	s->discovery = 1;
	rc = login_any(s);
	s->discovery = 0;
	if (rc != ISC_OK) return rc;

	itt = next_itt(s);
	for (;;) {
		isc_memset(h, 0, sizeof(h));
		h[0] = OP_TEXT_REQ;
		h[1] = F_FINAL;
		isc_put32(h + 16, itt);
		isc_put32(h + 20, ttt);
		isc_put32(h + 24, s->cmdsn);
		isc_put32(h + 28, s->expstatsn);
		rc = send_pdu(s, h, ttt == RSV_TAG ? (const void *)req : NULL, ttt == RSV_TAG ? sizeof(req) : 0);
		if (rc != ISC_OK) goto out;
		s->cmdsn++;
		for (;;) {
			if ((rc = rx_hdr(s)) != ISC_OK) goto out;
			if ((s->hdr[0] & 0x3f) == OP_TEXT_RSP && isc_get32(s->hdr + 16) == itt) break;
			if ((rc = handle_other(s)) != ISC_OK) goto out;
		}
		upd_statsn(s);
		upd_window(s);
		if ((rc = rx_data(s, s->scratch + have, s->scratch_size - 1 - have, &kept)) != ISC_OK) goto out;
		have += kept;
		if (!(s->hdr[1] & 0x40) || have >= s->scratch_size - 1 || ++rounds > 64) break;   /* C bit clear: done */
		ttt = isc_get32(s->hdr + 20);
	}
	s->scratch[have] = 0;

	/* TargetName=... followed by its TargetAddress=... entries. Copy names
	 * out of scratch first: cb may log, and nothing else touches scratch. */
	p = (const char *)s->scratch; end = p + have;
	while ((p = next_pair(p, end, &k, &kl, &v)) != NULL) {
		if (keyis(k, kl, "TargetName")) {
			if (target && !target_listed) cb(ud, target, "");
			target = v;
			target_listed = 0;
		} else if (keyis(k, kl, "TargetAddress") && target) {
			cb(ud, target, v);
			target_listed = 1;
		}
	}
	if (target && !target_listed) cb(ud, target, "");
	rc = ISC_OK;
out:
	if (rc == ISC_OK) {
		s->up = 1;
		isc_logout(s);
	} else {
		isc_drop(s);
	}
	return rc;
}
