/* See amiga_libc.h. Built with -fno-tree-loop-distribute-patterns so gcc
 * does not turn these loops into calls to themselves. */
#include "amiga_libc.h"

void *memcpy(void *d, const void *s, unsigned long n)
{
	unsigned char *dp = d;
	const unsigned char *sp = s;
	if (!(((unsigned long)dp | (unsigned long)sp) & 3)) {
		while (n >= 16) {
			((unsigned long *)dp)[0] = ((const unsigned long *)sp)[0];
			((unsigned long *)dp)[1] = ((const unsigned long *)sp)[1];
			((unsigned long *)dp)[2] = ((const unsigned long *)sp)[2];
			((unsigned long *)dp)[3] = ((const unsigned long *)sp)[3];
			dp += 16; sp += 16; n -= 16;
		}
	}
	while (n--) *dp++ = *sp++;
	return d;
}

void *memset(void *d, int c, unsigned long n)
{
	unsigned char *p = d;
	while (n--) *p++ = (unsigned char)c;
	return d;
}

void *memmove(void *d, const void *s, unsigned long n)
{
	unsigned char *dp = d;
	const unsigned char *sp = s;
	if (dp < sp) { while (n--) *dp++ = *sp++; }
	else { dp += n; sp += n; while (n--) *--dp = *--sp; }
	return d;
}

unsigned long strlen(const char *s)
{
	unsigned long n = 0;
	while (s[n]) n++;
	return n;
}
