/* plat.h on AmigaOS: iscsi.device for block access, DOS for mounting.
 *
 * Mounting is what the boot strap does for an RDB disk: MakeDosNode from
 * the partition's DosEnvec, the handler from FileSystem.resource (loaded
 * from the RDB's FSHD/LSEG into the resource if the system has none for
 * the DosType), AddDosNode with ADNF_STARTPROC. Unmounting asks each
 * handler to quit with ACTION_DIE, which fails while files are open. */
#include <exec/types.h>
#include <exec/memory.h>
#include <exec/execbase.h>
#include <exec/io.h>
#include <exec/resident.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/filehandler.h>
#include <resources/filesysres.h>
#include <libraries/expansion.h>
#include <devices/trackdisk.h>
#include <devices/timer.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/expansion.h>

#include "plat.h"
#include "isc_conf.h"
#include "net_amiga.h"
#include "iscsi_dev.h"

extern struct ExecBase *SysBase;
extern struct DosLibrary *DOSBase;
struct ExpansionBase *ExpansionBase = NULL;   /* opened on first mount */

static void set_err(char *err, u32 errsz, const char *msg) { isc_strlcpy(err, msg, errsz); }

/* ---------------------------------------------------------------- memory */

void *plat_alloc(u32 size) { return AllocVec(size ? size : 1, MEMF_PUBLIC | MEMF_CLEAR); }
void plat_free(void *p) { if (p) FreeVec(p); }
void plat_puts(const char *s) { PutStr((CONST_STRPTR)s); }

u32 plat_random(void)
{
	struct DateStamp ds;
	u32 v;
	DateStamp(&ds);
	v = (u32)ds.ds_Tick * 2654435761u ^ (u32)ds.ds_Minute << 7 ^ (u32)ds.ds_Days << 17;
	v ^= (u32)FindTask(NULL) ^ SysBase->DispCount ^ (SysBase->IdleCount << 11);
	return v;
}

void plat_sleep(u32 seconds)
{
	u32 i;
	for (i = 0; i < seconds * 5; i++) {
		if (SetSignal(0, 0) & SIGBREAKF_CTRL_C) return;
		Delay(10);
	}
}

int plat_startup_installed(void)
{
	BPTR l = Lock((CONST_STRPTR)"SYS:WBStartup/iSCSIStartup", ACCESS_READ);
	if (!l) return 0;
	UnLock(l);
	return 1;
}

int plat_break(void) { return (SetSignal(0, SIGBREAKF_CTRL_C) & SIGBREAKF_CTRL_C) != 0; }

/* --------------------------------------------------------------- network */

/* Signals that break a network wait. iSCSIStartup adds its commodities port,
 * so Exchange never has to wait for a connect to time out. */
ULONG plat_abort_sigs = SIGBREAKF_CTRL_C;

void *plat_net_new(char *err, u32 errsz)
{
	isc_amiga_ctx *c = (isc_amiga_ctx *)plat_alloc(sizeof(*c));
	if (!c) { set_err(err, errsz, "out of memory"); return NULL; }
	c->SocketBase = OpenLibrary((CONST_STRPTR)"bsdsocket.library", 3);
	if (!c->SocketBase) {
		set_err(err, errsz, "no TCP/IP stack is running (bsdsocket.library)");
		plat_free(c);
		return NULL;
	}
	c->abort_sigs = plat_abort_sigs;
	return c;
}

void plat_net_free(void *ctx)
{
	isc_amiga_ctx *c = (isc_amiga_ctx *)ctx;
	if (!c) return;
	if (c->SocketBase) CloseLibrary(c->SocketBase);
	plat_free(c);
}

const isc_io *plat_io(void) { return &amiga_io; }

void plat_net_set_abort(void *ctx, volatile s32 *flag)
{
	if (ctx) ((isc_amiga_ctx *)ctx)->abort_flag = (volatile LONG *)flag;
}

/* ---------------------------------------------------------------- config */

const char *plat_conf_name(void) { return ISC_CONF_NAME; }

int plat_conf_load(char *buf, u32 size, u32 *len, char *err, u32 errsz)
{
	BPTR fh = Open((CONST_STRPTR)ISC_CONF_NAME, MODE_OLDFILE);
	LONG n;
	*len = 0;
	if (!fh) return 0;          /* no file yet */
	n = Read(fh, buf, (LONG)size);
	Close(fh);
	if (n < 0) {
		isc_snprintf(err, errsz, "cannot read %s (error %d)", ISC_CONF_NAME, (s32)IoErr());
		return -1;
	}
	*len = (u32)n;
	return 0;
}

/* Write a new file next to it, then swap, so a full disk or a crash
 * never leaves half a config. */
int plat_conf_save(const char *buf, u32 len, char *err, u32 errsz)
{
	static const char tmp[] = ISC_CONF_NAME ".new";
	BPTR fh = Open((CONST_STRPTR)tmp, MODE_NEWFILE);
	LONG n;
	if (!fh) {
		isc_snprintf(err, errsz, "cannot write %s (error %d)", tmp, (s32)IoErr());
		return -1;
	}
	n = Write(fh, (APTR)buf, (LONG)len);
	Close(fh);
	if (n != (LONG)len) {
		DeleteFile((CONST_STRPTR)tmp);
		isc_snprintf(err, errsz, "cannot write %s: disk full?", tmp);
		return -1;
	}
	DeleteFile((CONST_STRPTR)ISC_CONF_NAME);
	if (!Rename((CONST_STRPTR)tmp, (CONST_STRPTR)ISC_CONF_NAME)) {
		isc_snprintf(err, errsz, "cannot rename %s (error %d)", tmp, (s32)IoErr());
		return -1;
	}
	return 0;
}

/* ----------------------------------------------------------------- units */

typedef struct aunit {
	struct MsgPort *port;
	struct IOStdReq *io;
	u32 bs;
	u64 blocks;
} aunit;

/* iscsi.device travels inside iSCSIMount (obj/devblob.c, made from
 * out/iscsi.device at build time): nothing to install in DEVS:. When no
 * iscsi.device is in memory yet, load ours the way the system loads a
 * device from disk: LoadSeg, find the RomTag, InitResident (which also
 * does AddDevice). It stays until an expunge, like any device. */
extern const unsigned char iscsi_device_bin[];
extern const unsigned long iscsi_device_bin_size;
static BPTR loadseg_mem(const u8 *data, u32 size);

static struct Resident *find_romtag(BPTR seg)
{
	while (seg) {
		ULONG *p = (ULONG *)BADDR(seg);
		u32 bytes = p[-1] - 8, i;
		UWORD *w = (UWORD *)(p + 1);
		for (i = 0; i + sizeof(struct Resident) <= bytes; i += 2, w++)
			if (*w == RTC_MATCHWORD && ((struct Resident *)w)->rt_MatchTag == (struct Resident *)w)
				return (struct Resident *)w;
		seg = (BPTR)p[0];
	}
	return NULL;
}

static int ensure_device(char *err, u32 errsz)
{
	struct Node *n;
	struct Resident *rt;
	BPTR seg;
	Forbid();
	n = FindName(&SysBase->DeviceList, (CONST_STRPTR)ISCSI_DEVNAME);
	Permit();
	if (n) return 0;
	seg = loadseg_mem(iscsi_device_bin, (u32)iscsi_device_bin_size);
	if (!seg) { set_err(err, errsz, "cannot load iscsi.device (no room in T: or RAM:?)"); return -1; }
	rt = find_romtag(seg);
	if (!rt) { UnLoadSeg(seg); set_err(err, errsz, "built-in iscsi.device is damaged"); return -1; }
	/* InitResident runs the device's init (MakeLibrary, AddDevice); on
	 * failure the segment is ours to unload. */
	if (!InitResident(rt, seg)) UnLoadSeg(seg);
	Forbid();
	n = FindName(&SysBase->DeviceList, (CONST_STRPTR)ISCSI_DEVNAME);
	Permit();
	if (!n) { set_err(err, errsz, "iscsi.device did not start (out of memory?)"); return -1; }
	return 0;
}

/* Why did OpenDevice fail? Do the same login here and report its error. */
static void diagnose(u32 unit, char *err, u32 errsz)
{
	u32 len;
	char *text = (char *)plat_alloc(16384);
	isc_config *cfg = (isc_config *)plat_alloc(sizeof(isc_config));
	isc_session *s = (isc_session *)plat_alloc(sizeof(isc_session));
	u8 *scratch = (u8 *)plat_alloc(16384);
	void *net = NULL;
	set_err(err, errsz, "iscsi.device could not open the unit");
	if (!text || !cfg || !s || !scratch) goto out;
	if (plat_conf_load(text, 16383, &len, err, errsz)) goto out;
	text[len] = 0;
	if (isc_conf_unit(text, len, unit, cfg, err, errsz) != 1) goto out;
	net = plat_net_new(err, errsz);
	if (!net) goto out;
	cfg->reconnect = 1;
	isc_init(s, cfg, &amiga_io, net, scratch, 16384, plat_random());
	if (isc_login(s) != ISC_OK) {
		if (!isc_strncasecmp(s->err, "login refused: this initiator", 29))
			isc_snprintf(err, errsz, "The NAS does not allow this Amiga. Allow the initiator name %s on the NAS.",
			             cfg->initiator);
		else
			isc_strlcpy(err, s->err, errsz);
	}
	isc_drop(s);
out:
	plat_net_free(net);
	plat_free(scratch);
	plat_free(s);
	plat_free(cfg);
	plat_free(text);
}

void *plat_unit_open(u32 unit, char *err, u32 errsz)
{
	aunit *h = (aunit *)plat_alloc(sizeof(*h));
	struct IscsiStatus *st;
	if (!h) { set_err(err, errsz, "out of memory"); return NULL; }
	if (ensure_device(err, errsz)) { plat_free(h); return NULL; }
	h->port = CreateMsgPort();
	h->io = h->port ? (struct IOStdReq *)CreateIORequest(h->port, sizeof(struct IOStdReq)) : NULL;
	if (!h->io) {
		if (h->port) DeleteMsgPort(h->port);
		plat_free(h);
		set_err(err, errsz, "out of memory");
		return NULL;
	}
	if (OpenDevice((CONST_STRPTR)ISCSI_DEVNAME, unit, (struct IORequest *)h->io, 0)) {
		DeleteIORequest((struct IORequest *)h->io);
		DeleteMsgPort(h->port);
		plat_free(h);
		diagnose(unit, err, errsz);
		return NULL;
	}
	st = (struct IscsiStatus *)plat_alloc(sizeof(*st));
	if (st) {
		h->io->io_Command = ISCSICMD_STATUS;
		h->io->io_Data = st;
		h->io->io_Length = sizeof(*st);
		if (DoIO((struct IORequest *)h->io) == 0) {
			h->bs = st->is_BlockSize;
			h->blocks = ((u64)st->is_BlocksHi << 32) | st->is_BlocksLo;
		}
		plat_free(st);
	}
	if (!h->bs) h->bs = 512;
	return h;
}

void plat_unit_geometry(void *p, u32 *bs, u64 *blocks)
{
	aunit *h = (aunit *)p;
	*bs = h->bs;
	*blocks = h->blocks;
}

int plat_unit_read(void *p, u32 lba, u32 count, u8 *buf)
{
	aunit *h = (aunit *)p;
	u64 off = lba;
	u32 b;
	for (b = h->bs; b > 1; b >>= 1) off <<= 1;    /* block sizes are powers of two */
	h->io->io_Data = buf;
	h->io->io_Length = count * h->bs;
	h->io->io_Offset = (ULONG)off;
	if (off >> 32) {
		h->io->io_Command = TD_READ64;
		h->io->io_Actual = (ULONG)(off >> 32);
	} else {
		h->io->io_Command = CMD_READ;
	}
	return DoIO((struct IORequest *)h->io) ? -1 : 0;
}

void plat_unit_close(void *p)
{
	aunit *h = (aunit *)p;
	CloseDevice((struct IORequest *)h->io);
	DeleteIORequest((struct IORequest *)h->io);
	DeleteMsgPort(h->port);
	plat_free(h);
}

/* --------------------------------------------------------------- mounting */

static int name_in_use(const char *name)
{
	struct DosList *dl = LockDosList(LDF_DEVICES | LDF_READ);
	struct DosList *f = FindDosEntry(dl, (CONST_STRPTR)name, LDF_DEVICES);
	UnLockDosList(LDF_DEVICES | LDF_READ);
	return f != NULL;
}

/* BSTR (length byte, chars; boot mounts may count a trailing NUL) == C string? */
static int bstr_eq(const UBYTE *b, const char *s)
{
	u32 len, i;
	if (!b) return 0;
	len = b[0];
	if (len && b[len] == 0) len--;
	for (i = 0; i < len; i++) {
		char a = (char)b[1 + i], c = s[i];
		if (a >= 'A' && a <= 'Z') a += 32;
		if (c >= 'A' && c <= 'Z') c += 32;
		if (!c || a != c) return 0;
	}
	return s[len] == 0;
}

/* Is this DOS device on iscsi.device, unit? */
static int on_unit(struct DosList *dl, u32 unit)
{
	struct FileSysStartupMsg *fssm;
	if ((ULONG)dl->dol_misc.dol_handler.dol_Startup < 1024) return 0;
	fssm = (struct FileSysStartupMsg *)BADDR(dl->dol_misc.dol_handler.dol_Startup);
	if (!fssm || (ULONG)fssm->fssm_Device < 256 || fssm->fssm_Unit != unit) return 0;
	return bstr_eq((const UBYTE *)BADDR(fssm->fssm_Device), ISCSI_DEVNAME);
}

static void bname(struct DosList *dl, char *out, u32 size)
{
	const UBYTE *b = (const UBYTE *)BADDR(dl->dol_Name);
	u32 n = b ? b[0] : 0;
	if (n && b[n] == 0) n--;
	if (n > size - 1) n = size - 1;
	if (n) isc_memcpy(out, b + 1, n);
	out[n] = 0;
}

int plat_mounted(u32 unit, char *names, u32 size)
{
	struct DosList *dl = LockDosList(LDF_DEVICES | LDF_READ);
	int c = 0;
	char n[40];
	names[0] = 0;
	while ((dl = NextDosEntry(dl, LDF_DEVICES)) != NULL) {
		if (!on_unit(dl, unit)) continue;
		bname(dl, n, sizeof(n));
		if (c) isc_strlcat(names, " ", size);
		isc_strlcat(names, n, size);
		isc_strlcat(names, ":", size);
		c++;
	}
	UnLockDosList(LDF_DEVICES | LDF_READ);
	return c;
}

static int fs_known(u32 dostype)
{
	struct FileSysResource *fsr = (struct FileSysResource *)OpenResource((CONST_STRPTR)"FileSystem.resource");
	struct FileSysEntry *fse;
	int found = 0;
	if (!fsr) return 0;
	Forbid();
	for (fse = (struct FileSysEntry *)fsr->fsr_FileSysEntries.lh_Head; fse->fse_Node.ln_Succ;
	     fse = (struct FileSysEntry *)fse->fse_Node.ln_Succ)
		if (fse->fse_DosType == dostype) { found = 1; break; }
	Permit();
	return found;
}

/* Relocate LSEG hunk data by way of a temp file and the OS LoadSeg (the
 * InternalLoadSeg hooks take register arguments). */
static BPTR loadseg_mem(const u8 *data, u32 size)
{
	static const char *const paths[] = { "T:iscsimount.fs", "RAM:iscsimount.fs" };
	int i;
	for (i = 0; i < 2; i++) {
		BPTR fh = Open((CONST_STRPTR)paths[i], MODE_NEWFILE), seg;
		LONG wr;
		if (!fh) continue;
		wr = Write(fh, (APTR)data, (LONG)size);
		Close(fh);
		seg = wr == (LONG)size ? LoadSeg((CONST_STRPTR)paths[i]) : 0;
		DeleteFile((CONST_STRPTR)paths[i]);
		if (seg) return seg;
	}
	return 0;
}

/* Make sure FileSystem.resource has a filesystem for dostype; load it
 * from the RDB if not. The entry stays until reboot, as with the boot
 * strap. FFS is in ROM for every DOS\x type. */
static int ensure_fs(const rdb_info *rdb, u32 dostype, char *err, u32 errsz)
{
	struct FileSysResource *fsr;
	struct FileSysEntry *fse;
	const rdb_fs *f = NULL;
	char *name;
	char dts[16];
	BPTR seg;
	int i;

	if ((dostype & 0xFFFFFF00u) == 0x444F5300u || fs_known(dostype)) return 0;
	rdb_dostype_text(dostype, dts, sizeof(dts));
	for (i = 0; i < rdb->nfs; i++)
		if (rdb->fs[i].dostype == dostype && rdb->fs[i].code_size) { f = &rdb->fs[i]; break; }
	if (!f) {
		isc_snprintf(err, errsz, "no %s filesystem on this Amiga or on the disk", dts);
		return -1;
	}
	fsr = (struct FileSysResource *)OpenResource((CONST_STRPTR)"FileSystem.resource");
	seg = loadseg_mem(f->code, f->code_size);
	if (!fsr || !seg) {
		if (seg) UnLoadSeg(seg);
		isc_snprintf(err, errsz, "cannot load the %s filesystem from the disk", dts);
		return -1;
	}
	fse = (struct FileSysEntry *)AllocMem(sizeof(*fse), MEMF_PUBLIC | MEMF_CLEAR);
	name = (char *)AllocMem(16, MEMF_PUBLIC);
	if (!fse || !name) {
		if (fse) FreeMem(fse, sizeof(*fse));
		if (name) FreeMem(name, 16);
		UnLoadSeg(seg);
		set_err(err, errsz, "out of memory");
		return -1;
	}
	isc_strlcpy(name, "iSCSIMount", 16);
	fse->fse_Node.ln_Name = name;
	fse->fse_DosType = dostype;
	fse->fse_Version = f->version;
	fse->fse_PatchFlags = f->patchflags ? f->patchflags : 0x0180;
	fse->fse_Type = f->type;
	fse->fse_Task = f->task;
	fse->fse_Lock = f->lock;
	fse->fse_Handler = f->handler;
	fse->fse_StackSize = f->stacksize ? f->stacksize : 4096;
	fse->fse_Priority = f->priority;
	fse->fse_Startup = f->startup;
	fse->fse_SegList = seg;
	fse->fse_GlobalVec = f->globalvec ? (BPTR)f->globalvec : (BPTR)-1;
	Forbid();
	AddHead(&fsr->fsr_FileSysEntries, &fse->fse_Node);
	Permit();
	return 0;
}

/* Copy what the filesystem's PatchFlags ask for into the DeviceNode.
 * Pass 1 exact DosType; pass 2 any FFS entry for a DOS\x type. */
static int patch_node(struct DeviceNode *node, u32 dostype)
{
	struct FileSysResource *fsr = (struct FileSysResource *)OpenResource((CONST_STRPTR)"FileSystem.resource");
	struct FileSysEntry *fse, *hit = NULL;
	int pass;
	u32 p;
	if (!fsr) return -1;
	Forbid();
	for (pass = 0; pass < 2 && !hit; pass++)
		for (fse = (struct FileSysEntry *)fsr->fsr_FileSysEntries.lh_Head; fse->fse_Node.ln_Succ;
		     fse = (struct FileSysEntry *)fse->fse_Node.ln_Succ) {
			if (pass == 0 ? fse->fse_DosType == dostype
			              : ((dostype & 0xFFFFFF00u) == 0x444F5300u &&
			                 (fse->fse_DosType & 0xFFFFFF00u) == 0x444F5300u)) {
				hit = fse;
				break;
			}
		}
	if (hit) {
		p = hit->fse_PatchFlags;
		if (p & 0x0001) node->dn_Type = hit->fse_Type;
		if (p & 0x0002) node->dn_Task = (struct MsgPort *)hit->fse_Task;
		if (p & 0x0004) node->dn_Lock = hit->fse_Lock;
		if (p & 0x0008) node->dn_Handler = hit->fse_Handler;
		if (p & 0x0010) node->dn_StackSize = hit->fse_StackSize;
		if (p & 0x0020) node->dn_Priority = hit->fse_Priority;
		if (p & 0x0040) node->dn_Startup = hit->fse_Startup;
		if (p & 0x0080) node->dn_SegList = hit->fse_SegList;
		if (p & 0x0100) node->dn_GlobalVec = hit->fse_GlobalVec;
		if (!(p & 0x0100) && node->dn_GlobalVec == 0) node->dn_GlobalVec = (BPTR)-1;
	}
	Permit();
	return hit ? 0 : -1;
}

int plat_mount(u32 unit, const rdb_info *rdb, const rdb_part *p, char *name, u32 namesz,
               char *err, u32 errsz)
{
	ULONG pkt[4 + RDB_ENV_MAX];
	struct DeviceNode *node;
	u32 i, n = p->envlen, dostype;

	if (n < 17 || p->env[RDE_TABLESIZE] < RDE_DOSTYPE) {
		set_err(err, errsz, "the partition has an incomplete DosEnvec");
		return -1;
	}
	dostype = p->env[RDE_DOSTYPE];
	if (!ExpansionBase) ExpansionBase = (struct ExpansionBase *)OpenLibrary((CONST_STRPTR)"expansion.library", 36);
	if (!ExpansionBase) { set_err(err, errsz, "cannot open expansion.library V36"); return -1; }
	if (ensure_fs(rdb, dostype, err, errsz)) return -1;

	/* A taken name (a local DH0:, say) gets _1, _2, ... */
	if (!name[0] || name_in_use(name)) {
		char alt[40];
		for (i = 1; i < 10; i++) {
			isc_snprintf(alt, sizeof(alt), "%s_%u", p->name[0] ? p->name : "ISC", i);
			if (!name_in_use(alt)) break;
		}
		if (i == 10) { isc_snprintf(err, errsz, "no free DOS name for %s", p->name); return -1; }
		isc_strlcpy(name, alt, namesz);
	}

	pkt[0] = (ULONG)name;
	pkt[1] = (ULONG)ISCSI_DEVNAME;
	pkt[2] = unit;
	pkt[3] = p->devflags;
	if (n - 1 < p->env[RDE_TABLESIZE]) n = p->env[RDE_TABLESIZE] + 1;
	for (i = 0; i < n && i < RDB_ENV_MAX; i++) pkt[4 + i] = i < p->envlen ? p->env[i] : 0;
	if (pkt[4 + RDE_TABLESIZE] > RDB_ENV_MAX - 1) pkt[4 + RDE_TABLESIZE] = RDB_ENV_MAX - 1;

	node = MakeDosNode(pkt);
	if (!node) { set_err(err, errsz, "MakeDosNode failed (out of memory?)"); return -1; }
	if (patch_node(node, dostype)) {
		char dts[16];
		rdb_dostype_text(dostype, dts, sizeof(dts));
		isc_snprintf(err, errsz, "no %s filesystem on this Amiga", dts);
		return -1;      /* the node leaks: there is no FreeDosNode */
	}
	if (!AddDosNode((LONG)p->env[RDE_BOOTPRI], ADNF_STARTPROC, node)) {
		set_err(err, errsz, "AddDosNode failed");
		return -1;
	}
	return 0;
}

int plat_unmount(u32 unit, char *err, u32 errsz)
{
	char busy[80];
	busy[0] = 0;
	for (;;) {
		struct DosList *dl = LockDosList(LDF_DEVICES | LDF_READ);
		struct MsgPort *task = NULL;
		char n[40];
		int found = 0, tries;
		while ((dl = NextDosEntry(dl, LDF_DEVICES)) != NULL) {
			if (!on_unit(dl, unit)) continue;
			bname(dl, n, sizeof(n));
			/* skip ones already found busy */
			{
				char tag[44];
				isc_snprintf(tag, sizeof(tag), "%s:", n);
				if (busy[0] && isc_strlen(busy) >= isc_strlen(tag)) {
					const char *b = busy;
					int seen = 0;
					while (*b) {
						if (!isc_strncasecmp(b, tag, isc_strlen(tag)) && (b == busy || b[-1] == ' ')) { seen = 1; break; }
						b++;
					}
					if (seen) continue;
				}
			}
			task = dl->dol_Task;
			found = 1;
			break;
		}
		UnLockDosList(LDF_DEVICES | LDF_READ);
		if (!found) break;

		/* A fresh volume is busy for a moment (validation); retry a bit. */
		for (tries = 0; task && tries < 8; tries++) {
			if (DoPkt(task, ACTION_DIE, 0, 0, 0, 0, 0)) { task = NULL; break; }
			Delay(25);
		}
		if (task) {
			if (busy[0]) isc_strlcat(busy, " ", sizeof(busy));
			isc_strlcat(busy, n, sizeof(busy));
			isc_strlcat(busy, ":", sizeof(busy));
			continue;
		}
		dl = LockDosList(LDF_DEVICES | LDF_WRITE);
		dl = FindDosEntry(dl, (CONST_STRPTR)n, LDF_DEVICES);
		if (dl && on_unit(dl, unit)) RemDosEntry(dl);
		UnLockDosList(LDF_DEVICES | LDF_WRITE);
	}
	if (busy[0]) {
		isc_snprintf(err, errsz, "%s in use: close its files and windows first", busy);
		return -1;
	}
	return 0;
}

int plat_unit_info(u32 unit, plat_info *i)
{
	struct Library *dev;
	struct MsgPort *port;
	struct IOStdReq *io;
	struct IscsiStatus *st;
	char names[80];
	int ok = 0, peek;
	Forbid();
	dev = (struct Library *)FindName(&SysBase->DeviceList, (CONST_STRPTR)ISCSI_DEVNAME);
	peek = dev && (dev->lib_Version > 1 || dev->lib_Revision >= 1);
	Permit();
	if (!dev) return 0;
	/* An older device still in memory would log in when opened. While the
	 * unit is mounted its handler has it open and that cannot happen. */
	if (!peek && !plat_mounted(unit, names, sizeof(names))) return 0;
	port = CreateMsgPort();
	io = port ? (struct IOStdReq *)CreateIORequest(port, sizeof(*io)) : NULL;
	st = (struct IscsiStatus *)plat_alloc(sizeof(*st));
	if (io && st && !OpenDevice((CONST_STRPTR)ISCSI_DEVNAME, unit, (struct IORequest *)io, ISCSIF_PEEK)) {
		io->io_Command = ISCSICMD_STATUS;
		io->io_Data = st;
		io->io_Length = sizeof(*st);
		if (!DoIO((struct IORequest *)io)) {
			ok = 1;
			isc_memset(i, 0, sizeof(*i));
			i->connected = st->is_Connected != 0;
			i->reconnects = st->is_Reconnects;
			i->errors = st->is_Errors;
			isc_strlcpy(i->vendor, st->is_Vendor, sizeof(i->vendor));
			isc_strlcpy(i->product, st->is_Product, sizeof(i->product));
			isc_strlcpy(i->revision, st->is_Revision, sizeof(i->revision));
			i->block_size = st->is_BlockSize;
			i->blocks = ((u64)st->is_BlocksHi << 32) | st->is_BlocksLo;
			i->write_protected = st->is_WriteProtected != 0;
			isc_strlcpy(i->last_error, st->is_LastError, sizeof(i->last_error));
			if (st->is_Version >= 2) {
				i->stats = 1;
				i->connected_secs = st->is_ConnectedSecs;
				i->heard_secs = st->is_HeardSecs;
				i->tick_freq = st->is_TickFreq;
				i->reads = st->is_Reads;
				i->writes = st->is_Writes;
				i->read_bytes = ((u64)st->is_ReadBytes[0] << 32) | st->is_ReadBytes[1];
				i->write_bytes = ((u64)st->is_WriteBytes[0] << 32) | st->is_WriteBytes[1];
				i->read_ticks = ((u64)st->is_ReadTicks[0] << 32) | st->is_ReadTicks[1];
				i->write_ticks = ((u64)st->is_WriteTicks[0] << 32) | st->is_WriteTicks[1];
				i->max_ticks = st->is_MaxTicks;
			}
		}
		CloseDevice((struct IORequest *)io);
	}
	plat_free(st);
	if (io) DeleteIORequest((struct IORequest *)io);
	if (port) DeleteMsgPort(port);
	return ok;
}

/* ----------------------------------------------------------------- timer */

static struct MsgPort *tick_port;
static struct timerequest *tick_req;
static int tick_open, tick_sent;

u32 plat_timer_start(void)
{
	tick_port = CreateMsgPort();
	tick_req = tick_port ? (struct timerequest *)CreateIORequest(tick_port, sizeof(*tick_req)) : NULL;
	if (!tick_req || OpenDevice((CONST_STRPTR)"timer.device", UNIT_VBLANK, (struct IORequest *)tick_req, 0)) {
		plat_timer_stop();
		return 0;
	}
	tick_open = 1;
	return 1UL << tick_port->mp_SigBit;
}

static void tick_cancel(void)
{
	if (!tick_sent) return;
	AbortIO((struct IORequest *)tick_req);
	WaitIO((struct IORequest *)tick_req);
	tick_sent = 0;
}

void plat_timer_again(u32 seconds)
{
	if (!tick_open) return;
	tick_cancel();
	SetSignal(0, 1UL << tick_port->mp_SigBit);
	tick_req->tr_node.io_Command = TR_ADDREQUEST;
	tick_req->tr_time.tv_secs = seconds;
	tick_req->tr_time.tv_micro = 0;
	SendIO((struct IORequest *)tick_req);
	tick_sent = 1;
}

void plat_timer_stop(void)
{
	tick_cancel();
	if (tick_open) CloseDevice((struct IORequest *)tick_req);
	if (tick_req) DeleteIORequest((struct IORequest *)tick_req);
	if (tick_port) DeleteMsgPort(tick_port);
	tick_open = 0;
	tick_req = NULL;
	tick_port = NULL;
}
