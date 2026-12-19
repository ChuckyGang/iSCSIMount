/* isc_io for Linux: blocking-with-poll() TCP sockets. Used by the host
 * CLI, the host GUI and the tests. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "net_posix.h"

volatile int posix_abort_flag;

static int p_connect(void *ctx, const char *host, u32 port, u32 timeout_ms, long *sock)
{
	struct addrinfo hints, *res, *ai;
	char ports[12];
	int fd = -1, one = 1;
	(void)ctx;
	memset(&hints, 0, sizeof(hints));
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_STREAM;
	snprintf(ports, sizeof(ports), "%u", port);
	if (getaddrinfo(host, ports, &hints, &res)) return ISC_ERR_NET;
	for (ai = res; ai; ai = ai->ai_next) {
		struct pollfd pfd;
		int err = 0;
		socklen_t el = sizeof(err);
		fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
		if (fd < 0) continue;
		fcntl(fd, F_SETFL, O_NONBLOCK);
		if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) break;
		if (errno == EINPROGRESS) {
			pfd.fd = fd; pfd.events = POLLOUT;
			if (poll(&pfd, 1, (int)timeout_ms) == 1 &&
			    !getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el) && !err)
				break;
		}
		close(fd);
		fd = -1;
	}
	freeaddrinfo(res);
	if (fd < 0) return ISC_ERR_NET;
	setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
	*sock = fd;
	return ISC_OK;
}

static int wait_fd(int fd, short ev, u32 timeout_ms)
{
	struct pollfd pfd;
	u32 waited = 0;
	pfd.fd = fd;
	pfd.events = ev;
	/* Poll in slices so an abort request is noticed. */
	for (;;) {
		int r;
		if (posix_abort_flag) return ISC_ERR_ABORT;
		r = poll(&pfd, 1, 100);
		if (r > 0) return ISC_OK;
		if (r < 0 && errno != EINTR) return ISC_ERR_NET;
		waited += 100;
		if (waited >= timeout_ms) return ISC_ERR_TIMEOUT;
	}
}

static int p_send(void *ctx, long sock, const void *buf, u32 len, u32 timeout_ms)
{
	const char *p = buf;
	(void)ctx;
	while (len) {
		ssize_t n;
		int rc = wait_fd((int)sock, POLLOUT, timeout_ms);
		if (rc) return rc;
		n = send((int)sock, p, len, MSG_NOSIGNAL);
		if (n < 0) { if (errno == EAGAIN || errno == EINTR) continue; return ISC_ERR_NET; }
		p += n;
		len -= (u32)n;
	}
	return ISC_OK;
}

static int p_recv(void *ctx, long sock, void *buf, u32 len, u32 timeout_ms)
{
	char *p = buf;
	(void)ctx;
	while (len) {
		ssize_t n;
		int rc = wait_fd((int)sock, POLLIN, timeout_ms);
		if (rc) return rc;
		n = recv((int)sock, p, len, 0);
		if (n == 0) return ISC_ERR_NET;
		if (n < 0) { if (errno == EAGAIN || errno == EINTR) continue; return ISC_ERR_NET; }
		p += n;
		len -= (u32)n;
	}
	return ISC_OK;
}

static void p_close(void *ctx, long sock)
{
	(void)ctx;
	close((int)sock);
}

static u32 p_now(void *ctx)
{
	struct timespec ts;
	(void)ctx;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (u32)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

static int p_sleep(void *ctx, u32 ms)
{
	(void)ctx;
	while (ms) {
		u32 s = ms > 50 ? 50 : ms;
		if (posix_abort_flag) return 1;
		usleep(s * 1000);
		ms -= s;
	}
	return posix_abort_flag;
}

static int p_aborted(void *ctx)
{
	(void)ctx;
	return posix_abort_flag;
}

static void p_log(void *ctx, int level, const char *msg)
{
	(void)ctx;
	fprintf(stderr, "[%s] %s\n", level == ISC_LOG_ERR ? "err" : level == ISC_LOG_INFO ? "info" : "dbg", msg);
}

const isc_io posix_io = { p_connect, p_send, p_recv, p_close, p_now, p_sleep, p_aborted, p_log };
