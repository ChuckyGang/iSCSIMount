/* Public interface of iscsi.device beyond the standard trackdisk/TD64/NSD/
 * HD_SCSICMD commands. Shared with iSCSIMount. */
#ifndef ISCSI_DEV_H
#define ISCSI_DEV_H

#include <exec/types.h>

#define ISCSI_DEVNAME "iscsi.device"

/* Private: io_Data -> struct IscsiStatus, io_Length = sizeof. Quick. */
#define ISCSICMD_STATUS 0x2001

#define ISCSI_STATUS_VERSION 2

/* OpenDevice flag: only if the unit is running already, never log in.
 * Devices before 1.1 do not know it (check lib_Revision). */
#define ISCSIF_PEEK 0x80000000UL

struct IscsiStatus {
	ULONG is_Version;        /* ISCSI_STATUS_VERSION */
	ULONG is_Connected;      /* session logged in right now */
	ULONG is_Reconnects;     /* sessions restored since open */
	ULONG is_Errors;         /* I/O requests that failed */
	ULONG is_BlockSize;
	ULONG is_BlocksHi;       /* capacity in blocks, 64 bit */
	ULONG is_BlocksLo;
	ULONG is_WriteProtected;
	char  is_Host[128];
	ULONG is_Port;
	char  is_Target[224];
	ULONG is_Lun;
	char  is_Vendor[9];
	char  is_Product[17];
	char  is_Revision[5];
	char  is_pad;
	char  is_LastError[160];
	/* Version 2. A version 1 caller passes the shorter io_Length and gets
	 * the fields above. 64-bit values are high, low. Ticks are E clock
	 * ticks spent on requests that worked, 0 without timer.device. */
	ULONG is_ConnectedSecs;  /* age of this session */
	ULONG is_HeardSecs;      /* since the target last sent something */
	ULONG is_TickFreq;       /* E clock ticks per second */
	ULONG is_Reads, is_Writes;
	ULONG is_ReadBytes[2], is_WriteBytes[2];
	ULONG is_ReadTicks[2], is_WriteTicks[2];
	ULONG is_MaxTicks;       /* slowest request */
};
#define ISCSI_STATUS_V1_SIZE ((ULONG)&((struct IscsiStatus *)0)->is_ConnectedSecs)

/* TD64 / NSD command numbers (devices/newstyle.h is not in every SDK). */
#ifndef TD_READ64
#define TD_READ64        24
#define TD_WRITE64       25
#define TD_SEEK64        26
#define TD_FORMAT64      27
#endif
#ifndef NSCMD_DEVICEQUERY
#define NSCMD_DEVICEQUERY 0x4000
#define NSCMD_TD_READ64   0xC000
#define NSCMD_TD_WRITE64  0xC001
#define NSCMD_TD_SEEK64   0xC002
#define NSCMD_TD_FORMAT64 0xC003
#define NSDEVTYPE_TRACKDISK 5
struct NSDeviceQueryResult {
	ULONG  DevQueryFormat;
	ULONG  SizeAvailable;
	UWORD  DeviceType;
	UWORD  DeviceSubType;
	UWORD *SupportedCommands;
};
#endif

#endif
