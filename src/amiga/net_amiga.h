/* isc_io on top of bsdsocket.library (Roadshow, AmiTCP, Miami, UAE's
 * emulated bsdsocket). Sockets belong to the task that opened the library,
 * so every task using the core has its own isc_amiga_ctx. */
#ifndef NET_AMIGA_H
#define NET_AMIGA_H

#include <exec/types.h>
#include "isc_session.h"

typedef struct isc_amiga_ctx {
	struct Library *SocketBase;     /* opened by the owning task */
	ULONG abort_sigs;               /* signals that break any wait (e.g. SIGBREAKF_CTRL_C) */
	volatile LONG *abort_flag;      /* optional: nonzero = abort */
	void (*log)(void *ud, int level, const char *msg);
	void *log_ud;
} isc_amiga_ctx;

extern const isc_io amiga_io;

/* Wait until the socket is readable or any of sigs arrive.
 * Returns 1 readable, 0 signal, -1 error. *got = signals received. */
LONG isc_amiga_wait(isc_amiga_ctx *c, long sock, ULONG sigs, ULONG *got);

#endif
