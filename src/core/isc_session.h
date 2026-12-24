/* iSCSI initiator core (RFC 7143 subset): one connection per session,
 * ErrorRecoveryLevel 0, one outstanding command, no digests.
 * Session recovery = drop the connection, log in again (same ISID, so the
 * target reinstates/cleans the old session) and reissue the command. */
#ifndef ISC_SESSION_H
#define ISC_SESSION_H

#include "isc_types.h"

/* Return codes */
#define ISC_OK            0
#define ISC_ERR_NET      -1   /* connect/send/recv failed, connection lost */
#define ISC_ERR_TIMEOUT  -2   /* no answer in time */
#define ISC_ERR_PROTO    -3   /* target broke the protocol */
#define ISC_ERR_LOGIN    -4   /* target refused the login (see err text) */
#define ISC_ERR_ABORT    -5   /* io->aborted() said stop */
#define ISC_ERR_PARAM    -6   /* bad request (caller error) */
#define ISC_ERR_AUTH     -7   /* CHAP needed/failed */
#define ISC_ERR_NOTFOUND -8   /* target name unknown on that portal */

#define ISC_LOG_ERR   0
#define ISC_LOG_INFO  1
#define ISC_LOG_DEBUG 2

#define ISC_NAME_MAX  224   /* RFC: iSCSI names are at most 223 bytes */
#define ISC_HOST_MAX  128

typedef struct isc_config {
	char initiator[ISC_NAME_MAX];
	char host[ISC_HOST_MAX];
	u32  port;
	char target[ISC_NAME_MAX];
	u32  lun;
	char chap_user[128];
	char chap_secret[128];
	u32  cmd_timeout;     /* seconds to wait for any answer (default 30) */
	u32  reconnect;       /* seconds to keep retrying a lost session; 0 = forever (default 120) */
	u32  max_xfer;        /* bytes per SCSI command (default 256 KB) */
	u32  debug;           /* 0..2 log level */
	u32  automount;       /* MOUNT=YES: iSCSIMount MOUNTALL mounts it (device ignores it) */
} isc_config;

void isc_config_defaults(isc_config *c);

/* Platform hooks. All "ms" values are milliseconds. */
typedef struct isc_io {
	/* Connect, returns ISC_OK and an opaque socket handle. */
	int  (*connect)(void *ctx, const char *host, u32 port, u32 timeout_ms, long *sock);
	/* Send/receive exactly len bytes: ISC_OK, ISC_ERR_NET, ISC_ERR_TIMEOUT or ISC_ERR_ABORT. */
	int  (*send)(void *ctx, long sock, const void *buf, u32 len, u32 timeout_ms);
	int  (*recv)(void *ctx, long sock, void *buf, u32 len, u32 timeout_ms);
	void (*close)(void *ctx, long sock);
	u32  (*now_ms)(void *ctx);
	/* Sleep; returns nonzero if aborted meanwhile. */
	int  (*sleep_ms)(void *ctx, u32 ms);
	int  (*aborted)(void *ctx);
	void (*log)(void *ctx, int level, const char *msg);
} isc_io;

typedef struct isc_session {
	const isc_config *cfg;
	const isc_io *io;
	void *ctx;

	long sock;
	int  up;              /* logged in, full feature phase */
	int  discovery;       /* SessionType=Discovery */

	/* Where to connect: cfg->host/port unless a login redirect moved us. */
	char host[ISC_HOST_MAX];
	u32  port;

	u8   isid[6];
	u16  tsih;
	u32  itt;
	u32  cmdsn, expstatsn, maxcmdsn;

	/* Negotiated */
	u32  tx_mrdsl;        /* largest data segment we may send (target's MRDSL) */
	u32  rx_mrdsl;        /* what we declared */
	u32  first_burst, max_burst;
	int  immediate_data, initial_r2t;
	int  logout_requested;

	u8   hdr[48];
	u8  *scratch;         /* text/sense/discard buffer from the caller */
	u32  scratch_size;

	u32  reconnects;      /* statistics: lost during a command and restored */
	u32  logins;          /* successful logins */
	u32  login_ms;        /* io->now_ms at the last login ... */
	u32  heard_ms;        /* ... and at the last sign of life from the target */
	char err[160];        /* last error, human readable */
} isc_session;

typedef struct isc_cmd {
	u8   cdb[16];
	u8   cdblen;
	u8   dir;             /* ISC_DIR_* */
	u8   status;          /* SCSI status byte */
	u8   pad;
	u8  *data;
	u32  len;
	u32  actual;          /* bytes actually transferred */
	u8  *sense;           /* optional sense buffer */
	u16  sense_max;
	u16  sense_len;
} isc_cmd;

#define ISC_DIR_NONE  0
#define ISC_DIR_READ  1
#define ISC_DIR_WRITE 2

/* scratch must be at least 8 KB (it holds login/text responses). */
void isc_init(isc_session *s, const isc_config *cfg, const isc_io *io, void *ctx,
              u8 *scratch, u32 scratch_size, u32 isid_seed);
int  isc_login(isc_session *s);                 /* connect + normal login */
void isc_logout(isc_session *s);                /* polite logout + close */
void isc_drop(isc_session *s);                  /* close the socket, no logout */
int  isc_exec(isc_session *s, isc_cmd *c);      /* one attempt, no recovery */
int  isc_command(isc_session *s, isc_cmd *c);   /* with reconnect/retry policy */
/* Call when the socket is readable while no command runs: answers NOP-In
 * pings and handles async logout requests. Returns ISC_OK or an error (the
 * session is then down and the next isc_command reconnects). */
int  isc_poll(isc_session *s);

/* Discovery: SendTargets=All on host:port. cb is called for every
 * (target, address) pair; address may be "" when the target listed none. */
typedef void (*isc_target_cb)(void *ud, const char *target, const char *address);
int  isc_discover(isc_session *s, isc_target_cb cb, void *ud);

const char *isc_strerror(int rc);

/* Logging helper used inside the core. */
void isc_logf(isc_session *s, int level, const char *fmt, ...);

#endif
