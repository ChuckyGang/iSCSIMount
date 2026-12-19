#ifndef VERSION_H
#define VERSION_H

#define ISCSIMOUNT_VERNUM   "0.1"
#define ISCSIMOUNT_VERDATE  "19.12.2026"      /* dd.mm.yyyy, update with VERNUM */
#define ISCSIMOUNT_VERSION  "V" ISCSIMOUNT_VERNUM
#define ISCSIMOUNT_VERTITLE "iSCSIMount " ISCSIMOUNT_VERSION
/* AmigaOS "Version" command string; defined in main.c (kept alive there). */
#define ISCSIMOUNT_VERSTRING "$VER: iSCSIMount " ISCSIMOUNT_VERNUM " (" ISCSIMOUNT_VERDATE ")"

/* Defined in build.c, recompiled on every build (see Makefile). */
extern const char ISCSIMount_BuildStamp[];

#endif
