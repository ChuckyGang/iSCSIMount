/* iscsi.device - exec block device whose units are iSCSI LUNs.
 *
 * Each open unit has its own DOS process. It reads its target from
 * DEVS:iSCSI.config, opens bsdsocket.library (sockets belong to the
 * task), logs in, and then serves I/O requests one at a time. Between
 * requests it watches the socket so target NOP-In pings get answered
 * (Linux LIO drops connections that don't answer). A lost connection is
 * re-established transparently inside the request that noticed it; see
 * isc_command() for the retry policy (RECONNECT= seconds, 0 = forever).
 *
 * Supported: CMD_READ/WRITE/UPDATE/CLEAR, TD_FORMAT, TD64 and NSD 64-bit
 * commands, NSCMD_DEVICEQUERY, TD_GETGEOMETRY, TD_PROTSTATUS,
 * TD_CHANGENUM/CHANGESTATE, TD_ADDCHANGEINT/REMCHANGEINT, TD_MOTOR,
 * HD_SCSICMD (pass-through to the LUN) and ISCSICMD_STATUS.
 */
#include <exec/types.h>
#include <exec/execbase.h>
#include <exec/devices.h>
#include <exec/errors.h>
#include <exec/io.h>
#include <exec/memory.h>
#include <exec/semaphores.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/dostags.h>
#include <devices/trackdisk.h>
#include <devices/scsidisk.h>
#include <devices/timer.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/timer.h>

#include "isc_conf.h"
#include "isc_scsi.h"
#include "net_amiga.h"
#include "iscsi_dev.h"
#include "amiga_libc.h"

struct ExecBase *SysBase;
struct DosLibrary *DOSBase;
struct Device *TimerBase;           /* for ReadEClock only */
static struct timerequest TimerReq;

extern char DevName[];
extern char DevIdString[];
extern void UnitProcEntry(void);

#define SCRATCH_SIZE 16384
#define CONF_MAX     16384

struct StartMsg {
	struct Message msg;
	struct IscUnit *unit;
	LONG rc;
};

struct IscUnit {
	struct Unit u;              /* first: io_Unit points here; unit_MsgPort is the request port */
	struct IscUnit *next;
	ULONG num;
	struct Process *proc;
	struct Message stopmsg;
	struct MsgPort *stopreply;
	volatile LONG abort;        /* bit 0: abort current request, bit 1: unit stopping */
	struct IORequest *current;
	struct List changeints;
	ULONG changecount;
	struct Interrupt *remove_int;
	ULONG errors;
	struct IoStat { ULONG ops; u64 bytes, ticks; } rd, wr;
	ULONG maxticks;

	isc_amiga_ctx net;
	isc_config cfg;
	isc_session s;
	isc_disk disk;
	ULONG shift;                /* log2(block size) */
	u8 *scratch;
	char lasterr[160];
};

#define ABORT_REQ  1
#define ABORT_STOP 2

static struct Device *DevBase;
static BPTR DevSegList;
static struct SignalSemaphore UnitLock;
static struct IscUnit *Units;

/* amiga.lib's NewList(), which we don't link. */
static void new_list(struct List *l)
{
	l->lh_Head = (struct Node *)&l->lh_Tail;
	l->lh_Tail = NULL;
	l->lh_TailPred = (struct Node *)&l->lh_Head;
}

/* ------------------------------------------------------------ logging */

static void raw_putc(char c)
{
	register struct ExecBase *a6 __asm("a6") = SysBase;
	register LONG d0 __asm("d0") = (UBYTE)c;
	__asm volatile ("jsr -516(%%a6)" : "+r"(d0) : "r"(a6) : "d1", "a0", "a1", "cc", "memory");
}

static void unit_log(void *ud, int level, const char *msg)
{
	struct IscUnit *u = (struct IscUnit *)ud;
	char line[220];
	const char *p;
	if (level == ISC_LOG_ERR || level == ISC_LOG_INFO)
		isc_strlcpy(u->lasterr, msg, sizeof(u->lasterr));
	if (!u->cfg.debug) return;
	isc_snprintf(line, sizeof(line), "iscsi.device/%u: %s\n", (u32)u->num, msg);
	for (p = line; *p; p++) raw_putc(*p);
}

/* --------------------------------------------------------- unit work */

static LONG map_error(struct IscUnit *u, int rc)
{
	if (rc == ISC_OK) return 0;
	u->errors++;
	if (rc == ISC_ERR_ABORT) return IOERR_ABORTED;
	if (rc == ISC_ERR_PARAM) return IOERR_BADADDRESS;
	if (rc == ISC_ERR_SCSI) {
		int key = isc_sense_key(u->disk.sense, u->disk.sense_len);
		if (key == 7) return TDERR_WriteProt;
		if (key == 2) return TDERR_DiskChanged;
		if (key == 3) return TDERR_BadSecPreamble;
		return HFERR_BadStatus;
	}
	return HFERR_SelTimeout;   /* target unreachable and retries used up */
}

/* E clock now, 0 without timer.device; *freq = ticks per second. */
static u64 eclock(ULONG *freq)
{
	struct EClockVal ev;
	*freq = 0;
	if (!TimerBase) return 0;
	*freq = ReadEClock(&ev);
	return ((u64)ev.ev_hi << 32) | ev.ev_lo;
}

static void count_io(struct IscUnit *u, struct IoStat *st, ULONG len, u64 ticks)
{
	Forbid();                        /* fill_status must see whole values */
	st->ops++;
	st->bytes += len;
	st->ticks += ticks;
	if (ticks > u->maxticks) u->maxticks = ticks >> 32 ? 0xFFFFFFFFu : (ULONG)ticks;
	Permit();
}

static void do_rw(struct IscUnit *u, struct IOStdReq *io, int write, int is64)
{
	u64 off = io->io_Offset;
	ULONG len = io->io_Length, mask = u->disk.block_size - 1;
	int rc;
	u64 t0;
	ULONG freq;

	if (is64) off |= (u64)io->io_Actual << 32;
	io->io_Actual = 0;
	if ((off & mask) || (len & mask)) { io->io_Error = IOERR_BADLENGTH; return; }
	if (!len) return;
	if (write && u->disk.write_protected) { io->io_Error = TDERR_WriteProt; return; }
	t0 = eclock(&freq);
	if (write)
		rc = isc_write(&u->s, &u->disk, off >> u->shift, len >> u->shift, (const u8 *)io->io_Data);
	else
		rc = isc_read(&u->s, &u->disk, off >> u->shift, len >> u->shift, (u8 *)io->io_Data);
	io->io_Error = map_error(u, rc);
	if (!io->io_Error) {
		io->io_Actual = len;
		count_io(u, write ? &u->wr : &u->rd, len, eclock(&freq) - t0);
	}
}

static void do_scsi(struct IscUnit *u, struct IOStdReq *io)
{
	struct SCSICmd *sc = (struct SCSICmd *)io->io_Data;
	isc_cmd c;
	int rc;

	if (!sc || io->io_Length < sizeof(struct SCSICmd) || !sc->scsi_Command ||
	    sc->scsi_CmdLength == 0 || sc->scsi_CmdLength > 16) {
		io->io_Error = IOERR_BADADDRESS;
		return;
	}
	memset(&c, 0, sizeof(c));
	memcpy(c.cdb, sc->scsi_Command, sc->scsi_CmdLength);
	c.cdblen = (u8)sc->scsi_CmdLength;
	c.data = (u8 *)sc->scsi_Data;
	c.len = sc->scsi_Data ? sc->scsi_Length : 0;
	c.dir = c.len ? ((sc->scsi_Flags & SCSIF_READ) ? ISC_DIR_READ : ISC_DIR_WRITE) : ISC_DIR_NONE;
	if ((sc->scsi_Flags & SCSIF_AUTOSENSE) && sc->scsi_SenseData && sc->scsi_SenseLength) {
		c.sense = sc->scsi_SenseData;
		c.sense_max = sc->scsi_SenseLength;
	}
	rc = isc_command(&u->s, &c);
	sc->scsi_Actual = c.actual;
	sc->scsi_CmdActual = sc->scsi_CmdLength;
	sc->scsi_Status = c.status;
	sc->scsi_SenseActual = c.sense ? c.sense_len : 0;
	io->io_Actual = io->io_Length;
	if (rc != ISC_OK) {
		io->io_Error = rc == ISC_ERR_ABORT ? IOERR_ABORTED : HFERR_SelTimeout;
		u->errors++;
	} else if (c.status) {
		io->io_Error = HFERR_BadStatus;
	}
}

static void do_io(struct IscUnit *u, struct IOStdReq *io)
{
	switch (io->io_Command) {
	case CMD_READ:          do_rw(u, io, 0, 0); break;
	case CMD_WRITE:
	case TD_FORMAT:         do_rw(u, io, 1, 0); break;
	case TD_READ64:
	case NSCMD_TD_READ64:   do_rw(u, io, 0, 1); break;
	case TD_WRITE64:
	case TD_FORMAT64:
	case NSCMD_TD_WRITE64:
	case NSCMD_TD_FORMAT64: do_rw(u, io, 1, 1); break;
	case CMD_UPDATE:        io->io_Error = map_error(u, isc_sync(&u->s, &u->disk)); break;
	case HD_SCSICMD:        do_scsi(u, io); break;
	default:                io->io_Error = IOERR_NOCMD; break;
	}
}

/* --------------------------------------------------------- unit process */

static LONG read_config(struct IscUnit *u)
{
	BPTR fh = Open((STRPTR)ISC_CONF_NAME, MODE_OLDFILE);
	char *buf;
	LONG n, r;
	if (!fh) {
		isc_snprintf(u->lasterr, sizeof(u->lasterr), "cannot open " ISC_CONF_NAME);
		return -1;
	}
	buf = (char *)AllocVec(CONF_MAX, MEMF_PUBLIC);
	if (!buf) { Close(fh); return -1; }
	n = Read(fh, buf, CONF_MAX - 1);
	Close(fh);
	if (n < 0) n = 0;
	buf[n] = 0;
	r = isc_conf_unit(buf, (u32)n, u->num, &u->cfg, u->lasterr, sizeof(u->lasterr));
	FreeVec(buf);
	return r == 1 ? 0 : -1;
}

static u32 name_hash(const char *s)
{
	u32 h = 2166136261u;
	while (*s) { h ^= (u8)*s++; h *= 16777619u; }
	return h;
}

static LONG unit_setup(struct IscUnit *u)
{
	struct MsgPort *p = &u->u.unit_MsgPort;
	BYTE sig;
	int rc;
	ULONG bs;

	sig = AllocSignal(-1);
	if (sig < 0) return -1;
	p->mp_Node.ln_Type = NT_MSGPORT;
	p->mp_Flags = PA_SIGNAL;
	p->mp_SigBit = (UBYTE)sig;
	p->mp_SigTask = FindTask(NULL);
	new_list(&p->mp_MsgList);
	new_list(&u->changeints);

	if (read_config(u)) return -1;

	u->net.SocketBase = OpenLibrary((STRPTR)"bsdsocket.library", 3);
	if (!u->net.SocketBase) {
		isc_strlcpy(u->lasterr, "no bsdsocket.library: start the TCP/IP stack first", sizeof(u->lasterr));
		return -1;
	}
	u->net.abort_sigs = SIGBREAKF_CTRL_C;
	u->net.abort_flag = &u->abort;
	u->net.log = unit_log;
	u->net.log_ud = u;

	u->scratch = (u8 *)AllocVec(SCRATCH_SIZE, MEMF_PUBLIC);
	if (!u->scratch) return -1;
	isc_init(&u->s, &u->cfg, &amiga_io, &u->net, u->scratch, SCRATCH_SIZE,
	         name_hash(u->cfg.initiator) ^ (u->num << 8));

	rc = isc_login(&u->s);
	if (rc == ISC_OK) rc = isc_probe(&u->s, &u->disk);
	if (rc != ISC_OK) {
		if (u->s.err[0]) isc_strlcpy(u->lasterr, u->s.err, sizeof(u->lasterr));
		unit_log(u, ISC_LOG_ERR, u->lasterr);
		return -1;
	}
	for (bs = u->disk.block_size, u->shift = 0; bs > 1; bs >>= 1) u->shift++;
	isc_snprintf(u->lasterr, sizeof(u->lasterr), "%s %s, %u byte blocks", u->disk.vendor,
	             u->disk.product, u->disk.block_size);
	unit_log(u, ISC_LOG_INFO, u->lasterr);
	u->lasterr[0] = 0;
	return 0;
}

static void unit_cleanup(struct IscUnit *u)
{
	if (u->net.SocketBase) {
		if (u->s.up) {
			u->abort = 0;              /* let the logout through */
			u->cfg.cmd_timeout = 3;
			SetSignal(0, SIGBREAKF_CTRL_C);
			isc_logout(&u->s);
		} else {
			isc_drop(&u->s);
		}
		CloseLibrary(u->net.SocketBase);
		u->net.SocketBase = NULL;
	}
	if (u->scratch) { FreeVec(u->scratch); u->scratch = NULL; }
	if (u->u.unit_MsgPort.mp_SigTask) {
		FreeSignal(u->u.unit_MsgPort.mp_SigBit);
		u->u.unit_MsgPort.mp_SigTask = NULL;
	}
}

static void unit_loop(struct IscUnit *u)
{
	struct MsgPort *port = &u->u.unit_MsgPort;
	ULONG portsig = 1UL << port->mp_SigBit;

	for (;;) {
		struct Message *m;
		for (;;) {
			Forbid();
			m = GetMsg(port);
			if (m && m != &u->stopmsg) {
				u->current = (struct IORequest *)m;
				u->abort &= ~ABORT_REQ;
				SetSignal(0, SIGBREAKF_CTRL_C);
			}
			Permit();
			if (!m) break;
			if (m == &u->stopmsg) return;
			do_io(u, (struct IOStdReq *)m);
			Forbid();
			u->current = NULL;
			Permit();
			ReplyMsg(m);
		}
		if (u->abort & ABORT_STOP) return;
		if (u->s.up) {
			ULONG got = 0;
			LONG r = isc_amiga_wait(&u->net, u->s.sock, portsig | SIGBREAKF_CTRL_C, &got);
			if (r > 0) isc_poll(&u->s);
			else if (r < 0) isc_drop(&u->s);
		} else {
			Wait(portsig | SIGBREAKF_CTRL_C);
		}
	}
}

void UnitProcImpl(void)
{
	struct Process *me = (struct Process *)FindTask(NULL);
	struct StartMsg *sm;
	struct IscUnit *u;

	WaitPort(&me->pr_MsgPort);
	sm = (struct StartMsg *)GetMsg(&me->pr_MsgPort);
	u = sm->unit;
	me->pr_Task.tc_UserData = u;

	sm->rc = unit_setup(u);
	if (sm->rc) {
		unit_cleanup(u);
		Forbid();                    /* opener frees u and may unload us */
		ReplyMsg(&sm->msg);
		return;
	}
	ReplyMsg(&sm->msg);

	unit_loop(u);

	/* Fail whatever is still queued, then log out. */
	{
		struct Message *m;
		while ((m = GetMsg(&u->u.unit_MsgPort)) != NULL) {
			if (m == &u->stopmsg) continue;
			((struct IORequest *)m)->io_Error = IOERR_ABORTED;
			ReplyMsg(m);
		}
	}
	unit_cleanup(u);
	Forbid();
	ReplyMsg(&u->stopmsg);
}

/* ------------------------------------------------------- exec vectors */

struct Device *DevInitImpl(struct Device *dev, BPTR seglist, struct ExecBase *sysbase)
{
	SysBase = sysbase;
	DOSBase = (struct DosLibrary *)OpenLibrary((STRPTR)"dos.library", 37);
	if (!DOSBase) return NULL;
	DevBase = dev;
	DevSegList = seglist;
	dev->dd_Library.lib_Node.ln_Type = NT_DEVICE;
	dev->dd_Library.lib_Node.ln_Name = DevName;
	dev->dd_Library.lib_Flags = LIBF_SUMUSED | LIBF_CHANGED;
	dev->dd_Library.lib_Version = 1;
	dev->dd_Library.lib_Revision = 1;
	dev->dd_Library.lib_IdString = DevIdString;
	InitSemaphore(&UnitLock);
	if (!OpenDevice((STRPTR)"timer.device", UNIT_MICROHZ, (struct IORequest *)&TimerReq, 0))
		TimerBase = TimerReq.tr_node.io_Device;
	return dev;
}

static struct IscUnit *start_unit(ULONG num)
{
	struct IscUnit *u;
	struct MsgPort *reply;
	struct StartMsg sm;
	struct TagItem tags[5];
	char *name;

	u = (struct IscUnit *)AllocVec(sizeof(*u) + 32, MEMF_PUBLIC | MEMF_CLEAR);
	if (!u) return NULL;
	u->num = num;
	name = (char *)(u + 1);
	isc_snprintf(name, 32, "iscsi.device unit %u", (u32)num);

	reply = CreateMsgPort();
	if (!reply) { FreeVec(u); return NULL; }

	tags[0].ti_Tag = NP_Entry;      tags[0].ti_Data = (ULONG)UnitProcEntry;
	tags[1].ti_Tag = NP_Name;       tags[1].ti_Data = (ULONG)name;
	tags[2].ti_Tag = NP_StackSize;  tags[2].ti_Data = 16384;
	tags[3].ti_Tag = NP_Priority;   tags[3].ti_Data = 4;
	tags[4].ti_Tag = TAG_DONE;
	u->proc = CreateNewProc(tags);
	if (!u->proc) { DeleteMsgPort(reply); FreeVec(u); return NULL; }

	memset(&sm, 0, sizeof(sm));
	sm.msg.mn_Node.ln_Type = NT_MESSAGE;
	sm.msg.mn_ReplyPort = reply;
	sm.msg.mn_Length = sizeof(sm);
	sm.unit = u;
	PutMsg(&u->proc->pr_MsgPort, &sm.msg);
	WaitPort(reply);
	GetMsg(reply);
	DeleteMsgPort(reply);

	if (sm.rc) {
		FreeVec(u);
		return NULL;
	}
	u->u.unit_flags = 0;
	u->next = Units;
	Units = u;
	return u;
}

static void stop_unit(struct IscUnit *u)
{
	struct IscUnit **pp;
	struct MsgPort *reply = CreateMsgPort();

	for (pp = &Units; *pp; pp = &(*pp)->next)
		if (*pp == u) { *pp = u->next; break; }

	u->abort |= ABORT_STOP;
	if (reply) {
		u->stopmsg.mn_Node.ln_Type = NT_MESSAGE;
		u->stopmsg.mn_ReplyPort = reply;
		u->stopmsg.mn_Length = sizeof(u->stopmsg);
		PutMsg(&u->u.unit_MsgPort, &u->stopmsg);
		Signal(&u->proc->pr_Task, SIGBREAKF_CTRL_C);
		WaitPort(reply);
		GetMsg(reply);
		DeleteMsgPort(reply);
		FreeVec(u);
	}
	/* No reply port (out of memory): leak the unit rather than free it
	 * under a running process. */
}

void DevOpenImpl(struct Device *dev, ULONG unitnum, struct IORequest *io, ULONG flags)
{
	struct IscUnit *u;
	io->io_Error = IOERR_OPENFAIL;
	dev->dd_Library.lib_OpenCnt++;          /* no expunge while we wait */

	ObtainSemaphore(&UnitLock);
	for (u = Units; u; u = u->next)
		if (u->num == unitnum) break;
	if (!u && !(flags & ISCSIF_PEEK)) u = start_unit(unitnum);
	if (u) {
		u->u.unit_OpenCnt++;
		io->io_Unit = &u->u;
		io->io_Device = dev;
		io->io_Error = 0;
		io->io_Message.mn_Node.ln_Type = NT_REPLYMSG;
		dev->dd_Library.lib_Flags &= ~LIBF_DELEXP;
		dev->dd_Library.lib_OpenCnt++;
	}
	ReleaseSemaphore(&UnitLock);
	dev->dd_Library.lib_OpenCnt--;
}

BPTR DevExpungeImpl(struct Device *dev)
{
	BPTR seg;
	if (dev->dd_Library.lib_OpenCnt) {
		dev->dd_Library.lib_Flags |= LIBF_DELEXP;
		return 0;
	}
	seg = DevSegList;
	Remove(&dev->dd_Library.lib_Node);
	if (TimerBase) CloseDevice((struct IORequest *)&TimerReq);
	CloseLibrary((struct Library *)DOSBase);
	FreeMem((UBYTE *)dev - dev->dd_Library.lib_NegSize,
	        dev->dd_Library.lib_NegSize + dev->dd_Library.lib_PosSize);
	return seg;
}

BPTR DevCloseImpl(struct Device *dev, struct IORequest *io)
{
	struct IscUnit *u = (struct IscUnit *)io->io_Unit;

	ObtainSemaphore(&UnitLock);
	if (u && u->u.unit_OpenCnt && --u->u.unit_OpenCnt == 0)
		stop_unit(u);
	ReleaseSemaphore(&UnitLock);

	io->io_Unit = (struct Unit *)-1;
	io->io_Device = (struct Device *)-1;
	if (dev->dd_Library.lib_OpenCnt) dev->dd_Library.lib_OpenCnt--;
	if (!dev->dd_Library.lib_OpenCnt && (dev->dd_Library.lib_Flags & LIBF_DELEXP))
		return DevExpungeImpl(dev);
	return 0;
}

static const UWORD nsd_cmds[] = {
	CMD_RESET, CMD_READ, CMD_WRITE, CMD_UPDATE, CMD_CLEAR, CMD_STOP, CMD_START, CMD_FLUSH,
	TD_MOTOR, TD_SEEK, TD_FORMAT, TD_REMOVE, TD_CHANGENUM, TD_CHANGESTATE, TD_PROTSTATUS,
	TD_GETDRIVETYPE, TD_ADDCHANGEINT, TD_REMCHANGEINT, TD_GETGEOMETRY,
	TD_READ64, TD_WRITE64, TD_SEEK64, TD_FORMAT64, HD_SCSICMD,
	NSCMD_DEVICEQUERY, NSCMD_TD_READ64, NSCMD_TD_WRITE64, NSCMD_TD_SEEK64, NSCMD_TD_FORMAT64,
	0
};

static void fill_geometry(struct IscUnit *u, struct DriveGeometry *g)
{
	ULONG total = u->disk.blocks > 0xFFFFFFFFull ? 0xFFFFFFFFu : (ULONG)u->disk.blocks;
	memset(g, 0, sizeof(*g));
	g->dg_SectorSize = u->disk.block_size;
	g->dg_TotalSectors = total;
	if (total >= 2016) {
		g->dg_Heads = 16;
		g->dg_TrackSectors = 63;
	} else {
		g->dg_Heads = 1;
		g->dg_TrackSectors = 1;
	}
	g->dg_CylSectors = g->dg_Heads * g->dg_TrackSectors;
	g->dg_Cylinders = total / g->dg_CylSectors;
	g->dg_BufMemType = MEMF_PUBLIC;
	g->dg_DeviceType = DG_DIRECT_ACCESS;
	g->dg_Flags = u->disk.removable ? DGF_REMOVABLE : 0;
}

static void put64(ULONG *d, u64 v) { d[0] = (ULONG)(v >> 32); d[1] = (ULONG)v; }

static void fill_status(struct IscUnit *u, struct IscsiStatus *st, ULONG now, ULONG freq)
{
	memset(st, 0, sizeof(*st));
	st->is_Version = ISCSI_STATUS_VERSION;
	st->is_Connected = u->s.up;
	/* counts idle connections that were closed and came back, too */
	st->is_Reconnects = u->s.logins ? u->s.logins - 1 : 0;
	st->is_Errors = u->errors;
	st->is_BlockSize = u->disk.block_size;
	st->is_BlocksHi = (ULONG)(u->disk.blocks >> 32);
	st->is_BlocksLo = (ULONG)u->disk.blocks;
	st->is_WriteProtected = u->disk.write_protected;
	isc_strlcpy(st->is_Host, u->cfg.host, sizeof(st->is_Host));
	st->is_Port = u->cfg.port;
	isc_strlcpy(st->is_Target, u->cfg.target, sizeof(st->is_Target));
	st->is_Lun = u->cfg.lun;
	isc_strlcpy(st->is_Vendor, u->disk.vendor, sizeof(st->is_Vendor));
	isc_strlcpy(st->is_Product, u->disk.product, sizeof(st->is_Product));
	isc_strlcpy(st->is_Revision, u->disk.revision, sizeof(st->is_Revision));
	isc_strlcpy(st->is_LastError, u->lasterr, sizeof(st->is_LastError));
	st->is_ConnectedSecs = u->s.up ? (now - u->s.login_ms) / 1000 : 0;
	st->is_HeardSecs = (now - u->s.heard_ms) / 1000;
	st->is_TickFreq = freq;
	st->is_Reads = u->rd.ops;
	st->is_Writes = u->wr.ops;
	put64(st->is_ReadBytes, u->rd.bytes);
	put64(st->is_WriteBytes, u->wr.bytes);
	put64(st->is_ReadTicks, u->rd.ticks);
	put64(st->is_WriteTicks, u->wr.ticks);
	st->is_MaxTicks = u->maxticks;
}

void DevBeginIOImpl(struct Device *dev, struct IOStdReq *io)
{
	struct IscUnit *u = (struct IscUnit *)io->io_Unit;
	(void)dev;

	io->io_Message.mn_Node.ln_Type = NT_MESSAGE;
	io->io_Error = 0;

	switch (io->io_Command) {
	case CMD_READ: case CMD_WRITE: case CMD_UPDATE: case TD_FORMAT:
	case TD_READ64: case TD_WRITE64: case TD_FORMAT64:
	case NSCMD_TD_READ64: case NSCMD_TD_WRITE64: case NSCMD_TD_FORMAT64:
	case HD_SCSICMD:
		io->io_Flags &= ~IOF_QUICK;
		PutMsg(&u->u.unit_MsgPort, &io->io_Message);
		return;

	case TD_ADDCHANGEINT:
		io->io_Flags &= ~IOF_QUICK;
		Forbid();
		AddTail(&u->changeints, &io->io_Message.mn_Node);
		Permit();
		return;                       /* stays with us until TD_REMCHANGEINT */

	case TD_REMCHANGEINT: {
		/* The caller hands back the request TD_ADDCHANGEINT queued;
		 * io_Data is still its struct Interrupt, not a request. */
		struct Node *n;
		Forbid();
		for (n = u->changeints.lh_Head; n->ln_Succ; n = n->ln_Succ)
			if (n == &io->io_Message.mn_Node) { Remove(n); break; }
		Permit();
		break;
	}

	case TD_REMOVE:
		u->remove_int = (struct Interrupt *)io->io_Data;
		break;

	case TD_GETGEOMETRY: {
		struct DriveGeometry g;
		ULONG n = io->io_Length < sizeof(g) ? io->io_Length : sizeof(g);
		fill_geometry(u, &g);
		if (io->io_Data) memcpy(io->io_Data, &g, n);
		io->io_Actual = n;
		break;
	}

	case NSCMD_DEVICEQUERY: {
		struct NSDeviceQueryResult *q = (struct NSDeviceQueryResult *)io->io_Data;
		if (!q || io->io_Length < sizeof(*q)) { io->io_Error = IOERR_BADLENGTH; break; }
		q->DevQueryFormat = 0;
		q->SizeAvailable = sizeof(*q);
		q->DeviceType = NSDEVTYPE_TRACKDISK;
		q->DeviceSubType = 0;
		q->SupportedCommands = (UWORD *)nsd_cmds;
		io->io_Actual = sizeof(*q);
		break;
	}

	case ISCSICMD_STATUS:
	{
		struct IscsiStatus *st;
		ULONG n = io->io_Length < sizeof(*st) ? io->io_Length : sizeof(*st), now, freq;
		if (!io->io_Data || n < ISCSI_STATUS_V1_SIZE) { io->io_Error = IOERR_BADLENGTH; break; }
		st = (struct IscsiStatus *)AllocVec(sizeof(*st), MEMF_PUBLIC);
		if (!st) { io->io_Error = IOERR_OPENFAIL; break; }
		now = amiga_io.now_ms(&u->net);
		eclock(&freq);
		Forbid();
		fill_status(u, st, now, freq);
		Permit();
		memcpy(io->io_Data, st, n);
		FreeVec(st);
		io->io_Actual = n;
		break;
	}

	case TD_CHANGENUM:   io->io_Actual = u->changecount; break;
	case TD_CHANGESTATE: io->io_Actual = 0; break;              /* always "disk present" */
	case TD_PROTSTATUS:  io->io_Actual = u->disk.write_protected ? 1 : 0; break;
	case TD_MOTOR:       io->io_Actual = 1; break;
	case TD_GETDRIVETYPE: io->io_Actual = DRIVE3_5; break;
	case TD_SEEK: case TD_SEEK64: case NSCMD_TD_SEEK64:
	case CMD_CLEAR: case CMD_RESET: case CMD_STOP: case CMD_START: case CMD_FLUSH:
		io->io_Actual = 0;
		break;

	default:
		io->io_Error = IOERR_NOCMD;
		break;
	}

	if (!(io->io_Flags & IOF_QUICK))
		ReplyMsg(&io->io_Message);
}

LONG DevAbortIOImpl(struct Device *dev, struct IORequest *io)
{
	struct IscUnit *u = (struct IscUnit *)io->io_Unit;
	LONG r = 0;
	(void)dev;

	Forbid();
	if (io->io_Message.mn_Node.ln_Type == NT_MESSAGE) {
		if (u->current == io) {
			/* In progress: break its network wait. The session gets
			 * dropped and comes back with the next request. */
			u->abort |= ABORT_REQ;
			Signal(&u->proc->pr_Task, SIGBREAKF_CTRL_C);
		} else {
			Remove(&io->io_Message.mn_Node);
			io->io_Error = IOERR_ABORTED;
			ReplyMsg(&io->io_Message);
		}
	} else {
		r = -1;
	}
	Permit();
	return r;
}
