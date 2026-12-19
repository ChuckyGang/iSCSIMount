/* Basic types and freestanding helpers shared by the Amiga build
 * (Bartman gcc, -nostdlib) and the Linux host build. Nothing in
 * src/core/ includes an AmigaOS or POSIX header: the platform plugs in
 * through struct isc_io (isc_session.h). */
#ifndef ISC_TYPES_H
#define ISC_TYPES_H

#include <stdarg.h>

typedef unsigned char      u8;
typedef unsigned short     u16;
typedef unsigned int       u32;   /* int is 32 bits on both m68k gcc and x86-64 */
typedef signed int         s32;
typedef unsigned long long u64;

#ifndef NULL
#define NULL ((void *)0)
#endif

/* Big-endian field access for PDU headers and SCSI data. */
static inline u16 isc_get16(const u8 *p) { return (u16)((p[0] << 8) | p[1]); }
static inline u32 isc_get24(const u8 *p) { return ((u32)p[0] << 16) | ((u32)p[1] << 8) | p[2]; }
static inline u32 isc_get32(const u8 *p)
{ return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | p[3]; }
static inline void isc_put16(u8 *p, u16 v) { p[0] = (u8)(v >> 8); p[1] = (u8)v; }
static inline void isc_put24(u8 *p, u32 v) { p[0] = (u8)(v >> 16); p[1] = (u8)(v >> 8); p[2] = (u8)v; }
static inline void isc_put32(u8 *p, u32 v)
{ p[0] = (u8)(v >> 24); p[1] = (u8)(v >> 16); p[2] = (u8)(v >> 8); p[3] = (u8)v; }

/* isc_util.c */
void   isc_memset(void *d, int c, u32 n);
void   isc_memcpy(void *d, const void *s, u32 n);
int    isc_memcmp(const void *a, const void *b, u32 n);
u32    isc_strlen(const char *s);
void   isc_strlcpy(char *d, const char *s, u32 size);
void   isc_strlcat(char *d, const char *s, u32 size);
int    isc_strcmp(const char *a, const char *b);
int    isc_strcasecmp(const char *a, const char *b);
int    isc_strncasecmp(const char *a, const char *b, u32 n);
/* Parses decimal, 0x/$ hex. Returns 0 on success, -1 on junk/overflow. */
int    isc_parse_u32(const char *s, u32 *out);
/* Mini vsnprintf: %s %d %u %x %X %c %% with optional '0', width and 'l'
 * (ignored: all integer args are 32-bit int). Always NUL-terminates. */
int    isc_vsnprintf(char *buf, u32 size, const char *fmt, va_list ap);
int    isc_snprintf(char *buf, u32 size, const char *fmt, ...);

#endif
