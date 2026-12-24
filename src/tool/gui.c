/*
 * gui.c - the iSCSIMount window (GadTools, font sensitive).
 *
 *   Portal [          ] Port [3260]  [Find disks]
 *   CHAP user [       ]  Secret [       ]   (only if the NAS asks)
 *   Disks on the portal                       (listview)
 *   [x] Mount at startup   [Use and mount]
 *   Units of iscsi.device                     (listview)
 *   [Mount] [Unmount] [Info] [x] At startup [Remove] [About]
 *   This Amiga's iSCSI name [iqn....]  [Set]
 *   status line
 *
 * The same source is the Linux window (host/gui: Intuition/GadTools on
 * SDL2), used by the headless GUI test; pointers in tag lists are cast to
 * IPTR for that reason.
 */
#ifdef ISCSI_HOST
#include "amiga_compat.h"
#endif
#include <exec/types.h>
#include <exec/memory.h>
#include <intuition/intuition.h>
#include <intuition/screens.h>
#include <graphics/gfxbase.h>
#include <graphics/rastport.h>
#include <graphics/text.h>
#include <libraries/gadtools.h>
#include <dos/dos.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <proto/gadtools.h>
#include "gt_compat.h"

#include "gui.h"
#include "tool.h"
#include "plat.h"
#include "version.h"
#include "locale_support.h"

#ifndef DP_IPTR_DEFINED
typedef ULONG IPTR;
#endif

enum {
	GID_PORTAL = 1, GID_PORT, GID_FIND, GID_USER, GID_SECRET, GID_LUNS, GID_AUTO, GID_USE,
	GID_UNITS, GID_MOUNT, GID_UNMOUNT, GID_STARTUP, GID_REMOVE, GID_ABOUT, GID_INITIATOR, GID_SETINI,
	GID_INFO, GID_SPEED, GID_CLOSE
};

#define ROW_LEN 160

struct Row { struct Node node; char text[ROW_LEN]; };

struct Gui {
	struct Screen *scr;
	APTR           vi;
	UWORD          fh, cw, baseline, bor_l, bor_t, bor_r, bor_b;
	struct Window *win;
	struct Gadget *glist, *g_portal, *g_port, *g_user, *g_secret, *g_luns, *g_auto, *g_units, *g_ini;
	struct Gadget *g_use, *g_mount, *g_unmount, *g_startup, *g_remove, *g_info;
	struct List    lunl, unitl;
	struct Row     lunrow[TOOL_MAX_LUNS], unitrow[TOOL_MAX_UNITS];
	tool_lun       luns[TOOL_MAX_LUNS];
	tool_unit      units[TOOL_MAX_UNITS];
	int            nluns, nunits;
	LONG           lunsel, unitsel;
	char           portal[ISC_HOST_MAX], portstr[8], user[128], secret[128], initiator[ISC_NAME_MAX];
	UWORD          status_y, win_w, win_h;
	char           status[200];
	ULONG          tsig;            /* timer signal, 0 = no timer */
	BOOL           quit;
};

static void init_list(struct List *l)
{
	l->lh_Head = (struct Node *)&l->lh_Tail;
	l->lh_Tail = NULL;
	l->lh_TailPred = (struct Node *)&l->lh_Head;
}

static void add_tail(struct List *l, struct Node *n)
{
	n->ln_Succ = (struct Node *)&l->lh_Tail;
	n->ln_Pred = l->lh_TailPred;
	l->lh_TailPred->ln_Succ = n;
	l->lh_TailPred = n;
}

static void tag_set(struct Gadget *gad, struct Window *w, ULONG tag, IPTR data)
{
	struct TagItem t[2];
	t[0].ti_Tag = tag; t[0].ti_Data = data;
	t[1].ti_Tag = TAG_DONE; t[1].ti_Data = 0;
	GT_SetGadgetAttrsA(gad, w, NULL, t);
}

static void disable(struct Gadget *gad, struct Window *w, BOOL off) { if (gad) tag_set(gad, w, GA_Disabled, off); }

static const char *gad_string(struct Gadget *gad) { return (const char *)((struct StringInfo *)gad->SpecialInfo)->Buffer; }

static BOOL gad_checked(struct Gadget *gad, struct Window *w)
{
	ULONG v = 0;
	struct TagItem t[2];
	t[0].ti_Tag = GTCB_Checked; t[0].ti_Data = (IPTR)&v;
	t[1].ti_Tag = TAG_DONE; t[1].ti_Data = 0;
	GT_GetGadgetAttrsA(gad, w, NULL, t);
	return v != 0;
}

static LONG ask(struct Window *w, const char *body, const char *gadgets)
{
	struct EasyStruct es;
	char text[600];
	u32 i, n = 0;
	/* The body is a format string for EasyRequest: protect any '%' that
	 * came from outside (error texts, names). */
	for (i = 0; body[i] && n + 2 < sizeof(text); i++) {
		if (body[i] == '%') text[n++] = '%';
		text[n++] = body[i];
	}
	text[n] = 0;
	body = text;
	es.es_StructSize   = sizeof(es);
	es.es_Flags        = 0;
	es.es_Title        = (UBYTE *)ISCSIMOUNT_VERTITLE;
	es.es_TextFormat   = (UBYTE *)body;
	es.es_GadgetFormat = (UBYTE *)gadgets;
	return EasyRequestArgs(w, &es, NULL, NULL);
}

static void tell(struct Window *w, const char *body) { ask(w, body, GS(MSG_OK)); }

static UWORD textw(struct Gui *g, const char *s)
{
	return (UWORD)TextLength(&g->scr->RastPort, (CONST_STRPTR)s, isc_strlen(s));
}

static struct Gadget *mk(struct Gadget *prev, struct NewGadget *ng, ULONG kind, const char *label, UWORD id,
                         ULONG flags, ULONG t1, IPTR d1, ULONG t2, IPTR d2)
{
	struct TagItem t[3];
	t[0].ti_Tag = t1 ? t1 : TAG_IGNORE; t[0].ti_Data = d1;
	t[1].ti_Tag = t2 ? t2 : TAG_IGNORE; t[1].ti_Data = d2;
	t[2].ti_Tag = TAG_DONE; t[2].ti_Data = 0;
	ng->ng_GadgetText = (UBYTE *)label;
	ng->ng_GadgetID = id;
	ng->ng_Flags = flags;
	return prev ? CreateGadgetA(kind, prev, ng, t) : NULL;
}

/* ------------------------------------------------------------ status */

static void draw_status(struct Gui *g)
{
	struct RastPort *rp = g->win->RPort;
	UWORD x = g->bor_l + 6;
	ULONG len = isc_strlen(g->status), max = (ULONG)((g->win_w - g->bor_l - g->bor_r - 12) / g->cw);
	SetAPen(rp, 0);
	RectFill(rp, x, g->status_y, g->win_w - g->bor_r - 1, g->status_y + g->fh - 1);
	SetAPen(rp, 1);
	SetDrMd(rp, JAM1);
	Move(rp, x, g->status_y + g->baseline);
	Text(rp, (CONST_STRPTR)g->status, len > max ? max : len);
}

static void set_status(struct Gui *g, const char *s)
{
	isc_strlcpy(g->status, s, sizeof(g->status));
	if (g->win) draw_status(g);
}

static void progress_cb(void *ud, const char *msg)
{
	set_status((struct Gui *)ud, msg);
}

/* Status line; errors also get a requester. */
static void report(struct Gui *g, const char *msg, int bad)
{
	set_status(g, msg);
	if (bad) tell(g->win, msg);
}

/* ------------------------------------------------------------- lists */

static void fill_luns(struct Gui *g)
{
	int i;
	char size[24];
	if (g->win) tag_set(g->g_luns, g->win, GTLV_Labels, (IPTR)~0UL);
	init_list(&g->lunl);
	for (i = 0; i < g->nluns; i++) {
		tool_lun *l = &g->luns[i];
		struct Row *r = &g->lunrow[i];
		const char *t = l->target;
		/* Long IQNs: the part after ':' is the interesting one. */
		{
			const char *c = t;
			while (*c) { if (*c == ':') t = c + 1; c++; }
		}
		if (l->ok) {
			tool_size_text(l->blocks, l->block_size, size, sizeof(size));
			isc_snprintf(r->text, ROW_LEN, "%-16s LUN %u  %9s  %s %s%s", t, l->lun, size, l->vendor, l->product,
			             l->write_protected ? GS(MSG_READONLY) : "");
		} else {
			isc_snprintf(r->text, ROW_LEN, "%-16s LUN %u  %s", t, l->lun, l->note);
		}
		if (l->unit >= 0) {
			u32 n = isc_strlen(r->text);
			isc_snprintf(r->text + n, ROW_LEN - n, GS(MSG_ROW_UNIT), l->unit);
		}
		r->node.ln_Name = r->text;
		add_tail(&g->lunl, &r->node);
	}
	if (g->win) tag_set(g->g_luns, g->win, GTLV_Labels, (IPTR)&g->lunl);
}

static void update_buttons(struct Gui *g)
{
	BOOL lun_ok = g->lunsel >= 0 && g->lunsel < g->nluns && g->luns[g->lunsel].ok;
	BOOL unit_ok = g->unitsel >= 0 && g->unitsel < g->nunits;
	BOOL mounted = unit_ok && g->units[g->unitsel].mounted;
	disable(g->g_use, g->win, !lun_ok);
	disable(g->g_mount, g->win, !unit_ok || mounted);
	disable(g->g_unmount, g->win, !mounted);
	disable(g->g_startup, g->win, !unit_ok);
	tag_set(g->g_startup, g->win, GTCB_Checked, unit_ok && g->units[g->unitsel].cfg.automount);
	disable(g->g_info, g->win, !unit_ok);
	disable(g->g_remove, g->win, !unit_ok || mounted);
}

static void fill_units(struct Gui *g)
{
	int i;
	char err[160];
	if (g->win) tag_set(g->g_units, g->win, GTLV_Labels, (IPTR)~0UL);
	init_list(&g->unitl);
	if (tool_units(g->units, TOOL_MAX_UNITS, &g->nunits, err, sizeof(err))) {
		g->nunits = 0;
		set_status(g, err);
	}
	for (i = 0; i < g->nunits; i++) {
		tool_unit *u = &g->units[i];
		struct Row *r = &g->unitrow[i];
		const char *t = u->cfg.target, *c;
		for (c = t; *c; c++) if (*c == ':') t = c + 1;
		isc_snprintf(r->text, ROW_LEN, "%2u  %-7s %-10s %s  %s LUN %u%s", u->unit,
		             GS(u->link == TOOL_LINK_ON ? MSG_LINK_ON : u->link == TOOL_LINK_LOST ? MSG_LINK_LOST : MSG_LINK_OFF),
		             u->mounted ? u->names : GS(MSG_NOT_MOUNTED), u->cfg.host, t, u->cfg.lun,
		             u->cfg.automount ? GS(MSG_ROW_STARTUP) : "");
		r->node.ln_Name = r->text;
		add_tail(&g->unitl, &r->node);
	}
	if (g->unitsel >= g->nunits) g->unitsel = -1;
	if (g->win) {
		tag_set(g->g_units, g->win, GTLV_Labels, (IPTR)&g->unitl);
		tag_set(g->g_units, g->win, GTLV_Selected, (ULONG)g->unitsel);
		update_buttons(g);
	}
}

static void select_unit(struct Gui *g, u32 unit)
{
	int i;
	for (i = 0; i < g->nunits; i++)
		if (g->units[i].unit == unit) {
			g->unitsel = i;
			if (g->win) tag_set(g->g_units, g->win, GTLV_Selected, (ULONG)i);
		}
	update_buttons(g);
}

/* ----------------------------------------------------------- actions */

static void read_fields(struct Gui *g)
{
	isc_strlcpy(g->portal, gad_string(g->g_portal), sizeof(g->portal));
	isc_strlcpy(g->portstr, gad_string(g->g_port), sizeof(g->portstr));
	isc_strlcpy(g->user, gad_string(g->g_user), sizeof(g->user));
	isc_strlcpy(g->secret, gad_string(g->g_secret), sizeof(g->secret));
}

static void busy(struct Gui *g, BOOL on)
{
#ifndef ISCSI_HOST
	struct TagItem t[2];
	t[0].ti_Tag = WA_BusyPointer; t[0].ti_Data = on;
	t[1].ti_Tag = TAG_DONE; t[1].ti_Data = 0;
	if (((struct Library *)IntuitionBase)->lib_Version >= 39) SetWindowPointerA(g->win, t);
#else
	(void)g; (void)on;
#endif
}

static void find(struct Gui *g)
{
	char err[200];
	u32 port = 3260;
	volatile s32 stop = 0;
	read_fields(g);
	if (!g->portal[0]) { report(g, GS(MSG_NEED_PORTAL), 1); return; }
	if (g->portstr[0] && isc_parse_u32(g->portstr, &port)) { report(g, GS(MSG_BAD_PORT), 1); return; }
	g->nluns = 0;
	g->lunsel = -1;
	fill_luns(g);
	busy(g, TRUE);
	if (tool_scan(g->portal, port, g->user, g->secret, g->luns, TOOL_MAX_LUNS, &g->nluns,
	              progress_cb, g, &stop, err, sizeof(err))) {
		busy(g, FALSE);
		g->nluns = 0;
		fill_luns(g);
		report(g, err, 1);
		update_buttons(g);
		return;
	}
	busy(g, FALSE);
	fill_luns(g);
	{
		char m[120];
		isc_snprintf(m, sizeof(m), GS(MSG_FOUND), g->nluns);
		set_status(g, m);
	}
	update_buttons(g);
}

static tool_unit *cur_unit(struct Gui *g)
{
	if (g->unitsel < 0 || g->unitsel >= g->nunits) return NULL;
	return &g->units[g->unitsel];
}

static void use_and_mount(struct Gui *g)
{
	tool_lun *l;
	u32 unit;
	char msg[300];
	int r;
	if (g->lunsel < 0 || g->lunsel >= g->nluns) return;
	l = &g->luns[g->lunsel];
	read_fields(g);
	if (tool_add_unit(l, g->user, g->secret, gad_checked(g->g_auto, g->win), &unit, msg, sizeof(msg))) {
		report(g, msg, 1);
		return;
	}
	l->unit = (int)unit;
	fill_luns(g);
	fill_units(g);
	select_unit(g, unit);
	busy(g, TRUE);
	isc_snprintf(msg, sizeof(msg), GS(MSG_MOUNTING), unit);
	set_status(g, msg);
	r = tool_mount(unit, msg, sizeof(msg));
	busy(g, FALSE);
	fill_units(g);
	select_unit(g, unit);
	report(g, msg, r != 0);
	if (!r && cur_unit(g) && cur_unit(g)->mounted && gad_checked(g->g_auto, g->win) &&
	    !plat_startup_installed())
		set_status(g, GS(MSG_STARTUP_HINT));
}

static void mount_sel(struct Gui *g, BOOL mount)
{
	tool_unit *u = cur_unit(g);
	char msg[300];
	u32 unit;
	int r;
	if (!u) return;
	unit = u->unit;
	busy(g, TRUE);
	if (mount) {
		isc_snprintf(msg, sizeof(msg), GS(MSG_MOUNTING), unit);
		set_status(g, msg);
		r = tool_mount(unit, msg, sizeof(msg));
	} else {
		r = tool_unmount(unit, msg, sizeof(msg));
	}
	busy(g, FALSE);
	fill_units(g);
	select_unit(g, unit);
	report(g, msg, r != 0);
}

static void toggle_startup(struct Gui *g)
{
	tool_unit *u = cur_unit(g);
	char err[160];
	u32 unit;
	int on;
	if (!u) return;
	unit = u->unit;
	on = gad_checked(g->g_startup, g->win);
	if (tool_set_automount(unit, on, err, sizeof(err))) {
		update_buttons(g);              /* the tick back to what is saved */
		report(g, err, 1);
		return;
	}
	fill_units(g);
	select_unit(g, unit);
	set_status(g, !on ? GS(MSG_STARTUP_OFF) : plat_startup_installed() ? GS(MSG_STARTUP_ON) : GS(MSG_STARTUP_HINT));
}

static void remove_sel(struct Gui *g)
{
	tool_unit *u = cur_unit(g);
	char msg[200];
	int i;
	if (!u) return;
	isc_snprintf(msg, sizeof(msg), GS(MSG_ASK_REMOVE), u->unit);
	if (ask(g->win, msg, GS(MSG_YESNO)) != 1) return;
	if (tool_remove_unit(u->unit, msg, sizeof(msg))) { report(g, msg, 1); return; }
	for (i = 0; i < g->nluns; i++) if (g->luns[i].unit == (int)u->unit) g->luns[i].unit = -1;
	g->unitsel = -1;
	fill_luns(g);
	fill_units(g);
	set_status(g, "");
}

static void set_initiator(struct Gui *g)
{
	char err[160];
	if (tool_set_initiator(gad_string(g->g_ini), err, sizeof(err))) { report(g, err, 1); return; }
	tool_initiator(g->initiator, sizeof(g->initiator));
	tag_set(g->g_ini, g->win, GTST_String, (IPTR)g->initiator);
	set_status(g, GS(MSG_INI_SAVED));
}

static void about(struct Gui *g)
{
	char s[500];
	isc_snprintf(s, sizeof(s), GS(MSG_ABOUT), ISCSIMOUNT_VERTITLE, ISCSIMount_BuildStamp, plat_conf_name());
	tell(g->win, s);
}

static struct Window *open_win(struct Gui *g, const char *title, UWORD w, UWORD h, struct Gadget *gl)
{
	struct TagItem wt[11];
	LONG i = 0;
	if (w > g->scr->Width) w = g->scr->Width;
	if (h > g->scr->Height) h = g->scr->Height;
	wt[i].ti_Tag = WA_Left;      wt[i++].ti_Data = (ULONG)((g->scr->Width - w) / 2);
	wt[i].ti_Tag = WA_Top;       wt[i++].ti_Data = (ULONG)((g->scr->Height - h) / 2);
	wt[i].ti_Tag = WA_Width;     wt[i++].ti_Data = w;
	wt[i].ti_Tag = WA_Height;    wt[i++].ti_Data = h;
	wt[i].ti_Tag = WA_Title;     wt[i++].ti_Data = (IPTR)title;
	wt[i].ti_Tag = WA_Gadgets;   wt[i++].ti_Data = (IPTR)gl;
	wt[i].ti_Tag = WA_PubScreen; wt[i++].ti_Data = (IPTR)g->scr;
	wt[i].ti_Tag = WA_IDCMP;     wt[i++].ti_Data = IDCMP_CLOSEWINDOW | IDCMP_GADGETUP | IDCMP_REFRESHWINDOW |
	                                               IDCMP_GADGETDOWN | IDCMP_MOUSEMOVE | IDCMP_MOUSEBUTTONS |
	                                               IDCMP_INTUITICKS | IDCMP_ACTIVEWINDOW;
	wt[i].ti_Tag = WA_Flags;     wt[i++].ti_Data = WFLG_DRAGBAR | WFLG_DEPTHGADGET | WFLG_CLOSEGADGET |
	                                               WFLG_ACTIVATE | WFLG_SMART_REFRESH;
	wt[i].ti_Tag = TAG_DONE;     wt[i].ti_Data = 0;
	{
		struct Window *win = OpenWindowTagList(NULL, wt);
		if (win) GT_RefreshWindow(win, NULL);
		return win;
	}
}

/* Wait for the window or the timer. TRUE = the timer. */
static BOOL wait_window(struct Gui *g, struct Window *w)
{
#ifndef ISCSI_HOST
	if (g->tsig) return (Wait((1UL << w->UserPort->mp_SigBit) | g->tsig) & g->tsig) != 0;
#else
	(void)g;
#endif
	WaitPort(w->UserPort);
	return FALSE;
}

/* Connections come and go without us: keep the unit list right. Rebuilt
 * only when something changed, so it does not flicker. */
static void check_links(struct Gui *g)
{
	int i;
	for (i = 0; i < g->nunits; i++)
		if (tool_link(g->units[i].unit) != g->units[i].link) { fill_units(g); return; }
}

/* ------------------------------------------------------- info window */

struct InfoWin {
	struct Window *win;
	tool_info ti;
	char shown[TI_LINES + 1][120];     /* + the speed test line */
	UWORD x, vx, y, right;
};

static void info_line(struct Gui *g, struct InfoWin *iw, int line, const char *text, BOOL force)
{
	struct RastPort *rp = iw->win->RPort;
	UWORD y = iw->y + line * (g->fh + 2), x = line == TI_LINES ? iw->x : iw->vx;
	ULONG len = isc_strlen(text), max = (iw->right - x + 1) / g->cw;
	if (!force && !isc_strcmp(iw->shown[line], text)) return;
	isc_strlcpy(iw->shown[line], text, sizeof(iw->shown[line]));
	SetAPen(rp, 0);
	RectFill(rp, x, y, iw->right, y + g->fh - 1);
	SetAPen(rp, 1);
	SetDrMd(rp, JAM1);
	Move(rp, x, y + g->baseline);
	Text(rp, (CONST_STRPTR)text, len > max ? max : len);
}

static void info_draw(struct Gui *g, struct InfoWin *iw, u32 unit, BOOL probe)
{
	char err[160];
	int i;
	if (tool_unit_info(unit, &iw->ti, probe, err, sizeof(err))) return;
	for (i = 0; i < TI_LINES; i++) info_line(g, iw, i, iw->ti.text[i], FALSE);
}

static void info_window(struct Gui *g)
{
	static const LONG labels[TI_LINES] = { MSG_TI_NAS, MSG_TI_TARGET, MSG_TI_DISK, MSG_TI_VOLUMES, MSG_TI_STATE,
		MSG_TI_READ, MSG_TI_WRITTEN, MSG_TI_NOW, MSG_TI_RESPONSE, MSG_TI_ERRORS };
	tool_unit *u = cur_unit(g);
	struct InfoWin *iw;
	struct Gadget *gl = NULL, *prev;
	struct NewGadget ng;
	UWORD pad = 4, bh = g->fh + 6, lw = 0, by, bw, w, i;
	char title[60], msg[200];
	BOOL done = FALSE;
	u32 unit;
	if (!u) return;
	unit = u->unit;
	iw = (struct InfoWin *)plat_alloc(sizeof(*iw));
	if (!iw) return;
	for (i = 0; i < TI_LINES; i++) {
		w = textw(g, GS(labels[i]));
		if (w > lw) lw = w;
	}
	iw->x = g->bor_l + 8;
	iw->vx = iw->x + lw + 2 * g->cw;
	iw->y = g->bor_t + 6;
	w = g->win_w;
	iw->right = w - g->bor_r - 5;
	by = iw->y + (TI_LINES + 1) * (g->fh + 2) + 6;

	if (!CreateContext(&gl)) { plat_free(iw); return; }
	isc_memset(&ng, 0, sizeof(ng));
	ng.ng_VisualInfo = g->vi;
	ng.ng_TextAttr = g->scr->Font;
	ng.ng_TopEdge = by;
	ng.ng_Height = bh;
	bw = textw(g, GS(MSG_BTN_SPEED)) + 24;
	ng.ng_LeftEdge = iw->x; ng.ng_Width = bw;
	prev = mk(gl, &ng, BUTTON_KIND, GS(MSG_BTN_SPEED), GID_SPEED, PLACETEXT_IN, 0, 0, 0, 0);
	ng.ng_LeftEdge = w - g->bor_r - 8 - bw;
	prev = mk(prev, &ng, BUTTON_KIND, GS(MSG_BTN_CLOSE), GID_CLOSE, PLACETEXT_IN, 0, 0, 0, 0);
	isc_snprintf(title, sizeof(title), GS(MSG_INFO_TITLE), unit);
	if (prev) iw->win = open_win(g, title, w, by + bh + pad + g->bor_b, gl);
	if (!iw->win) { FreeGadgets(gl); plat_free(iw); return; }

	SetAPen(iw->win->RPort, 1);
	SetDrMd(iw->win->RPort, JAM1);
	for (i = 0; i < TI_LINES; i++) {
		const char *l = GS(labels[i]);
		Move(iw->win->RPort, iw->x, iw->y + i * (g->fh + 2) + g->baseline);
		Text(iw->win->RPort, (CONST_STRPTR)l, isc_strlen(l));
	}
	info_draw(g, iw, unit, FALSE);          /* at once ... */
	info_draw(g, iw, unit, TRUE);           /* ... and with the NAS asked, 3 s at most */
	plat_timer_again(1);
	while (!done) {
		struct IntuiMessage *m;
		BOOL speed = FALSE;
		if (wait_window(g, iw->win)) {
			info_draw(g, iw, unit, FALSE);
			plat_timer_again(1);
		}
		while ((m = GT_GetIMsg(iw->win->UserPort)) != NULL) {
			ULONG cls = m->Class;
			struct Gadget *gad = (struct Gadget *)m->IAddress;
			UWORD id = cls == IDCMP_GADGETUP ? gad->GadgetID : 0;
			GT_ReplyIMsg(m);
			if (cls == IDCMP_REFRESHWINDOW) { GT_BeginRefresh(iw->win); GT_EndRefresh(iw->win, TRUE); }
			if (cls == IDCMP_CLOSEWINDOW || id == GID_CLOSE) done = TRUE;
			if (id == GID_SPEED) speed = TRUE;
		}
		if (speed && !done) {
			info_line(g, iw, TI_LINES, GS(MSG_SPEED_RUNNING), TRUE);
			tool_speed_test(unit, msg, sizeof(msg));
			info_line(g, iw, TI_LINES, msg, TRUE);
			iw->ti.have_prev = 0;       /* "right now" is not about the test */
			info_draw(g, iw, unit, FALSE);
			plat_timer_again(1);
		}
	}
	CloseWindow(iw->win);
	FreeGadgets(gl);
	plat_free(iw);
	check_links(g);
	plat_timer_again(2);
}

/* A disk that is a unit already: the tick box next to Use and mount shows
 * its setting, or pressing that button would silently change it. */
static void lun_selected(struct Gui *g)
{
	int i;
	if (g->lunsel >= 0 && g->lunsel < g->nluns && g->luns[g->lunsel].unit >= 0)
		for (i = 0; i < g->nunits; i++)
			if ((int)g->units[i].unit == g->luns[g->lunsel].unit)
				tag_set(g->g_auto, g->win, GTCB_Checked, g->units[i].cfg.automount != 0);
	update_buttons(g);
}

static void handle(struct Gui *g, ULONG cls, UWORD code, struct Gadget *gad)
{
	if (cls == IDCMP_CLOSEWINDOW) { g->quit = TRUE; return; }
	if (cls == IDCMP_REFRESHWINDOW) { GT_BeginRefresh(g->win); draw_status(g); GT_EndRefresh(g->win, TRUE); return; }
	if (cls == IDCMP_ACTIVEWINDOW) {
		/* Back from another program (AmiPart, HDToolBox, a Shell): it may
		 * have mounted or unmounted volumes on our units meanwhile. */
		LONG keep = g->unitsel;
		u32 unit = keep >= 0 && keep < g->nunits ? g->units[keep].unit : 0xFFFFFFFFu;
		fill_units(g);
		if (unit != 0xFFFFFFFFu) select_unit(g, unit);
		return;
	}
	if (cls != IDCMP_GADGETUP) return;
	switch (gad->GadgetID) {
	case GID_PORTAL:  if (code != 9) find(g); break;   /* Return, not Tab */
	case GID_FIND:    find(g); break;
	case GID_LUNS:    g->lunsel = code; lun_selected(g); break;
	case GID_USE:     use_and_mount(g); break;
	case GID_UNITS:   g->unitsel = code; update_buttons(g); break;
	case GID_MOUNT:   mount_sel(g, TRUE); break;
	case GID_UNMOUNT: mount_sel(g, FALSE); break;
	case GID_INFO:    info_window(g); break;
	case GID_STARTUP: toggle_startup(g); break;
	case GID_REMOVE:  remove_sel(g); break;
	case GID_ABOUT:   about(g); break;
	case GID_INITIATOR: if (code != 9) set_initiator(g); break;
	case GID_SETINI:  set_initiator(g); break;
	}
}

/* ------------------------------------------------------------- window */

static BOOL build_main(struct Gui *g)
{
	struct Gadget *prev;
	struct NewGadget ng;
	UWORD pad = 4, bh, iw, y, x0, lw, sw, bw, lvh, w2, i, x;
	static const LONG brow[6] = { MSG_BTN_MOUNT, MSG_BTN_UNMOUNT, MSG_BTN_INFO, MSG_BTN_STARTUP, MSG_BTN_REMOVE, MSG_BTN_ABOUT };
	static const UWORD bid[6] = { GID_MOUNT, GID_UNMOUNT, GID_INFO, GID_STARTUP, GID_REMOVE, GID_ABOUT };

	g->win_w = g->scr->Width < 640 ? g->scr->Width : 640;
	iw = g->win_w - g->bor_l - g->bor_r;
	bh = g->fh + 6;
	x0 = g->bor_l + pad;
	lvh = 6 * (g->fh + 1) + 4;

	if (!CreateContext(&g->glist)) return FALSE;
	prev = g->glist;
	isc_memset(&ng, 0, sizeof(ng));
	ng.ng_VisualInfo = g->vi;
	ng.ng_TextAttr = g->scr->Font;

	/* Row 1: portal, port, Find */
	y = g->bor_t + pad;
	lw = textw(g, GS(MSG_PORTAL)) + 8;
	{
		UWORD l2 = textw(g, GS(MSG_CHAP_USER)) + 8;
		if (l2 > lw) lw = l2;
	}
	bw = textw(g, GS(MSG_BTN_FIND)) + 24;
	{
		UWORD pw = textw(g, GS(MSG_PORT)) + 8, pfw = 7 * g->cw;
		sw = iw - 2 * pad - lw - pad - pw - pfw - pad - bw;
		ng.ng_LeftEdge = x0 + lw; ng.ng_TopEdge = y; ng.ng_Width = sw; ng.ng_Height = bh;
		prev = g->g_portal = mk(prev, &ng, STRING_KIND, GS(MSG_PORTAL), GID_PORTAL, PLACETEXT_LEFT,
		                        GTST_String, (IPTR)g->portal, GTST_MaxChars, ISC_HOST_MAX - 1);
		ng.ng_LeftEdge = x0 + lw + sw + pad + pw; ng.ng_Width = pfw;
		prev = g->g_port = mk(prev, &ng, STRING_KIND, GS(MSG_PORT), GID_PORT, PLACETEXT_LEFT,
		                      GTST_String, (IPTR)g->portstr, GTST_MaxChars, 6);
		ng.ng_LeftEdge = g->win_w - g->bor_r - pad - bw; ng.ng_Width = bw;
		prev = mk(prev, &ng, BUTTON_KIND, GS(MSG_BTN_FIND), GID_FIND, PLACETEXT_IN, 0, 0, 0, 0);
	}

	/* Row 2: CHAP */
	y += bh + pad;
	{
		UWORD l2 = textw(g, GS(MSG_SECRET)) + 8;
		w2 = (iw - 2 * pad - lw - pad - l2) / 2;
		ng.ng_LeftEdge = x0 + lw; ng.ng_TopEdge = y; ng.ng_Width = w2;
		prev = g->g_user = mk(prev, &ng, STRING_KIND, GS(MSG_CHAP_USER), GID_USER, PLACETEXT_LEFT,
		                      GTST_String, (IPTR)g->user, GTST_MaxChars, 127);
		ng.ng_LeftEdge = x0 + lw + w2 + pad + l2; ng.ng_Width = iw - 2 * pad - lw - w2 - pad - l2;
		prev = g->g_secret = mk(prev, &ng, STRING_KIND, GS(MSG_SECRET), GID_SECRET, PLACETEXT_LEFT,
		                        GTST_String, (IPTR)g->secret, GTST_MaxChars, 127);
	}

	/* Disks */
	y += bh + pad + g->fh + 2;
	ng.ng_LeftEdge = x0; ng.ng_TopEdge = y; ng.ng_Width = iw - 2 * pad; ng.ng_Height = lvh;
	prev = g->g_luns = mk(prev, &ng, LISTVIEW_KIND, GS(MSG_DISKS), GID_LUNS, PLACETEXT_ABOVE,
	                      GTLV_Labels, (IPTR)&g->lunl, GTLV_ShowSelected, 0);
	y += lvh + pad;
	ng.ng_TopEdge = y; ng.ng_Height = bh;
	bw = textw(g, GS(MSG_BTN_USE)) + 24;
	ng.ng_LeftEdge = g->win_w - g->bor_r - pad - bw; ng.ng_Width = bw;
	prev = g->g_use = mk(prev, &ng, BUTTON_KIND, GS(MSG_BTN_USE), GID_USE, PLACETEXT_IN, GA_Disabled, TRUE, 0, 0);
	ng.ng_LeftEdge = ng.ng_LeftEdge - pad - 26 - textw(g, GS(MSG_AUTO)) - 8;
	ng.ng_Width = 26; ng.ng_Height = g->fh + 3;
	prev = g->g_auto = mk(prev, &ng, CHECKBOX_KIND, GS(MSG_AUTO), GID_AUTO, PLACETEXT_RIGHT, GTCB_Checked, 0, 0, 0);

	/* Units */
	y += bh + pad + g->fh + 2;
	ng.ng_LeftEdge = x0; ng.ng_TopEdge = y; ng.ng_Width = iw - 2 * pad; ng.ng_Height = lvh - 2 * (g->fh + 1);
	prev = g->g_units = mk(prev, &ng, LISTVIEW_KIND, GS(MSG_UNITS), GID_UNITS, PLACETEXT_ABOVE,
	                       GTLV_Labels, (IPTR)&g->unitl, GTLV_ShowSelected, 0);
	y += ng.ng_Height + pad;
	w2 = 26 + 8 + textw(g, GS(MSG_BTN_STARTUP)) + 12;     /* the tick box and its label */
	bw = (iw - 7 * pad - w2) / 5;
	x = x0;
	ng.ng_TopEdge = y; ng.ng_Height = bh; ng.ng_Width = bw;
	for (i = 0; i < 6; i++) {
		ng.ng_LeftEdge = x;
		x += (bid[i] == GID_STARTUP ? w2 : bw) + pad;
		if (bid[i] == GID_STARTUP) {       /* a tick box: shows and sets it */
			struct NewGadget cb = ng;
			cb.ng_LeftEdge += 4;
			cb.ng_Width = 26;
			cb.ng_TopEdge += (bh - (g->fh + 3)) / 2;
			cb.ng_Height = g->fh + 3;
			prev = g->g_startup = mk(prev, &cb, CHECKBOX_KIND, GS(brow[i]), bid[i], PLACETEXT_RIGHT,
			                         GA_Disabled, TRUE, GTCB_Checked, 0);
			continue;
		}
		prev = mk(prev, &ng, BUTTON_KIND, GS(brow[i]), bid[i], PLACETEXT_IN, GA_Disabled, bid[i] != GID_ABOUT, 0, 0);
		if (bid[i] == GID_MOUNT) g->g_mount = prev;
		if (bid[i] == GID_UNMOUNT) g->g_unmount = prev;
		if (bid[i] == GID_INFO) g->g_info = prev;
		if (bid[i] == GID_REMOVE) g->g_remove = prev;
	}

	/* Initiator */
	y += bh + pad;
	lw = textw(g, GS(MSG_INITIATOR)) + 8;
	bw = textw(g, GS(MSG_BTN_SET)) + 24;
	ng.ng_LeftEdge = x0 + lw; ng.ng_TopEdge = y; ng.ng_Width = iw - 2 * pad - lw - pad - bw;
	prev = g->g_ini = mk(prev, &ng, STRING_KIND, GS(MSG_INITIATOR), GID_INITIATOR, PLACETEXT_LEFT,
	                     GTST_String, (IPTR)g->initiator, GTST_MaxChars, ISC_NAME_MAX - 1);
	ng.ng_LeftEdge = g->win_w - g->bor_r - pad - bw; ng.ng_Width = bw;
	prev = mk(prev, &ng, BUTTON_KIND, GS(MSG_BTN_SET), GID_SETINI, PLACETEXT_IN, 0, 0, 0, 0);

	y += bh + pad;
	g->status_y = y + 2;
	g->win_h = g->status_y + g->fh + pad + g->bor_b;
	if (!prev) return FALSE;
	g->win = open_win(g, ISCSIMOUNT_VERTITLE, g->win_w, g->win_h, g->glist);
	return g->win != NULL;
}

int gui_run(void)
{
	struct Gui *g = (struct Gui *)AllocVec(sizeof(*g), MEMF_PUBLIC | MEMF_CLEAR);
	int rc = 0;
	if (!g) return 20;
	init_list(&g->lunl);
	init_list(&g->unitl);
	g->lunsel = g->unitsel = -1;
	isc_strlcpy(g->portstr, "3260", sizeof(g->portstr));
	tool_initiator(g->initiator, sizeof(g->initiator));
	/* Start with the portal of the first configured unit, if any. */
	{
		char err[100];
		if (!tool_units(g->units, TOOL_MAX_UNITS, &g->nunits, err, sizeof(err)) && g->nunits) {
			isc_strlcpy(g->portal, g->units[0].cfg.host, sizeof(g->portal));
			isc_snprintf(g->portstr, sizeof(g->portstr), "%u", g->units[0].cfg.port);
		}
	}
	g->scr = LockPubScreen(NULL);
	if (!g->scr) { FreeVec(g); return 20; }
	g->vi = GetVisualInfoA(g->scr, NULL);
	if (!g->vi) { rc = 20; goto done; }
	g->fh = g->scr->Font->ta_YSize;
	g->baseline = g->scr->RastPort.Font ? g->scr->RastPort.Font->tf_Baseline : g->fh - 2;
	g->cw = g->scr->RastPort.Font ? g->scr->RastPort.Font->tf_XSize : 8;
	if (!g->cw) g->cw = 8;
	g->bor_l = g->scr->WBorLeft;
	g->bor_t = (UWORD)(g->scr->WBorTop + g->fh + 1);
	g->bor_r = g->scr->WBorRight;
	g->bor_b = g->scr->WBorBottom;

	if (!build_main(g)) { rc = 20; goto done; }
	fill_luns(g);
	fill_units(g);
	set_status(g, g->nunits ? GS(MSG_WELCOME_UNITS) : GS(MSG_WELCOME));

	g->tsig = plat_timer_start();
	plat_timer_again(2);
	while (!g->quit) {
		struct IntuiMessage *m;
		if (wait_window(g, g->win)) {
			check_links(g);
			plat_timer_again(2);
		}
		while ((m = GT_GetIMsg(g->win->UserPort)) != NULL) {
			ULONG cls = m->Class;
			UWORD code = m->Code;
			struct Gadget *gad = (struct Gadget *)m->IAddress;
			GT_ReplyIMsg(m);
			handle(g, cls, code, gad);
			if (g->quit) break;
		}
	}
done:
	plat_timer_stop();
	if (g->win) CloseWindow(g->win);
	if (g->glist) FreeGadgets(g->glist);
	if (g->vi) FreeVisualInfo(g->vi);
	UnlockPubScreen(NULL, g->scr);
	FreeVec(g);
	return rc;
}
