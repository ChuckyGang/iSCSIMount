/* iscsi.device: Resident tag, AUTOINIT tables and register trampolines.
 *
 * Same scheme as NewInstall's newinstall.library: exec calls the vectors
 * with arguments in registers, the Bartman gcc only does stack calls, so
 * each vector pushes its registers and jsr's a plain C *Impl function in
 * src/amiga/device.c. Vector order is fixed by exec (Open, Close, Expunge,
 * Reserved, BeginIO, AbortIO).
 */

	.section .text
	.balign 2

RTC_MATCHWORD = 0x4afc
RTF_AUTOINIT  = 0x80
NT_DEVICE     = 3

	/* Runs if someone executes the file: return -1, do nothing. Also must
	 * be the first code in the file (see NewInstall's notes). */
	.globl  _start
_start:
	moveq   #-1,d0
	rts

	.globl  RomTag
RomTag:
	.word   RTC_MATCHWORD
	.long   RomTag
	.long   EndCode
	.byte   RTF_AUTOINIT
	.byte   1                   /* version, keep in step with src/amiga/version.h */
	.byte   NT_DEVICE
	.byte   0
	.long   DevName
	.long   DevIdString
	.long   D_InitTable

	.globl  DevName
DevName:
	.asciz  "iscsi.device"
	.balign 2

	.globl  DevIdString
DevIdString:
	.ascii  "iscsi.device 1.1 (24.12.2026)"
	.byte   13, 10, 0
	.balign 2

D_InitTable:
	.long   64                  /* sizeof(struct IscDevBase), checked in device.c */
	.long   D_FuncTable
	.long   0
	.long   D_Init

D_FuncTable:
	.long   D_Open
	.long   D_Close
	.long   D_Expunge
	.long   D_Reserved
	.long   D_BeginIO
	.long   D_AbortIO
	.long   -1

/* d0 = device base, a0 = segment list, a6 = SysBase */
D_Init:
	move.l  a6,-(sp)
	move.l  a0,-(sp)
	move.l  d0,-(sp)
	jsr     DevInitImpl
	lea     12(sp),sp
	rts

/* d0 = unit, a1 = IORequest, d1 = flags, a6 = device */
D_Open:
	movem.l d2-d7/a2-a5,-(sp)
	move.l  d1,-(sp)
	move.l  a1,-(sp)
	move.l  d0,-(sp)
	move.l  a6,-(sp)
	jsr     DevOpenImpl
	lea     16(sp),sp
	movem.l (sp)+,d2-d7/a2-a5
	rts

/* a1 = IORequest, a6 = device. Returns seglist or 0. */
D_Close:
	movem.l d2-d7/a2-a5,-(sp)
	move.l  a1,-(sp)
	move.l  a6,-(sp)
	jsr     DevCloseImpl
	addq.l  #8,sp
	movem.l (sp)+,d2-d7/a2-a5
	rts

/* a6 = device */
D_Expunge:
	movem.l d2-d7/a2-a5,-(sp)
	move.l  a6,-(sp)
	jsr     DevExpungeImpl
	addq.l  #4,sp
	movem.l (sp)+,d2-d7/a2-a5
	rts

D_Reserved:
	moveq   #0,d0
	rts

/* a1 = IORequest, a6 = device */
D_BeginIO:
	movem.l d0-d7/a0-a6,-(sp)
	move.l  a1,-(sp)
	move.l  a6,-(sp)
	jsr     DevBeginIOImpl
	addq.l  #8,sp
	movem.l (sp)+,d0-d7/a0-a6
	rts

/* a1 = IORequest, a6 = device. Returns 0 or error. */
D_AbortIO:
	movem.l d1-d7/a0-a6,-(sp)
	move.l  a1,-(sp)
	move.l  a6,-(sp)
	jsr     DevAbortIOImpl
	addq.l  #8,sp
	movem.l (sp)+,d1-d7/a0-a6
	rts

/* Unit process entry (CreateNewProc NP_Entry). Plain C call, no args;
 * but keep a6 etc. safe for the DOS exit code. */
	.globl  UnitProcEntry
UnitProcEntry:
	movem.l d2-d7/a2-a6,-(sp)
	jsr     UnitProcImpl
	movem.l (sp)+,d2-d7/a2-a6
	rts

EndCode:
