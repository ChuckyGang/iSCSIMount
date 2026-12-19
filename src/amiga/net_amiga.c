#include <exec/types.h>
#include <exec/execbase.h>
#include <dos/dos.h>
#include <proto/exec.h>
#include <proto/dos.h>

#include "isc_bsdsocket.h"
#include "net_amiga.h"
#include "amiga_libc.h"

extern struct ExecBase *SysBase;
extern struct DosLibrary *DOSBase;

#define CTX(x) ((isc_amiga_ctx *)(x))

#define B_EWOULDBLOCK 35
#define B_EINPROGRESS 36
#define B_EINTR       4

static void ms_to_tv(struct bsd_timeval *tv, u32 ms)
{
	tv->tv_sec = ms / 1000;
	tv->tv_usec = (ms % 1000) * 1000;
}

static int abort_now(isc_amiga_ctx *c)
{
	if (c->abort_flag && *c->abort_flag) return 1;
	if (c->abort_sigs && (SetSignal(0, 0) & c->abort_sigs)) return 1;
	return 0;
}

/* WaitSelect on one socket for read (rd) or write. 1 ready, 0 timeout,
 * ISC_ERR_ABORT on abort signals, ISC_ERR_NET on error. */
static int sel(isc_amiga_ctx *c, long sock, int rd, u32 ms)
{
	struct Library *SocketBase = c->SocketBase;
	bsd_fd_set fds;
	struct bsd_timeval tv;
	ULONG sigs;
	LONG r;
	for (;;) {
		if (abort_now(c)) return ISC_ERR_ABORT;
		BSD_FD_ZERO(&fds);
		BSD_FD_SET(sock, &fds);
		ms_to_tv(&tv, ms);
		sigs = c->abort_sigs;
		r = WaitSelect(sock + 1, rd ? &fds : NULL, rd ? NULL : &fds, NULL, &tv, &sigs);
		if (r > 0) return 1;
		if (r == 0) {
			if (sigs & c->abort_sigs) {
				/* Leave the signal set so the owner still sees it. */
				SetSignal(sigs & c->abort_sigs, sigs & c->abort_sigs);
				return ISC_ERR_ABORT;
			}
			return 0;
		}
		if (Errno() != B_EINTR) return ISC_ERR_NET;
	}
}

static int a_connect(void *ctx, const char *host, u32 port, u32 timeout_ms, long *sockp)
{
	isc_amiga_ctx *c = CTX(ctx);
	struct Library *SocketBase = c->SocketBase;
	struct sockaddr_in sa;
	ULONG addr;
	LONG s, one = 1, r, err = 0;
	LONG el = sizeof(err);

	if (!SocketBase) return ISC_ERR_NET;
	memset(&sa, 0, sizeof(sa));
	sa.sin_len = sizeof(sa);
	sa.sin_family = AF_INET;
	sa.sin_port = (UWORD)port;
	addr = inet_addr((STRPTR)host);
	if (addr == 0xFFFFFFFF) {
		struct hostent *he = gethostbyname((STRPTR)host);
		if (!he || !he->h_addr_list[0]) return ISC_ERR_NET;
		memcpy(&addr, he->h_addr_list[0], 4);
	}
	sa.sin_addr.s_addr = addr;

	s = socket(AF_INET, SOCK_STREAM, 0);
	if (s < 0) return ISC_ERR_NET;
	IoctlSocket(s, FIONBIO, (char *)&one);
	setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
	r = connect(s, (struct sockaddr *)&sa, sizeof(sa));
	if (r < 0) {
		int w;
		if (Errno() != B_EINPROGRESS) { CloseSocket(s); return ISC_ERR_NET; }
		w = sel(c, s, 0, timeout_ms);
		if (w != 1) { CloseSocket(s); return w == ISC_ERR_ABORT ? w : ISC_ERR_NET; }
		if (getsockopt(s, SOL_SOCKET, SO_ERROR, &err, &el) < 0 || err) { CloseSocket(s); return ISC_ERR_NET; }
	}
	*sockp = s;
	return ISC_OK;
}

static int a_send(void *ctx, long sock, const void *buf, u32 len, u32 timeout_ms)
{
	isc_amiga_ctx *c = CTX(ctx);
	struct Library *SocketBase = c->SocketBase;
	const UBYTE *p = (const UBYTE *)buf;
	while (len) {
		LONG n;
		int w = sel(c, sock, 0, timeout_ms);
		if (w == 0) return ISC_ERR_TIMEOUT;
		if (w < 0) return w;
		n = send(sock, p, len, 0);
		if (n < 0) {
			LONG e = Errno();
			if (e == B_EWOULDBLOCK || e == B_EINTR) continue;
			return ISC_ERR_NET;
		}
		p += n;
		len -= (u32)n;
	}
	return ISC_OK;
}

static int a_recv(void *ctx, long sock, void *buf, u32 len, u32 timeout_ms)
{
	isc_amiga_ctx *c = CTX(ctx);
	struct Library *SocketBase = c->SocketBase;
	UBYTE *p = (UBYTE *)buf;
	while (len) {
		LONG n;
		int w = sel(c, sock, 1, timeout_ms);
		if (w == 0) return ISC_ERR_TIMEOUT;
		if (w < 0) return w;
		n = recv(sock, p, len, 0);
		if (n == 0) return ISC_ERR_NET;
		if (n < 0) {
			LONG e = Errno();
			if (e == B_EWOULDBLOCK || e == B_EINTR) continue;
			return ISC_ERR_NET;
		}
		p += n;
		len -= (u32)n;
	}
	return ISC_OK;
}

static void a_close(void *ctx, long sock)
{
	struct Library *SocketBase = CTX(ctx)->SocketBase;
	if (SocketBase && sock >= 0) CloseSocket(sock);
}

static u32 a_now(void *ctx)
{
	struct DateStamp ds;
	(void)ctx;
	DateStamp(&ds);
	return (u32)((ds.ds_Days * 86400u + ds.ds_Minute * 60u) * 1000u + ds.ds_Tick * 20u);
}

static int a_sleep(void *ctx, u32 ms)
{
	isc_amiga_ctx *c = CTX(ctx);
	struct Library *SocketBase = c->SocketBase;
	struct bsd_timeval tv;
	ULONG sigs = c->abort_sigs;
	if (abort_now(c)) return 1;
	if (!SocketBase) { Delay(ms / 20 + 1); return abort_now(c); }
	ms_to_tv(&tv, ms);
	WaitSelect(0, NULL, NULL, NULL, &tv, &sigs);
	if (sigs & c->abort_sigs) SetSignal(sigs & c->abort_sigs, sigs & c->abort_sigs);
	return abort_now(c);
}

static int a_aborted(void *ctx)
{
	return abort_now(CTX(ctx));
}

static void a_log(void *ctx, int level, const char *msg)
{
	isc_amiga_ctx *c = CTX(ctx);
	if (c->log) c->log(c->log_ud, level, msg);
}

const isc_io amiga_io = { a_connect, a_send, a_recv, a_close, a_now, a_sleep, a_aborted, a_log };

LONG isc_amiga_wait(isc_amiga_ctx *c, long sock, ULONG sigs, ULONG *got)
{
	struct Library *SocketBase = c->SocketBase;
	bsd_fd_set fds;
	LONG r;
	ULONG s = sigs;
	BSD_FD_ZERO(&fds);
	BSD_FD_SET(sock, &fds);
	r = WaitSelect(sock + 1, &fds, NULL, NULL, NULL, &s);
	*got = s;
	if (r > 0) return 1;
	if (r == 0) return 0;
	return -1;
}
