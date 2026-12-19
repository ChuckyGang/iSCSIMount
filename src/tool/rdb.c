/* See rdb.h. Block layouts follow devices/hardblocks.h. */
#include "rdb.h"

#define ID_RDSK 0x5244534Bu
#define ID_PART 0x50415254u
#define ID_FSHD 0x46534844u
#define ID_LSEG 0x4C534547u
#define END_MARK 0xFFFFFFFFu
#define MAX_CHAIN 4096

static int checksum_ok(const u8 *b, u32 bs)
{
	u32 n = isc_get32(b + 4), sum = 0, i;
	if (n < 5 || n * 4 > bs) return 0;
	for (i = 0; i < n; i++) sum += isc_get32(b + i * 4);
	return sum == 0;
}

static int read_block(rdb_read_fn rd, void *ud, u32 bs, u32 blk, u8 *buf, u32 id)
{
	(void)bs;
	if (rd(ud, blk, 1, buf)) return -1;
	if (isc_get32(buf) != id || !checksum_ok(buf, bs)) return 1;
	return 0;
}

void rdb_dostype_text(u32 t, char *out, u32 size)
{
	u32 i, n = 0;
	char tmp[16];
	for (i = 0; i < 3; i++) {
		u8 c = (u8)(t >> (24 - i * 8));
		if (c >= 32 && c < 127) tmp[n++] = (char)c;
		else { isc_snprintf(tmp, sizeof(tmp), "0x%08x", t); isc_strlcpy(out, tmp, size); return; }
	}
	{
		u8 last = (u8)t;
		if (last < 10) { tmp[n++] = '\\'; tmp[n++] = (char)('0' + last); }
		else if (last >= 32 && last < 127) tmp[n++] = (char)last;
		else { isc_snprintf(tmp + n, sizeof(tmp) - n, "\\x%02x", last); n = isc_strlen(tmp); }
	}
	tmp[n] = 0;
	isc_strlcpy(out, tmp, size);
}

static void load_code(rdb_read_fn rd, void *ud, u32 bs, u8 *buf, rdb_alloc_fn alloc, rdb_fs *fs, u32 first)
{
	u32 blk, total = 0, n = 0, per;
	/* Pass 1: size of the chain. */
	for (blk = first; blk != END_MARK && n < MAX_CHAIN; n++) {
		if (read_block(rd, ud, bs, blk, buf, ID_LSEG)) return;
		per = isc_get32(buf + 4);
		if (per <= 5) return;
		total += (per - 5) * 4;
		blk = isc_get32(buf + 16);
	}
	if (!total || n >= MAX_CHAIN) return;
	fs->code = (u8 *)alloc(total);
	if (!fs->code) return;
	/* Pass 2: copy. */
	for (blk = first, n = 0; blk != END_MARK && n < MAX_CHAIN; n++) {
		if (read_block(rd, ud, bs, blk, buf, ID_LSEG)) { fs->code = NULL; fs->code_size = 0; return; }
		per = (isc_get32(buf + 4) - 5) * 4;
		if (fs->code_size + per > total) break;
		isc_memcpy(fs->code + fs->code_size, buf + 20, per);
		fs->code_size += per;
		blk = isc_get32(buf + 16);
	}
}

int rdb_read(rdb_read_fn rd, void *ud, u32 bs, u8 *buf, int want_code, rdb_alloc_fn alloc, rdb_info *out)
{
	u32 blk, rdsk = END_MARK, list, n;
	int r;

	isc_memset(out, 0, sizeof(*out));
	for (blk = 0; blk < 16; blk++) {
		r = read_block(rd, ud, bs, blk, buf, ID_RDSK);
		if (r < 0) return -1;
		if (blk == 0) {
			out->boot_dostype = isc_get32(buf);
			rdb_dostype_text(out->boot_dostype, out->boot_dostype_text, sizeof(out->boot_dostype_text));
		}
		if (r == 0) { rdsk = blk; break; }
	}
	if (rdsk == END_MARK) return 0;

	out->found = 1;
	out->rdb_block = rdsk;
	out->cylinders = isc_get32(buf + 64);
	out->sectors = isc_get32(buf + 68);
	out->heads = isc_get32(buf + 72);
	list = isc_get32(buf + 28);
	{
		u32 fslist = isc_get32(buf + 32);

		/* Partitions */
		for (blk = list, n = 0; blk != END_MARK && n < MAX_CHAIN && out->nparts < RDB_MAX_PARTS; n++) {
			rdb_part *p = &out->parts[out->nparts];
			u32 i, len, envn;
			if (read_block(rd, ud, bs, blk, buf, ID_PART)) break;
			p->flags = isc_get32(buf + 20);
			p->devflags = isc_get32(buf + 32);
			len = buf[36];
			if (len > 31) len = 31;
			isc_memcpy(p->name, buf + 37, len);
			p->name[len] = 0;
			envn = isc_get32(buf + 128) + 1;
			if (envn > RDB_ENV_MAX) envn = RDB_ENV_MAX;
			if (128 + envn * 4 > bs) envn = (bs - 128) / 4;
			for (i = 0; i < envn; i++) p->env[i] = isc_get32(buf + 128 + i * 4);
			p->envlen = envn;
			out->nparts++;
			blk = isc_get32(buf + 16);
		}

		/* Filesystems */
		for (blk = fslist, n = 0; blk != END_MARK && n < MAX_CHAIN && out->nfs < RDB_MAX_FS; n++) {
			rdb_fs *f = &out->fs[out->nfs];
			u32 next, seg;
			if (read_block(rd, ud, bs, blk, buf, ID_FSHD)) break;
			next = isc_get32(buf + 16);
			f->dostype = isc_get32(buf + 32);
			f->version = isc_get32(buf + 36);
			f->patchflags = isc_get32(buf + 40);
			f->type = isc_get32(buf + 44);
			f->task = isc_get32(buf + 48);
			f->lock = isc_get32(buf + 52);
			f->handler = isc_get32(buf + 56);
			f->stacksize = isc_get32(buf + 60);
			f->priority = (s32)isc_get32(buf + 64);
			f->startup = isc_get32(buf + 68);
			seg = isc_get32(buf + 72);
			f->globalvec = isc_get32(buf + 76);
			out->nfs++;
			if (want_code && alloc && seg != END_MARK)
				load_code(rd, ud, bs, buf, alloc, f, seg);
			blk = next;
		}
	}
	return 0;
}
