# iSCSI for the Amiga

Use a disk on a NAS (or any iSCSI target) as a hard disk on AmigaOS 3.x.
Needs a 68030 or better and a running TCP/IP stack (Roadshow, AmiTCP,
Miami, or the emulated bsdsocket.library of an emulator).

## Download

Newest build (rebuilt on every change): `iSCSIMount-PROTO.lha`, under
**Releases** on the project page:
https://github.com/ChuckyGang/iSCSIMount

## Install

Copy `iSCSIMount` (and its icon) anywhere. That is all: `iscsi.device` is
built into iSCSIMount and loaded into memory when it is needed. Nothing goes
to DEVS: except the settings file `DEVS:iSCSI.config`. (The archive's
`Devs/iscsi.device` is only for other programs that want to open the device
before iSCSIMount has run, e.g. HDToolBox right after a reboot.)

To mount disks at every startup, also copy `iSCSIStartup` (and its icon)
to the `WBStartup` drawer, see *At startup* below.

**Status: early version.** Tested on real Amiga hardware, and on Linux
against the test target. Keep a backup of what you put on the disk.

## Use

1. On the NAS, make an iSCSI target (LUN) for the Amiga.
2. Start iSCSIMount, type the NAS address, press **Find disks**.
3. If the NAS refuses: allow the name shown under *This Amiga's iSCSI name*
   in the NAS's initiator list (ACL), or fill in CHAP user/secret.
4. Select the disk and press **Use and mount**. A new, empty disk has to be
   partitioned first: use AmiPart or HDToolBox on `iscsi.device`, the unit
   number shown in the list, then **Mount**.

The unit list shows whether each disk is `online` (connected), `offline`
(nobody uses it, so there is no connection) or `lost` (in use, but the
connection is down). **Info** tells more about the selected unit: how long
it has been connected, reconnects, how much was read and written and how
fast, the speed right now, response time and errors. Its **Speed test**
only reads.

Partitions mount with the names from their RDB. A name that is already in
use (say a local DH0:) gets `_1`. Filesystems that the Amiga lacks (PFS3,
SFS) are loaded from the disk's RDB, as at boot.

### At startup

Select a unit and tick **At startup** (or tick *Mount at startup* before
adding it; remove the tick to stop mounting it),
then drag `iSCSIStartup` (program and icon) into the `WBStartup` drawer.

iSCSIStartup is a commodity. It waits quietly until TCP/IP is running and
the NAS answers, mounts the marked units, and quits. If the NAS is off it
keeps looking, every 3 seconds at first and every 10 seconds after a few
minutes, so the disks appear when you switch the NAS on. While it waits,
Exchange can show what it is waiting for, pause it or remove it.

Without Workbench, use the Shell command in a script instead. `WAIT` keeps
trying until the NAS answers; without it there is one attempt:

    Run >NIL: iSCSIMount MOUNTALL WAIT

### Shell

    iSCSIMount DISCOVER=<nas> [PORT=3260] [USER=u SECRET=s]
    iSCSIMount ADD HOST=<nas> TARGET=<iqn> [LUN=0] [USER=u SECRET=s] [AUTO]
    iSCSIMount MOUNT=<unit> | UNMOUNT=<unit> | REMOVE=<unit>
    iSCSIMount MOUNTALL [WAIT] | LIST | INITIATOR=<iqn>
    iSCSIMount INFO=<unit> [SPEED]

## Dropped connections

iscsi.device reconnects on its own: same session (ISID) and the command is
sent again, waiting 0.5 s and doubling up to 4 s between tries. It keeps
trying for `RECONNECT` seconds (default 120, 0 = forever) before a read or
write fails. The NAS's pings (NOP-In) are answered while idle.

## DEVS:iSCSI.config

    INITIATOR=iqn.2026-12.nu.thegang:amiga-1a2b3c
    UNIT=0 HOST=192.168.1.10 TARGET=iqn.2004-04.com.nas:amiga LUN=0 MOUNT=YES
    UNIT=1 HOST=nas:3260 TARGET=iqn... USER=amiga SECRET="chap secret"

More keys: `PORT TIMEOUT RECONNECT MAXTRANSFER DEBUG`. Hand edits are kept
when iSCSIMount writes the file.

## Translations

Both programs use `iSCSIMount.catalog` through locale.library. To translate
them, start from `Catalogs/iSCSIMount.ct` in the archive and follow
`Catalogs/README.txt`. Protocol errors from the NAS connection stay English.

## Build

    make            # out/iSCSIMount, out/iSCSIStartup (+ .info), out/iscsi.device  (Bartman gcc)
    make aminet     # out/aminet/iSCSIMount.lha and .readme, ready to upload
    make test       # protocol tests on Linux against test/target.py
    make -C host gui && python3 test/tool_tests.py   # iSCSIMount on Linux

Contact: chucky@thegang.nu
