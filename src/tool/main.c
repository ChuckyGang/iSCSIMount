/*
 * main.c - iSCSIMount entry point.
 *
 * Shell with arguments -> command line (cli.c). Shell without arguments,
 * or Workbench -> the window (gui.c). iscsi.device is built in (see
 * plat_amiga.c), so this one program is all there is to install.
 *
 * AmigaOS 3.x, 68030 or better (the device needs the 68020+ code anyway).
 * m68k-amiga-elf-gcc (Bartman), -nostdlib: support/gcc8_c_support.c has
 * _start and the libc bits.
 */
#include <exec/types.h>
#include <exec/execbase.h>
#include <exec/memory.h>
#include <exec/tasks.h>
#include <dos/dos.h>
#include <intuition/intuition.h>
#include <graphics/gfxbase.h>
#include <workbench/startup.h>
#include <proto/exec.h>
#include <proto/dos.h>

#include "cli.h"
#include "gui.h"
#include "version.h"
#include "locale_support.h"

/* Not used by the code: the Makefile tells the linker to keep it. */
const char iscsimount_ver[] = ISCSIMOUNT_VERSTRING;

struct ExecBase      *SysBase;
struct DosLibrary    *DOSBase       = NULL;
struct IntuitionBase *IntuitionBase = NULL;
struct GfxBase       *GfxBase       = NULL;
struct Library       *GadToolsBase  = NULL;

/* Set by _start on a Workbench launch. */
struct WBStartup *WBStartupMsg = NULL;

/* A Shell gives 4 KB of stack; the network code wants more. */
#define OWN_STACK_SIZE (32UL * 1024UL)
extern LONG RunOnStack(struct StackSwapStruct *sss, LONG (*fn)(void));

static LONG run_window(void)
{
	LONG rc = RETURN_FAIL;
	IntuitionBase = (struct IntuitionBase *)OpenLibrary((CONST_STRPTR)"intuition.library", 37);
	GfxBase = (struct GfxBase *)OpenLibrary((CONST_STRPTR)"graphics.library", 37);
	GadToolsBase = OpenLibrary((CONST_STRPTR)"gadtools.library", 37);
	if (IntuitionBase && GfxBase && GadToolsBase) rc = gui_run();
	if (GadToolsBase) CloseLibrary(GadToolsBase);
	if (GfxBase) CloseLibrary((struct Library *)GfxBase);
	if (IntuitionBase) CloseLibrary((struct Library *)IntuitionBase);
	return rc;
}

static LONG iscsimount_main(void)
{
	LONG rc;
	LocaleOpen();
	if (WBStartupMsg) {
		rc = run_window();
	} else {
		rc = cli_run();
		if (rc == CLI_NO_ARGS) rc = run_window();
	}
	LocaleClose();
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
		if (!WBStartupMsg) PutStr((CONST_STRPTR)"iSCSIMount needs a 68030 or better.\n");
		CloseLibrary((struct Library *)DOSBase);
		return RETURN_FAIL;
	}
	me = FindTask(NULL);
	if ((ULONG)me->tc_SPUpper - (ULONG)me->tc_SPLower >= OWN_STACK_SIZE ||
	    !(stk = (UBYTE *)AllocMem(OWN_STACK_SIZE, MEMF_PUBLIC))) {
		rc = iscsimount_main();
	} else {
		sss.stk_Lower   = stk;
		sss.stk_Upper   = (ULONG)(stk + OWN_STACK_SIZE);
		sss.stk_Pointer = (APTR)sss.stk_Upper;
		rc = RunOnStack(&sss, iscsimount_main);
		FreeMem(stk, OWN_STACK_SIZE);
	}
	CloseLibrary((struct Library *)DOSBase);
	return (int)rc;
}
