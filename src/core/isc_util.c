/* Freestanding string/format helpers (no libc on the Amiga build). */
#include "isc_types.h"

__attribute__((optimize("no-tree-loop-distribute-patterns")))
void isc_memset(void *d, int c, u32 n)
{
	u8 *p = (u8 *)d;
	while (n--) *p++ = (u8)c;
}

__attribute__((optimize("no-tree-loop-distribute-patterns")))
void isc_memcpy(void *d, const void *s, u32 n)
{
	u8 *dp = (u8 *)d;
	const u8 *sp = (const u8 *)s;
	/* Longword copy when both are aligned: Data-In payloads land here
	 * only for small PDUs, but it costs nothing. */
	if (!(((unsigned long)dp | (unsigned long)sp) & 3)) {
		while (n >= 4) { *(u32 *)dp = *(const u32 *)sp; dp += 4; sp += 4; n -= 4; }
	}
	while (n--) *dp++ = *sp++;
}

int isc_memcmp(const void *a, const void *b, u32 n)
{
	const u8 *x = (const u8 *)a, *y = (const u8 *)b;
	for (; n; n--, x++, y++)
		if (*x != *y) return *x < *y ? -1 : 1;
	return 0;
}

__attribute__((optimize("no-tree-loop-distribute-patterns")))
u32 isc_strlen(const char *s)
{
	u32 n = 0;
	while (s[n]) n++;
	return n;
}

void isc_strlcpy(char *d, const char *s, u32 size)
{
	u32 i = 0;
	if (!size) return;
	while (s[i] && i + 1 < size) { d[i] = s[i]; i++; }
	d[i] = 0;
}

void isc_strlcat(char *d, const char *s, u32 size)
{
	u32 n = isc_strlen(d);
	if (n < size) isc_strlcpy(d + n, s, size - n);
}

int isc_strcmp(const char *a, const char *b)
{
	while (*a && *a == *b) { a++; b++; }
	return (u8)*a - (u8)*b;
}

static int lc(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

int isc_strcasecmp(const char *a, const char *b)
{
	while (*a && lc((u8)*a) == lc((u8)*b)) { a++; b++; }
	return lc((u8)*a) - lc((u8)*b);
}

int isc_strncasecmp(const char *a, const char *b, u32 n)
{
	for (; n; n--, a++, b++) {
		int d = lc((u8)*a) - lc((u8)*b);
		if (d || !*a) return d;
	}
	return 0;
}

int isc_parse_u32(const char *s, u32 *out)
{
	u32 v = 0, base = 10;
	int any = 0;
	if (s[0] == '$') { base = 16; s++; }
	else if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) { base = 16; s += 2; }
	for (; *s; s++) {
		u32 d;
		if (*s >= '0' && *s <= '9') d = (u32)(*s - '0');
		else if (base == 16 && lc((u8)*s) >= 'a' && lc((u8)*s) <= 'f') d = (u32)(lc((u8)*s) - 'a' + 10);
		else return -1;
		if (v > (0xFFFFFFFFu - d) / base) return -1;
		v = v * base + d;
		any = 1;
	}
	if (!any) return -1;
	*out = v;
	return 0;
}

int isc_vsnprintf(char *buf, u32 size, const char *fmt, va_list ap)
{
	u32 pos = 0;
#define PUT(ch) do { if (pos + 1 < size) buf[pos] = (char)(ch); pos++; } while (0)
	for (; *fmt; fmt++) {
		char tmp[12];
		const char *s;
		u32 width = 0, len, v, base;
		int zero = 0, neg = 0, left = 0, upper = 0;
		if (*fmt != '%') { PUT(*fmt); continue; }
		fmt++;
		if (*fmt == '-') { left = 1; fmt++; }
		if (*fmt == '0') { zero = 1; fmt++; }
		while (*fmt >= '0' && *fmt <= '9') width = width * 10 + (u32)(*fmt++ - '0');
		while (*fmt == 'l') fmt++;
		switch (*fmt) {
		case 's':
			s = va_arg(ap, const char *);
			if (!s) s = "(null)";
			len = isc_strlen(s);
			if (!left) while (width > len) { PUT(' '); width--; }
			while (*s) PUT(*s++);
			while (width > len) { PUT(' '); width--; }
			continue;
		case 'c':
			PUT(va_arg(ap, int));
			continue;
		case 'd': {
			s32 sv = va_arg(ap, s32);
			if (sv < 0) { neg = 1; v = (u32)(-(sv + 1)) + 1; } else v = (u32)sv;
			base = 10;
			break;
		}
		case 'u': v = va_arg(ap, u32); base = 10; break;
		case 'X': upper = 1; /* fall through */
		case 'x': v = va_arg(ap, u32); base = 16; break;
		case '%': PUT('%'); continue;
		case 0: fmt--; continue;
		default: PUT('%'); PUT(*fmt); continue;
		}
		len = 0;
		do {
			u32 d = v % base;
			tmp[len++] = (char)(d < 10 ? '0' + d : (upper ? 'A' : 'a') + d - 10);
			v /= base;
		} while (v);
		{
			u32 total = len + (u32)neg;
			u32 pad = width > total ? width - total : 0, i;
			if (!left && !zero) for (i = 0; i < pad; i++) PUT(' ');
			if (neg) PUT('-');
			if (!left && zero) for (i = 0; i < pad; i++) PUT('0');
			while (len) PUT(tmp[--len]);
			if (left) for (i = 0; i < pad; i++) PUT(' ');
		}
	}
	if (size) buf[pos < size ? pos : size - 1] = 0;
#undef PUT
	return (int)pos;
}

int isc_snprintf(char *buf, u32 size, const char *fmt, ...)
{
	va_list ap;
	int r;
	va_start(ap, fmt);
	r = isc_vsnprintf(buf, size, fmt, ap);
	va_end(ap);
	return r;
}
