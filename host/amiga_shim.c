/* The few AmigaOS calls the host front ends use (host build). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "amiga_compat.h"

static LONG g_ioerr = 0;
void host_set_ioerr(LONG err) { g_ioerr = err; }
LONG IoErr(void) { return g_ioerr; }

APTR AllocVec(ULONG size, ULONG flags)
{
    void *p = malloc(size ? size : 1);
    if (p && (flags & MEMF_CLEAR)) memset(p, 0, size);
    return p;
}
void FreeVec(APTR p) { free(p); }
void PutStr(CONST_STRPTR s) { fputs(s, stdout); }
ULONG SetSignal(ULONG new_sig, ULONG mask) { (void)new_sig; (void)mask; return 0; }
void PrintFault(LONG code, CONST_STRPTR hdr) { fprintf(stdout, "%s: error %ld\n", hdr ? hdr : "", (long)code); }
