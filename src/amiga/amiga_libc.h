/* libc stand-ins for the -nostdlib Amiga builds (gcc emits calls to these
 * for struct copies and clears). */
#ifndef AMIGA_LIBC_H
#define AMIGA_LIBC_H
void *memcpy(void *d, const void *s, unsigned long n);
void *memset(void *d, int c, unsigned long n);
void *memmove(void *d, const void *s, unsigned long n);
unsigned long strlen(const char *s);
#endif
