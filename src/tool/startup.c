/*
 * startup.c - iSCSIStartup, a commodity for the WBStartup drawer.
 *
 * Mounts the units marked "At startup" as soon as their NAS answers. Until
 * then it looks every few seconds, without requesters: the TCP/IP stack may
 * start later than Workbench, and the NAS may be switched on later still.
 * When every marked unit has been dealt with it quits; a connection lost
 * after that is iscsi.device's own business.
 *
 * Exchange: Disable pauses, Remove quits, Show (or starting it a second
 * time) tells what it is waiting for.
 *
 * iscsi.device is built in, as in iSCSIMount (plat_amiga.c).
 */
#include <exec/types.h>
#include <exec/execbase.h>
#include <exec/memory.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <devices/timer.h>
#include <intuition/intuition.h>
#include <libraries/commodities.h>
#include <workbench/startup.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/commodities.h>

#include "tool.h"
#include "plat.h"
#include "version.h"
#include "locale_support.h"

/* Not used by the code: the Makefile tells the linker to keep it. */
const char iscsistartup_ver[] = "$VER: iSCSIStartup " ISCSIMOUNT_VERNUM " (" ISCSIMOUNT_VERDATE ")";

struct ExecBase      *SysBase;
struct DosLibrary    *DOSBase       = NULL;
struct IntuitionBase *IntuitionBase = NULL;
struct Library       *CxBase        = NULL;
struct WBStartup     *WBStartupMsg  = NULL;    /* set by _start */

extern ULONG plat_abort_sigs;                  /* plat_amiga.c */

#define OWN_STACK_SIZE (32UL * 1024UL)
extern LONG RunOnStack(struct StackSwapStruct *sss, LONG (*fn)(void));

#define FAST_SECS   3        /* between looks, for the first FAST_ROUNDS */
#define FAST_ROUNDS 40
#define SLOW_SECS   10

static LONG request(const char *body, const char *gads)
{
	struct EasyStruct es;
	ULONG arg = (ULONG)body;
	es.es_StructSize = sizeof(es);
	es.es_Flags = 0;
	es.es_Title = (STRPTR)"iSCSIStartup " ISCSIMOUNT_VERSION;
	es.es_TextFormat = (STRPTR)"%s";
	es.es_GadgetFormat = (STRPTR)gads;
	return EasyRequestArgs(NULL, &es, NULL, &arg);
}

/* What is it waiting for? TRUE = "Try now". */
static BOOL show_status(const tool_auto *a, BOOL paused)
{
	static char s[1000];
	u32 n = 0;
	int i;
	s[0] = 0;
	for (i = 0; i < a->n && n < sizeof(s) - 300; i++) {
		const tool_auto_unit *w = &a->u[i];
		if (!w->waiting) continue;
		if (w->err[0]) isc_snprintf(s + n, sizeof(s) - n, GS(MSG_CX_FAILED), w->err);
		else isc_snprintf(s + n, sizeof(s) - n, GS(MSG_CX_WAITING), w->unit, w->host);
		n = isc_strlen(s);
	}
	if (paused) isc_strlcat(s, GS(MSG_CX_PAUSED), sizeof(s));
	return request(s, GS(MSG_CX_BUTTONS)) == 1;
}

static void run(tool_auto *a, struct MsgPort *cxport, CxObj *broker, struct MsgPort *tport,
                struct timerequest *tr)
{
	ULONG cxsig = 1UL << cxport->mp_SigBit, tsig = 1UL << tport->mp_SigBit;
	BOOL paused = FALSE, now = TRUE;
	int rounds = 0;

	plat_abort_sigs = SIGBREAKF_CTRL_C | cxsig;
	for (;;) {
		CxMsg *m;
		ULONG got;
		BOOL show = FALSE;

		SetSignal(0, cxsig);
		while ((m = (CxMsg *)GetMsg(cxport)) != NULL) {
			ULONG type = CxMsgType(m);
			LONG id = CxMsgID(m);
			ReplyMsg((struct Message *)m);
			if (type != CXM_COMMAND) continue;
			switch (id) {
			case CXCMD_DISABLE: ActivateCxObj(broker, 0); paused = TRUE; break;
			case CXCMD_ENABLE:  ActivateCxObj(broker, 1); paused = FALSE; now = TRUE; break;
			case CXCMD_KILL:    return;
			case CXCMD_APPEAR:
			case CXCMD_UNIQUE:  show = TRUE; break;
			}
		}
		if (SetSignal(0, 0) & SIGBREAKF_CTRL_C) return;
		if (show) {
			if (show_status(a, paused)) {
				int i;
				for (i = 0; i < a->n; i++) a->u[i].hold = 0;
				rounds = 0;
				now = TRUE;
			}
			continue;            /* Exchange may have sent more meanwhile */
		}
		if (now && !paused) {
			now = FALSE;
			if (tool_auto_step(a, NULL, NULL) == 0) return;
			if (rounds < FAST_ROUNDS) rounds++;
		}

		tr->tr_node.io_Command = TR_ADDREQUEST;
		tr->tr_time.tv_secs = rounds < FAST_ROUNDS ? FAST_SECS : SLOW_SECS;
		tr->tr_time.tv_micro = 0;
		SetSignal(0, tsig);
		SendIO((struct IORequest *)tr);
		got = Wait(cxsig | tsig | SIGBREAKF_CTRL_C);
		if (!(got & tsig)) AbortIO((struct IORequest *)tr);
		WaitIO((struct IORequest *)tr);
		if (got & tsig) now = TRUE;
		if (got & SIGBREAKF_CTRL_C) return;
	}
}

static LONG startup_main(void)
{
	struct Process *me = (struct Process *)FindTask(NULL);
	APTR oldwin = me->pr_WindowPtr;
	struct MsgPort *cxport = NULL, *tport = NULL;
	struct timerequest *tr = NULL;
	BOOL timer = FALSE;
	CxObj *broker = NULL;
	struct NewBroker nb;
	tool_auto *a;
	char err[200];
	LONG rc = RETURN_FAIL;
	int n;

	me->pr_WindowPtr = (APTR)-1;       /* no "Please insert volume" */
	LocaleOpen();
	IntuitionBase = (struct IntuitionBase *)OpenLibrary((CONST_STRPTR)"intuition.library", 37);
	CxBase = OpenLibrary((CONST_STRPTR)"commodities.library", 37);
	a = (tool_auto *)plat_alloc(sizeof(*a));
	cxport = CreateMsgPort();
	tport = CreateMsgPort();
	if (!IntuitionBase || !CxBase || !a || !cxport || !tport) goto out;
	tr = (struct timerequest *)CreateIORequest(tport, sizeof(*tr));
	if (!tr || OpenDevice((CONST_STRPTR)"timer.device", UNIT_VBLANK, (struct IORequest *)tr, 0)) goto out;
	timer = TRUE;

	/* First the broker: a second copy ends here, after making the first
	 * one show what it is doing. */
	isc_memset(&nb, 0, sizeof(nb));
	nb.nb_Version = NB_VERSION;
	nb.nb_Name = (STRPTR)"iSCSIStartup";
	nb.nb_Title = (STRPTR)"iSCSIStartup " ISCSIMOUNT_VERSION;
	nb.nb_Descr = (STRPTR)GS(MSG_CX_DESCR);
	nb.nb_Unique = NBU_UNIQUE | NBU_NOTIFY;
	nb.nb_Flags = COF_SHOW_HIDE;
	nb.nb_Port = cxport;
	broker = CxBroker(&nb, NULL);
	rc = RETURN_OK;
	if (!broker) goto out;

	n = tool_auto_init(a, err, sizeof(err));
	if (n < 0) {                       /* waiting does not cure this one */
		request(err, GS(MSG_OK));
		rc = RETURN_ERROR;
	} else if (n > 0) {
		ActivateCxObj(broker, 1);
		run(a, cxport, broker, tport, tr);
	}
out:
	plat_abort_sigs = SIGBREAKF_CTRL_C;
	if (broker) DeleteCxObjAll(broker);
	if (cxport) {
		struct Message *m;
		while ((m = GetMsg(cxport)) != NULL) ReplyMsg(m);
		DeleteMsgPort(cxport);
	}
	if (timer) CloseDevice((struct IORequest *)tr);
	if (tr) DeleteIORequest((struct IORequest *)tr);
	if (tport) DeleteMsgPort(tport);
	plat_free(a);
	if (CxBase) CloseLibrary(CxBase);
	if (IntuitionBase) CloseLibrary((struct Library *)IntuitionBase);
	LocaleClose();
	me->pr_WindowPtr = oldwin;
	return rc;
}

int main(void)
{
	struct StackSwapStruct sss;
	struct Task *me;
	UBYTE *stk;
	LONG rc;

	SysBase = *((struct ExecBase **)4UL);
	DOSBase = (struct DosLibrary *)OpenLibrary((CONST_STRPTR)"dos.library", 37);
	if (!DOSBase) return RETURN_FAIL;
	if (!(SysBase->AttnFlags & (AFF_68030 | AFF_68040 | AFF_68060))) {
		if (!WBStartupMsg) PutStr((CONST_STRPTR)"iSCSIStartup needs a 68030 or better.\n");
		CloseLibrary((struct Library *)DOSBase);
		return RETURN_FAIL;
	}
	me = FindTask(NULL);
	if ((ULONG)me->tc_SPUpper - (ULONG)me->tc_SPLower >= OWN_STACK_SIZE ||
	    !(stk = (UBYTE *)AllocMem(OWN_STACK_SIZE, MEMF_PUBLIC))) {
		rc = startup_main();
	} else {
		sss.stk_Lower   = stk;
		sss.stk_Upper   = (ULONG)(stk + OWN_STACK_SIZE);
		sss.stk_Pointer = (APTR)sss.stk_Upper;
		rc = RunOnStack(&sss, startup_main);
		FreeMem(stk, OWN_STACK_SIZE);
	}
	CloseLibrary((struct Library *)DOSBase);
	return (int)rc;
}
