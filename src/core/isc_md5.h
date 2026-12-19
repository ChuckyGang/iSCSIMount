#ifndef ISC_MD5_H
#define ISC_MD5_H
#include "isc_types.h"

typedef struct isc_md5 {
	u32 h[4];
	u64 len;
	u8  buf[64];
} isc_md5;

void isc_md5_init(isc_md5 *c);
void isc_md5_update(isc_md5 *c, const void *data, u32 n);
void isc_md5_final(isc_md5 *c, u8 out[16]);

#endif
