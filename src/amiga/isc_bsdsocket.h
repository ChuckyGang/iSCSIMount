/* Minimal bsdsocket.library bindings for the Bartman -nostdlib toolchain
 * (same approach as multiping: the SDK's network headers want a C library
 * and its inline/bsdsocket.h does not assemble with this toolchain).
 * The calls take their base from a variable named SocketBase in scope,
 * so each task can use its own library base. */
#ifndef ISC_BSDSOCKET_H
#define ISC_BSDSOCKET_H

#include <exec/types.h>
#include <inline/macros.h>

#define AF_INET       2
#define SOCK_STREAM   1
#define IPPROTO_TCP   6
#define SOL_SOCKET    0xffff
#define SO_ERROR      0x1007
#define TCP_NODELAY   0x01
#define FIONBIO       0x8004667eUL          /* _IOW('f', 126, long) */
#define INADDR_NONE   0xffffffffUL

struct in_addr { ULONG s_addr; };

struct sockaddr_in {
	UBYTE sin_len;
	UBYTE sin_family;
	UWORD sin_port;
	struct in_addr sin_addr;
	UBYTE sin_zero[8];
};

struct sockaddr {
	UBYTE sa_len;
	UBYTE sa_family;
	UBYTE sa_data[14];
};

struct hostent {
	char  *h_name;
	char **h_aliases;
	LONG   h_addrtype;
	LONG   h_length;
	char **h_addr_list;
};

/* bsdsocket's struct timeval: two ULONGs, same layout as devices/timer.h. */
struct bsd_timeval { ULONG tv_sec; ULONG tv_usec; };

typedef struct { ULONG fds_bits[2]; } bsd_fd_set;          /* FD_SETSIZE 64 */
#define BSD_FD_ZERO(s)     ((s)->fds_bits[0] = (s)->fds_bits[1] = 0)
#define BSD_FD_SET(n, s)   ((s)->fds_bits[(n) >> 5] |= 1UL << ((n) & 31))

#define socket(dom, type, proto) \
	LP3(30, LONG, socket, LONG, (dom), d0, LONG, (type), d1, LONG, (proto), d2, , SocketBase)
#define connect(s, name, len) \
	LP3(54, LONG, connect, LONG, (s), d0, const struct sockaddr *, (name), a0, LONG, (len), d1, , SocketBase)
#define send(s, buf, len, flags) \
	LP4(66, LONG, send, LONG, (s), d0, const UBYTE *, (buf), a0, LONG, (len), d1, LONG, (flags), d2, , SocketBase)
#define recv(s, buf, len, flags) \
	LP4(78, LONG, recv, LONG, (s), d0, UBYTE *, (buf), a0, LONG, (len), d1, LONG, (flags), d2, , SocketBase)
#define setsockopt(s, level, name, val, len) \
	LP5(90, LONG, setsockopt, LONG, (s), d0, LONG, (level), d1, LONG, (name), d2, const void *, (val), a0, \
	    LONG, (len), d3, , SocketBase)
#define getsockopt(s, level, name, val, lenp) \
	LP5(96, LONG, getsockopt, LONG, (s), d0, LONG, (level), d1, LONG, (name), d2, void *, (val), a0, \
	    LONG *, (lenp), a1, , SocketBase)
#define IoctlSocket(s, req, arg) \
	LP3(114, LONG, IoctlSocket, LONG, (s), d0, ULONG, (req), d1, char *, (arg), a0, , SocketBase)
#define CloseSocket(s) \
	LP1(120, LONG, CloseSocket, LONG, (s), d0, , SocketBase)
#define WaitSelect(nfds, r, w, e, tv, sigs) \
	LP6(126, LONG, WaitSelect, LONG, (nfds), d0, bsd_fd_set *, (r), a0, bsd_fd_set *, (w), a1, \
	    bsd_fd_set *, (e), a2, struct bsd_timeval *, (tv), a3, ULONG *, (sigs), d1, , SocketBase)
#define Errno() \
	LP0(162, LONG, Errno, , SocketBase)
#define inet_addr(cp) \
	LP1(180, ULONG, inet_addr, const char *, (cp), a0, , SocketBase)
#define gethostbyname(name) \
	LP1(210, struct hostent *, gethostbyname, const char *, (name), a0, , SocketBase)
#define gethostname(name, len) \
	LP2(282, LONG, gethostname, char *, (name), a0, LONG, (len), d0, , SocketBase)

#endif
