/* iSCSIMount command line (no arguments = the window).
 *
 *   iSCSIMount DISCOVER=<host> [PORT=n] [USER=u SECRET=s]   list targets and LUNs
 *   iSCSIMount ADD HOST=<host> TARGET=<iqn> [LUN=n] [PORT=n] [USER=u SECRET=s] [AUTO]
 *   iSCSIMount MOUNT=<unit> | UNMOUNT=<unit> | REMOVE=<unit>
 *   iSCSIMount MOUNTALL         mount every unit marked MOUNT=YES (for S:User-Startup,
 *                               after the TCP/IP stack is up); with WAIT it keeps
 *                               trying until the NAS answers (Ctrl-C stops)
 *   iSCSIMount LIST             configured units
 *   iSCSIMount INFO=<unit> [SPEED]   connection, traffic; SPEED runs a read test
 *   iSCSIMount INITIATOR=<iqn>  set this Amiga's iSCSI name
 */
#ifdef ISCSI_HOST
#include "amiga_compat.h"
#endif
#include <exec/types.h>
#include <dos/dos.h>
#include <dos/rdargs.h>
#include <proto/exec.h>
#include <proto/dos.h>

#include "cli.h"
#include "tool.h"
#include "plat.h"
#include "version.h"
#include "locale_support.h"

#ifndef DP_SIPTR_DEFINED
typedef LONG SIPTR;
#endif

#define TEMPLATE "DISCOVER/K,HOST/K,PORT/K,TARGET/K,LUN/K,USER/K,SECRET/K,ADD/S,AUTO/S," \
                 "MOUNT/K,UNMOUNT/K,REMOVE/K,MOUNTALL/S,LIST/S,INITIATOR/K,WAIT/S,INFO/K,SPEED/S"
enum { A_DISCOVER, A_HOST, A_PORT, A_TARGET, A_LUN, A_USER, A_SECRET, A_ADD, A_AUTO,
       A_MOUNT, A_UNMOUNT, A_REMOVE, A_MOUNTALL, A_LIST, A_INITIATOR, A_WAIT, A_INFO, A_SPEED, A_COUNT };

static void out(const char *fmt, ...)
{
	char buf[400];
	va_list ap;
	va_start(ap, fmt);
	isc_vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	plat_puts(buf);
}

static int num(SIPTR *a, int i, u32 def, u32 *v)
{
	if (!a[i]) { *v = def; return 0; }
	if (isc_parse_u32((const char *)a[i], v)) {
		out(GS(MSG_CLI_BAD_NUMBER), (const char *)a[i]);
		return -1;
	}
	return 0;
}

static void progress(void *ud, const char *msg)
{
	(void)ud;
	if (msg[0]) out("%s\n", msg);
}

static LONG do_mount_wait(void)
{
	tool_auto *w = (tool_auto *)plat_alloc(sizeof(*w));
	char err[200];
	LONG rc = RETURN_OK;
	int n;
	if (!w) return RETURN_FAIL;
	n = tool_auto_init(w, err, sizeof(err));
	if (n < 0) { out("%s\n", err); rc = RETURN_ERROR; }
	while (n > 0 && (n = tool_auto_step(w, progress, NULL)) > 0) {
		plat_sleep(3);
		if (plat_break()) { rc = RETURN_WARN; break; }
	}
	plat_free(w);
	return rc;
}

static int do_discover(SIPTR *a)
{
	tool_lun *l = (tool_lun *)plat_alloc(sizeof(tool_lun) * TOOL_MAX_LUNS);
	int n = 0, i;
	u32 port;
	char err[200], size[24];
	volatile s32 stop = 0;
	if (!l) return RETURN_FAIL;
	if (num(a, A_PORT, 3260, &port)) { plat_free(l); return RETURN_ERROR; }
	if (tool_scan((const char *)a[A_DISCOVER], port, (const char *)a[A_USER], (const char *)a[A_SECRET],
	              l, TOOL_MAX_LUNS, &n, progress, NULL, &stop, err, sizeof(err))) {
		out("%s\n", err);
		plat_free(l);
		return RETURN_ERROR;
	}
	for (i = 0; i < n; i++) {
		if (l[i].ok) {
			tool_size_text(l[i].blocks, l[i].block_size, size, sizeof(size));
			out("%s LUN %u: %s %s, %s%s", l[i].target, l[i].lun, l[i].vendor, l[i].product, size,
			    l[i].write_protected ? GS(MSG_READONLY) : "");
		} else {
			out("%s LUN %u: %s", l[i].target, l[i].lun, l[i].note);
		}
		if (l[i].unit >= 0) out(GS(MSG_CLI_IS_UNIT), l[i].unit);
		out("\n");
	}
	plat_free(l);
	return RETURN_OK;
}

static LONG do_info(u32 unit, int speed)
{
	static const LONG labels[TI_LINES] = { MSG_TI_NAS, MSG_TI_TARGET, MSG_TI_DISK, MSG_TI_VOLUMES, MSG_TI_STATE,
		MSG_TI_READ, MSG_TI_WRITTEN, MSG_TI_NOW, MSG_TI_RESPONSE, MSG_TI_ERRORS };
	tool_info *t = (tool_info *)plat_alloc(sizeof(*t));
	char msg[300];
	LONG rc = RETURN_ERROR;
	int i;
	if (!t) return RETURN_FAIL;
	if (!tool_unit_info(unit, t, 1, msg, sizeof(msg))) {
		for (i = 0; i < TI_LINES; i++)
			if (i != TI_NOW) out("%-12s%s\n", GS(labels[i]), t->text[i]);
		rc = RETURN_OK;
		if (speed) {
			out("%s\n", GS(MSG_SPEED_RUNNING));
			if (tool_speed_test(unit, msg, sizeof(msg))) rc = RETURN_ERROR;
			out("%s\n", msg);
		}
	} else {
		out("%s\n", msg);
	}
	plat_free(t);
	return rc;
}

static int do_list(void)
{
	tool_unit *u = (tool_unit *)plat_alloc(sizeof(tool_unit) * TOOL_MAX_UNITS);
	int n = 0, i;
	char err[160], ini[ISC_NAME_MAX];
	if (!u) return RETURN_FAIL;
	tool_initiator(ini, sizeof(ini));
	out(GS(MSG_CLI_INITIATOR), ini);
	if (tool_units(u, TOOL_MAX_UNITS, &n, err, sizeof(err))) {
		out("%s\n", err);
		plat_free(u);
		return RETURN_ERROR;
	}
	if (!n) out("%s\n", GS(MSG_CLI_NO_UNITS));
	for (i = 0; i < n; i++) {
		out("%u: %s:%u %s LUN %u%s", u[i].unit, u[i].cfg.host, u[i].cfg.port, u[i].cfg.target,
		    u[i].cfg.lun, u[i].cfg.automount ? " MOUNT=YES" : "");
		if (u[i].mounted) out(GS(MSG_CLI_MOUNTED_AS), u[i].names);
		if (u[i].link) out(" (%s)", GS(u[i].link == TOOL_LINK_ON ? MSG_LINK_ON : MSG_LINK_LOST));
		out("\n");
	}
	plat_free(u);
	return RETURN_OK;
}

LONG cli_run(void)
{
	SIPTR a[A_COUNT];
	struct RDArgs *rd;
	LONG rc = RETURN_OK;
	char msg[300];
	u32 v;
	int i, any = 0;

	for (i = 0; i < A_COUNT; i++) a[i] = 0;
	rd = ReadArgs((STRPTR)TEMPLATE, (void *)a, NULL);
	if (!rd) {
		PrintFault(IoErr(), (STRPTR)"iSCSIMount");
		return RETURN_ERROR;
	}
	for (i = 0; i < A_COUNT; i++) if (a[i]) any = 1;
	if (!any) { FreeArgs(rd); return CLI_NO_ARGS; }

	if (a[A_INITIATOR]) {
		if (tool_set_initiator((const char *)a[A_INITIATOR], msg, sizeof(msg))) { out("%s\n", msg); rc = RETURN_ERROR; }
	} else if (a[A_DISCOVER]) {
		rc = do_discover(a);
	} else if (a[A_ADD]) {
		tool_lun l;
		u32 unit, port, lun;
		if (!a[A_HOST] || !a[A_TARGET]) { out("%s\n", GS(MSG_CLI_ADD_NEEDS)); rc = RETURN_ERROR; goto done; }
		if (num(a, A_PORT, 3260, &port) || num(a, A_LUN, 0, &lun)) { rc = RETURN_ERROR; goto done; }
		isc_memset(&l, 0, sizeof(l));
		isc_strlcpy(l.host, (const char *)a[A_HOST], sizeof(l.host));
		isc_strlcpy(l.target, (const char *)a[A_TARGET], sizeof(l.target));
		l.port = port;
		l.lun = lun;
		if (tool_add_unit(&l, (const char *)a[A_USER], (const char *)a[A_SECRET], a[A_AUTO] != 0, &unit, msg, sizeof(msg))) {
			out("%s\n", msg);
			rc = RETURN_ERROR;
		} else {
			out(GS(MSG_CLI_ADDED), unit, unit);
		}
	} else if (a[A_MOUNT]) {
		if (num(a, A_MOUNT, 0, &v)) { rc = RETURN_ERROR; goto done; }
		if (tool_mount(v, msg, sizeof(msg))) rc = RETURN_WARN;
		out("%s\n", msg);
	} else if (a[A_UNMOUNT]) {
		if (num(a, A_UNMOUNT, 0, &v)) { rc = RETURN_ERROR; goto done; }
		if (tool_unmount(v, msg, sizeof(msg))) rc = RETURN_WARN;
		out("%s\n", msg);
	} else if (a[A_REMOVE]) {
		if (num(a, A_REMOVE, 0, &v)) { rc = RETURN_ERROR; goto done; }
		if (tool_remove_unit(v, msg, sizeof(msg))) { out("%s\n", msg); rc = RETURN_ERROR; }
		else out(GS(MSG_CLI_REMOVED), v);
	} else if (a[A_MOUNTALL]) {
		if (a[A_WAIT]) rc = do_mount_wait();
		else if (tool_mount_all(progress, NULL)) rc = RETURN_WARN;
	} else if (a[A_INFO]) {
		if (num(a, A_INFO, 0, &v)) { rc = RETURN_ERROR; goto done; }
		rc = do_info(v, a[A_SPEED] != 0);
	} else if (a[A_LIST]) {
		rc = do_list();
	} else {
		out("%s\n", GS(MSG_CLI_USAGE));
		rc = RETURN_ERROR;
	}
done:
	FreeArgs(rd);
	return rc;
}
