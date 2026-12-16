/*
 * galla-xplorer - file explorer for GallaOS.
 *
 * Browse, view, copy, move, rename and delete files on the GALLA (boot) and
 * ROMS partitions of the RG Rotate. Same look as mustard-ui: a fixed 240x240
 * canvas, integer-scaled, built-in 5x7 pixel font (mustard-pixel.h), the
 * ROMS:/galla/colorscheme theme, and the pad mapping from ROMS:/galla/inputmap.
 *
 * Started from Applications by ROMS:/galla/apps/Galla Xplorer.sh.
 * Build with -DXP_HEADLESS for the PC test harness (tests/run.sh): no SDL, no
 * evdev, frames are written as PPM files.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifndef XP_HEADLESS
#include <SDL.h>
#include <linux/fb.h>
#include <linux/input.h>
#endif
#include "mustard-pixel.h"
#include "miniz.h"

#define LW 240
#define LH 240
#define MARGIN 8
#define FOOT_Y (LH - MARGIN - 11)
#define LIST_TOP 36
#define ROW_H 12
#define LIST_VIS 14
#define MAXE 4096
#define MAXCLIP 256

typedef struct { unsigned char r, g, b; } Col;
typedef uint32_t u32;

static char roms_root[PATH_MAX] = "/mnt/ROMS", galla_root[PATH_MAX] = "/mnt/GALLA";
#define GALLA_DIR_REL "/galla"

/* ------------------------------------------------------------ theme */
static const struct { const char *name; int hue; float sat; } THEMES[] = {
	{ "Crimson", 0, 1.f },   { "Orange", 28, 1.f }, { "Gold", 48, 1.f },
	{ "Green", 135, .85f },  { "Teal", 182, .9f },  { "Blue", 223, .9f },
	{ "Purple", 275, .85f }, { "Pink", 330, .85f }, { "Mono", 0, 0.f },
};
#define NTHEME ((int)(sizeof(THEMES) / sizeof(*THEMES)))
static int theme;
static Col K_BLACK, K_SHADE, K_WHITE, K_DIM, K_MUTE, K_RED, K_REDL, K_REDM, K_REDD, K_PANEL;

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static Col tint(Col c)                       /* identical to mustard-ui's: turn the hue, keep the brightness */
{
	if (!theme) return c;
	float r = c.r, g = c.g, b = c.b;
	float hi = fmaxf(r, fmaxf(g, b)), lo = fminf(r, fminf(g, b)), d = hi - lo;
	float h = d <= 0 ? 0 : hi == r ? 60 * (g - b) / d : hi == g ? 120 + 60 * (b - r) / d : 240 + 60 * (r - g) / d;
	float want = .299f * r + .587f * g + .114f * b, v[3];
	h = fmodf(h + THEMES[theme].hue + 720, 360);
	d *= THEMES[theme].sat;
	for (int i = 0; i < 3; i++) {
		float k = fmodf((i == 0 ? 5 : i == 1 ? 3 : 1) + h / 60, 6);
		v[i] = hi - d * clampf(fminf(k, 4 - k), 0, 1);
	}
	float got = .299f * v[0] + .587f * v[1] + .114f * v[2];
	for (int i = 0; i < 3; i++) {
		if (got > want) v[i] *= want / got;
		else if (got < 255) v[i] += (255 - v[i]) * (want - got) / (255 - got);
	}
	return (Col){ (unsigned char)(v[0] + .5f), (unsigned char)(v[1] + .5f), (unsigned char)(v[2] + .5f) };
}

static void apply_palette(void)
{
	K_BLACK = tint((Col){ 8, 0, 3 });       K_SHADE = tint((Col){ 24, 0, 6 });
	K_WHITE = tint((Col){ 255, 244, 244 }); K_DIM = tint((Col){ 216, 168, 172 });
	K_MUTE = tint((Col){ 150, 84, 92 });    K_RED = tint((Col){ 232, 40, 52 });
	K_REDL = tint((Col){ 255, 112, 120 });  K_REDM = tint((Col){ 150, 18, 32 });
	K_REDD = tint((Col){ 74, 8, 18 });      K_PANEL = tint((Col){ 44, 6, 14 });
}

static int read_file(const char *p, char *b, size_t n)
{
	FILE *f = fopen(p, "r");
	size_t r;
	if (!f) return -1;
	r = fread(b, 1, n - 1, f);
	b[r] = 0;
	fclose(f);
	return 0;
}

static void theme_load(void)
{
	char p[PATH_MAX], v[32];
	theme = 0;
	snprintf(p, sizeof(p), "%s" GALLA_DIR_REL "/colorscheme", roms_root);
	if (!read_file(p, v, sizeof(v))) {
		v[strcspn(v, "\r\n")] = 0;
		for (int i = 0; i < NTHEME; i++) if (!strcasecmp(v, THEMES[i].name)) theme = i;
	}
	apply_palette();
}

/* ------------------------------------------------------------ canvas */
static u32 cv[LW * LH], bgbuf[LW * LH];
static inline u32 pk(Col c) { return (u32)c.r << 16 | (u32)c.g << 8 | c.b; }

static void rect_a(int x, int y, int w, int h, Col c, int a)
{
	int x1 = clampi(x + w, 0, LW), y1 = clampi(y + h, 0, LH);
	x = clampi(x, 0, LW); y = clampi(y, 0, LH);
	for (int yy = y; yy < y1; yy++)
		for (int xx = x; xx < x1; xx++) {
			u32 *p = &cv[yy * LW + xx];
			if (a >= 255) { *p = pk(c); continue; }
			int r = (*p >> 16 & 255), g = (*p >> 8 & 255), b = (*p & 255);
			r += (c.r - r) * a / 255; g += (c.g - g) * a / 255; b += (c.b - b) * a / 255;
			*p = (u32)r << 16 | (u32)g << 8 | (u32)b;
		}
}
static void rect(int x, int y, int w, int h, Col c) { rect_a(x, y, w, h, c, 255); }

static void pbox(int x, int y, int w, int h, Col fill, Col border)
{
	rect(x + 1, y, w - 2, h, border); rect(x, y + 1, w, h - 2, border); rect(x + 1, y + 1, w - 2, h - 2, fill);
}
static void pshadow(int x, int y, int w, int h, int a) { rect_a(x + 2, y + 2, w, h, K_BLACK, a); }

static void bake_bg(void)                    /* same dithered diagonal gradient as the launcher */
{
	static const Col ramp[6] = { { 6, 0, 2 }, { 24, 2, 7 }, { 46, 4, 12 }, { 76, 8, 18 }, { 112, 12, 26 }, { 150, 18, 34 } };
	static const int bayer[4][4] = { { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 } };
	for (int y = 0; y < LH; y++)
		for (int x = 0; x < LW; x++) {
			float f = 1.f - (x * 0.85f + y) / (LW * 0.85f + LH) * 1.55f;
			float v = clampf(f, 0.f, 1.f) * 5.f;
			int lv = (int)v;
			if (lv < 5 && (v - lv) * 16.f > bayer[y & 3][x & 3] + 0.5f) lv++;
			bgbuf[y * LW + x] = pk(tint(ramp[lv]));
		}
}

/* ------------------------------------------------------------ text */
enum { T_L = 0, T_C = 1, T_R = 2, T_BOLD = 4, T_FLAT = 8 };

static int utf8_next(const char **pp)
{
	const unsigned char *p = (const unsigned char *)*pp;
	int c = *p, n, cp;
	if (c < 0x80) { *pp += 1; return c; }
	if ((c & 0xE0) == 0xC0) { n = 1; cp = c & 0x1F; }
	else if ((c & 0xF0) == 0xE0) { n = 2; cp = c & 0x0F; }
	else if ((c & 0xF8) == 0xF0) { n = 3; cp = c & 0x07; }
	else { *pp += 1; return '?'; }
	for (int i = 1; i <= n; i++) {
		if ((p[i] & 0xC0) != 0x80) { *pp += i; return '?'; }
		cp = (cp << 6) | (p[i] & 0x3F);
	}
	*pp += n + 1;
	return cp;
}

static int glyph_of(int cp)
{
	static const char fold[] = "AAAAAAACEEEEIIII" "DNOOOOOxOUUUUYTs" "aaaaaaaceeeeiiii" "dnooooo/ouuuuyty";
	if (cp >= 0xC0 && cp <= 0xFF) cp = fold[cp - 0xC0];
	if (cp >= 32 && cp < 127) return cp - 32;
	if (cp == 0x2605) return GLYPH_STAR;
	return '?' - 32;
}

static int text_len(const char *s) { int n = 0; while (*s) { utf8_next(&s); n++; } return n; }
static int text_w(const char *s, int sc, int fl)
{
	int n = text_len(s);
	return n ? n * (PXF_ADV + ((fl & T_BOLD) ? 1 : 0)) * sc - sc : 0;
}

static void draw_glyph(int g, int x, int y, int sc, Col c, int a)
{
	for (int yy = 0; yy < PXF_H; yy++)
		for (int xx = 0; xx < PXF_W; xx++)
			if (px_font[g][yy] & (0x10 >> xx)) rect_a(x + xx * sc, y + yy * sc, sc, sc, c, a);
}

static void run(const char *s, int sc, Col c, int x, int y, int bold, int a)
{
	while (*s) {
		int g = glyph_of(utf8_next(&s));
		draw_glyph(g, x, y, sc, c, a);
		if (bold && !PXF_NOSMEAR(g)) draw_glyph(g, x + sc, y, sc, c, a);
		x += (PXF_ADV + (bold ? 1 : 0)) * sc;
	}
}

static void text(const char *s, int sc, Col c, int x, int y, int fl, int a)
{
	if (!s || !*s) return;
	int w = text_w(s, sc, fl);
	if (fl & T_R) x -= w; else if (fl & T_C) x -= w / 2;
	if (!(fl & T_FLAT)) run(s, sc, K_SHADE, x + sc, y + sc, fl & T_BOLD, a * 7 / 10);
	run(s, sc, c, x, y, fl & T_BOLD, a);
}

static void fit_text(const char *s, int maxw, char *out, size_t n)       /* cut with "..." to maxw pixels */
{
	snprintf(out, n, "%s", s);
	if (text_w(out, 1, 0) <= maxw) return;
	int keep = (maxw + 1) / PXF_ADV - 3;
	const char *p = s;
	if (keep < 1) keep = 1;
	for (int i = 0; i < keep && *p; i++) utf8_next(&p);
	snprintf(out, n, "%.*s...", (int)(p - s), s);
}

static void fit_tail(const char *s, int maxw, char *out, size_t n)       /* keep the END of a path */
{
	int len = (int)strlen(s), keep = (maxw + 1) / PXF_ADV;
	if (len <= keep) { snprintf(out, n, "%s", s); return; }
	snprintf(out, n, "...%s", s + len - (keep - 3));
}

/* ------------------------------------------------------------ widgets */
typedef struct { const char *glyph, *label; } Hint;

static void button_cap(int x, int y, const char *g)
{
	rect(x + 1, y, 9, 11, K_WHITE); rect(x, y + 1, 11, 9, K_WHITE); rect(x + 1, y + 9, 9, 2, K_DIM);
	text(g, 1, K_REDM, x + 3, y + 2, T_FLAT, 255);
}
static int hints_w(const Hint *h, int n)
{
	int w = 0;
	for (int i = 0; i < n; i++) w += 11 + 4 + text_w(h[i].label, 1, 0) + (i ? 10 : 0);
	return w;
}
static void draw_hints(const Hint *h, int n, int x, int y)
{
	for (int i = 0; i < n; i++) {
		button_cap(x, y, h[i].glyph); x += 15;
		text(h[i].label, 1, K_WHITE, x, y + 2, T_L, 255);
		x += text_w(h[i].label, 1, 0) + 10;
	}
}
static void draw_footer(const Hint *h, int n)
{
	rect_a(0, FOOT_Y - 6, LW, LH - FOOT_Y + 6, K_BLACK, 90);
	rect(0, FOOT_Y - 6, LW, 1, K_REDM);
	draw_hints(h, n, MARGIN, FOOT_Y);
}

static uint32_t now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint32_t)(ts.tv_sec * 1000u + ts.tv_nsec / 1000000u);
}

static int batt_pct = -1, batt_chg;
static uint32_t batt_next;
static void update_battery(uint32_t now)
{
	DIR *d; struct dirent *e;
	if (now < batt_next) return;
	batt_next = now + 5000; batt_pct = -1; batt_chg = 0;
	if (!(d = opendir("/sys/class/power_supply"))) return;
	while ((e = readdir(d))) {
		char p[PATH_MAX], v[64];
		if (e->d_name[0] == '.') continue;
		snprintf(p, sizeof(p), "/sys/class/power_supply/%s/type", e->d_name);
		if (read_file(p, v, sizeof(v)) || strncmp(v, "Battery", 7)) continue;
		snprintf(p, sizeof(p), "/sys/class/power_supply/%s/capacity", e->d_name);
		if (!read_file(p, v, sizeof(v))) batt_pct = atoi(v);
		snprintf(p, sizeof(p), "/sys/class/power_supply/%s/status", e->d_name);
		if (!read_file(p, v, sizeof(v))) batt_chg = !strncmp(v, "Charging", 8);
		break;
	}
	closedir(d);
}
static void draw_battery(int xr, int y)
{
	int bw = 15, bh = 7, bx = xr - bw - 1;
	if (batt_pct < 0) return;
	Col fill = batt_pct <= 15 && !batt_chg ? K_REDL : K_WHITE;
	rect(bx, y, bw, 1, K_WHITE); rect(bx, y + bh - 1, bw, 1, K_WHITE);
	rect(bx, y, 1, bh, K_WHITE); rect(bx + bw - 1, y, 1, bh, K_WHITE); rect(bx + bw, y + 2, 1, 3, K_WHITE);
	rect(bx + 2, y + 2, clampi((bw - 4) * batt_pct / 100, 1, bw - 4), bh - 4, fill);
	if (batt_chg) { rect(bx + 6, y + 1, 1, 2, K_RED); rect(bx + 5, y + 3, 3, 1, K_RED); rect(bx + 7, y + 4, 1, 2, K_RED); }
}

static void draw_header(const char *title)
{
	char tm[32];
	time_t t = time(NULL);
	struct tm lt;
	localtime_r(&t, &lt);
	strftime(tm, sizeof(tm), "%H:%M", &lt);
	text(tm, 1, K_WHITE, MARGIN, 6, T_L, 255);
	text(title, 1, K_WHITE, LW / 2, 6, T_C, 255);
	draw_battery(LW - MARGIN, 6);
	rect(0, 19, LW, 1, K_REDM); rect(0, 20, LW, 1, K_BLACK);
}

static void dialog_box(int dw, int dh, int *x, int *y)
{
	*x = (LW - dw) / 2; *y = (LH - dh) / 2 - 6;
	rect_a(0, 0, LW, LH, K_BLACK, 170);
	pshadow(*x, *y, dw, dh, 160);
	pbox(*x, *y, dw, dh, K_REDD, K_WHITE);
	rect(*x + 3, *y + 3, dw - 6, 1, K_REDM);
}

/* small pixel icons: kind 0 folder, 1 file, 2 text file */
static void draw_icon(int kind, int x, int y, Col m, Col d)
{
	if (kind == 0) {
		rect(x, y + 1, 4, 1, m); rect(x, y + 2, 10, 6, m); rect(x, y + 3, 10, 1, d);
	} else {
		rect(x + 1, y, 7, 9, m); rect(x + 6, y, 2, 2, d);
		if (kind == 2) { rect(x + 2, y + 3, 5, 1, d); rect(x + 2, y + 5, 5, 1, d); rect(x + 2, y + 7, 3, 1, d); }
	}
}

/* ------------------------------------------------------------ state */
typedef struct { char name[256]; off_t size; time_t mt; unsigned char dir, mark; } Ent;
enum { M_BROWSE, M_MENU, M_CONFIRM, M_INFO, M_KEYB, M_VIEW, M_NOTICE, M_ZIP };
enum { A_NONE, A_LEFT, A_RIGHT, A_UP, A_DOWN, A_OK, A_BACK, A_X, A_Y, A_L, A_R, A_START };
enum { MI_COPY, MI_CUT, MI_PASTE, MI_DELETE, MI_RENAME, MI_NEWDIR, MI_INFO, MI_ALL, MI_HIDDEN, MI_SORT, MI_UNZIP, MI_ZSEL, MI_ZALL };
enum { C_DELETE, C_UNLOCK };
enum { KB_RENAME, KB_NEWDIR };

static Ent *ent;
static int nent, sel, top, mode = M_BROWSE, quit, dirty = 1;
static char cwd[PATH_MAX];                        /* "" = the drive list */
static int dsel;                                   /* highlighted drive */
static int opt_hidden, opt_sort;                   /* sort: 0 name, 1 size, 2 date */
static const char *const SORT_NAME[] = { "Name", "Size", "Date" };
static char *clip[MAXCLIP];
static int nclip, clip_cut;
static char toast[64];
static uint32_t toast_until;
static int gal_rw;                                 /* GALLA remounted writable by us */

static int menu_ids[12], nmenu, msel;
static int cf_what, cf_pending;
static char cf_t[32], cf_1[64], cf_2[64];
static char nt[4][64];                             /* notice lines */
static char info[9][72];
static int ninfo;
static char kb_buf[256], kb_title[32];
static int kb_len, kb_x, kb_y, kb_shift, kb_mode;
static char *vbuf; static int *voff, *vlen, nvl, vtop; static long vsize; static char vname[256];

#define VCOLS 36
#define VROWS 17

static void set_toast(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
#include <stdarg.h>
static void set_toast(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt); vsnprintf(toast, sizeof(toast), fmt, ap); va_end(ap);
	toast_until = now_ms() + 2200; dirty = 1;
}
static void notice(const char *a, const char *b, const char *c, const char *d)
{
	snprintf(nt[0], 64, "%s", a); snprintf(nt[1], 64, "%s", b); snprintf(nt[2], 64, "%s", c); snprintf(nt[3], 64, "%s", d);
	mode = M_NOTICE; dirty = 1;
}
static void notice_err(const char *what)
{
	char e[64];
	snprintf(e, sizeof(e), "%.60s", strerror(errno));
	notice(what, "", e, "");
}

static void fmt_size(double v, char *out, size_t n)
{
	static const char *u[] = { "B", "K", "M", "G", "T" };
	int i = 0;
	while (v >= 1024 && i < 4) { v /= 1024; i++; }
	if (i == 0) snprintf(out, n, "%d B", (int)v);
	else snprintf(out, n, v < 10 ? "%.1f%s" : "%.0f%s", v, u[i]);
}

static void path_join(char *out, size_t n, const char *dir, const char *name)
{
	snprintf(out, n, "%s%s%s", dir, (dir[0] && dir[strlen(dir) - 1] == '/') ? "" : "/", name);
}

static int in_galla(const char *p)
{
	size_t l = strlen(galla_root);
	return !strncmp(p, galla_root, l) && (p[l] == 0 || p[l] == '/');
}
static const char *root_of(int d) { return d == 0 ? roms_root : galla_root; }
static const char *drive_label(int d) { return d == 0 ? "ROMS" : "GALLA"; }
static int drive_of(const char *p) { return in_galla(p) ? 1 : 0; }

/* ---- settings: ROMS:/galla/xplorer.cfg */
static void cfg_path(char *p, size_t n) { snprintf(p, n, "%s" GALLA_DIR_REL "/xplorer.cfg", roms_root); }
static void cfg_load(void) __attribute__((unused));
static void cfg_load(void)
{
	char p[PATH_MAX], b[64];
	cfg_path(p, sizeof(p));
	if (read_file(p, b, sizeof(b))) return;
	char *h = strstr(b, "hidden="), *s = strstr(b, "sort=");
	if (h) opt_hidden = h[7] == '1';
	if (s) opt_sort = clampi(s[5] - '0', 0, 2);
}
static void cfg_save(void)
{
	char p[PATH_MAX];
	cfg_path(p, sizeof(p));
	FILE *f = fopen(p, "w");
	if (f) { fprintf(f, "hidden=%d\nsort=%d\n", opt_hidden, opt_sort); fclose(f); }
}

/* ---- GALLA is mounted read-only; remount while the user is editing it */
static int run_mount(const char *mo)
{
	pid_t p;
	int st;
	if (getenv("XPLORER_NOREMOUNT")) return 0;
	sync();
	if ((p = fork()) == 0) {
		execlp("mount", "mount", "-o", mo, galla_root, (char *)NULL);
		_exit(127);
	}
	if (p < 0) return -1;
	waitpid(p, &st, 0);
	return WIFEXITED(st) && WEXITSTATUS(st) == 0 ? 0 : -1;
}
static void galla_lock(void) { if (gal_rw) { run_mount("remount,ro"); gal_rw = 0; } }

/* ------------------------------------------------------------ directory */
static int cmp_ent(const void *a, const void *b)
{
	const Ent *x = a, *y = b;
	if (x->dir != y->dir) return y->dir - x->dir;
	if (opt_sort == 1 && x->size != y->size) return x->size < y->size ? 1 : -1;
	if (opt_sort == 2 && x->mt != y->mt) return x->mt < y->mt ? 1 : -1;
	return strcasecmp(x->name, y->name);
}

static void load_dir(const char *keep)
{
	DIR *d = opendir(cwd);
	struct dirent *e;
	nent = 0;
	if (!ent) ent = calloc(MAXE, sizeof(Ent));
	while (d && (e = readdir(d)) && nent < MAXE) {
		struct stat st;
		char p[PATH_MAX];
		if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
		if (!opt_hidden && e->d_name[0] == '.') continue;
		path_join(p, sizeof(p), cwd, e->d_name);
		if (stat(p, &st) && lstat(p, &st)) continue;
		Ent *n = &ent[nent++];
		memset(n, 0, sizeof(*n));
		snprintf(n->name, sizeof(n->name), "%s", e->d_name);
		n->dir = S_ISDIR(st.st_mode); n->size = st.st_size; n->mt = st.st_mtime;
	}
	if (d) closedir(d);
	qsort(ent, nent, sizeof(Ent), cmp_ent);
	sel = 0; top = 0;
	if (keep)
		for (int i = 0; i < nent; i++) if (!strcmp(ent[i].name, keep)) { sel = i; break; }
	dirty = 1;
}

static void enter_dir(const char *p) { snprintf(cwd, sizeof(cwd), "%s", p); load_dir(NULL); }

static void go_up(void)
{
	char keep[256] = "", *s;
	if (!cwd[0]) { quit = 1; return; }
	if (!strcmp(cwd, roms_root) || !strcmp(cwd, galla_root)) {
		dsel = drive_of(cwd);
		cwd[0] = 0; nent = 0; sel = 0;
		galla_lock();
		dirty = 1;
		return;
	}
	s = strrchr(cwd, '/');
	if (!s) { cwd[0] = 0; return; }
	snprintf(keep, sizeof(keep), "%s", s + 1);
	if (s == cwd) s[1] = 0; else *s = 0;
	load_dir(keep);
}

static int is_text_file(const char *p, off_t size)
{
	unsigned char b[2048];
	int fd = open(p, O_RDONLY), n;
	if (fd < 0) return 0;
	n = (int)read(fd, b, sizeof(b));
	close(fd);
	if (n < 0) return 0;
	for (int i = 0; i < n; i++) if (!b[i]) return 0;
	(void)size;
	return 1;
}

static int file_kind(const Ent *e)
{
	static const char *const tx[] = { ".txt", ".cfg", ".conf", ".ini", ".log", ".sh", ".json", ".md", ".xml", ".csv", ".lst", ".m3u", ".cue", ".list" };
	const char *dot = strrchr(e->name, '.');
	if (e->dir) return 0;
	if (dot) for (size_t i = 0; i < sizeof(tx) / sizeof(*tx); i++) if (!strcasecmp(dot, tx[i])) return 2;
	return 1;
}

/* ------------------------------------------------------------ busy overlay + file operations */
static const char *busy_title = "";
static char busy_name[256];
static double bytes_done, bytes_total;
static int busy_i, busy_n, cancelled;
static uint32_t busy_last;
static void render(uint32_t now);
static void present(void);
static int poll_input(uint32_t now);

static void draw_busy(void)
{
	int x, y, dw = 196, dh = 80;
	char l[64], pct[16];
	float f = bytes_total > 0 ? (float)(bytes_done / bytes_total) : busy_n ? (float)busy_i / busy_n : 0;
	f = clampf(f, 0, 1);
	render(now_ms());
	dialog_box(dw, dh, &x, &y);
	text(busy_title, 1, K_WHITE, LW / 2, y + 12, T_C | T_BOLD, 255);
	fit_text(busy_name, dw - 20, l, sizeof(l));
	text(l, 1, K_DIM, LW / 2, y + 28, T_C, 255);
	pbox(x + 12, y + 42, dw - 24, 9, K_BLACK, K_REDM);
	rect(x + 14, y + 44, (int)((dw - 28) * f), 5, K_RED);
	snprintf(pct, sizeof(pct), "%d%%  (B cancel)", (int)(f * 100));
	text(pct, 1, K_MUTE, LW / 2, y + 60, T_C, 255);
}

static int busy_tick(int force)                    /* redraw about every 100 ms; 1 = cancelled */
{
	uint32_t now = now_ms();
	if (!force && now - busy_last < 100) return cancelled;
	busy_last = now;
	if (poll_input(now) == A_BACK) cancelled = 1;
	draw_busy();
	present();
	return cancelled;
}

static int cp_file(const char *s, const char *d)
{
	static char buf[256 * 1024];
	int in = open(s, O_RDONLY), out, rc = 0, e;
	ssize_t r;
	if (in < 0) return -1;
	out = open(d, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (out < 0) { e = errno; close(in); errno = e; return -1; }
	while ((r = read(in, buf, sizeof(buf))) > 0) {
		for (ssize_t o = 0; o < r;) {
			ssize_t w = write(out, buf + o, (size_t)(r - o));
			if (w < 0) { rc = -1; goto done; }
			o += w;
		}
		bytes_done += (double)r;
		if (busy_tick(0)) { errno = ECANCELED; rc = -1; goto done; }
	}
	if (r < 0) rc = -1;
done:
	e = errno;
	if (close(out) < 0 && !rc) { rc = -1; e = errno; }
	close(in);
	if (rc) unlink(d);
	errno = e;
	return rc;
}

static int cp_tree(const char *s, const char *d)
{
	struct stat st;
	if (lstat(s, &st)) return -1;
	if (S_ISDIR(st.st_mode)) {
		DIR *dir;
		struct dirent *e;
		int rc = 0;
		if (mkdir(d, 0755) && errno != EEXIST) return -1;
		if (!(dir = opendir(s))) return -1;
		while (!rc && (e = readdir(dir))) {
			char a[PATH_MAX], b[PATH_MAX];
			if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
			path_join(a, sizeof(a), s, e->d_name); path_join(b, sizeof(b), d, e->d_name);
			rc = cp_tree(a, b);
		}
		closedir(dir);
		return rc;
	}
	if (!S_ISREG(st.st_mode)) return 0;            /* FAT has no links or devices: nothing to copy */
	snprintf(busy_name, sizeof(busy_name), "%s", strrchr(s, '/') ? strrchr(s, '/') + 1 : s);
	return cp_file(s, d);
}

static int rm_tree(const char *p)
{
	struct stat st;
	if (lstat(p, &st)) return -1;
	if (S_ISDIR(st.st_mode)) {
		DIR *dir = opendir(p);
		struct dirent *e;
		int rc = 0;
		if (!dir) return -1;
		while (!rc && (e = readdir(dir))) {
			char c[PATH_MAX];
			if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
			path_join(c, sizeof(c), p, e->d_name);
			rc = rm_tree(c);
		}
		closedir(dir);
		if (rc) return rc;
		return rmdir(p);
	}
	snprintf(busy_name, sizeof(busy_name), "%s", strrchr(p, '/') ? strrchr(p, '/') + 1 : p);
	if (busy_tick(0)) { errno = ECANCELED; return -1; }
	return unlink(p);
}

static void tree_size(const char *p, double *bytes, long *count)
{
	struct stat st;
	if (*count > 50000 || lstat(p, &st)) return;
	if (S_ISDIR(st.st_mode)) {
		DIR *d = opendir(p);
		struct dirent *e;
		if (!d) return;
		while ((e = readdir(d))) {
			char c[PATH_MAX];
			if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
			path_join(c, sizeof(c), p, e->d_name);
			tree_size(c, bytes, count);
		}
		closedir(d);
	} else { *bytes += (double)st.st_size; (*count)++; }
}

static void unique_dest(const char *dir, const char *name, int isdir, char *out, size_t n)
{
	struct stat st;
	char base[256], ext[64] = "";
	const char *dot = isdir ? NULL : strrchr(name, '.');
	path_join(out, n, dir, name);
	if (lstat(out, &st)) return;
	if (dot && dot != name) { snprintf(base, sizeof(base), "%.*s", (int)(dot - name), name); snprintf(ext, sizeof(ext), "%s", dot); }
	else snprintf(base, sizeof(base), "%s", name);
	for (int k = 1; k < 1000; k++) {
		char nm[320];
		if (k == 1) snprintf(nm, sizeof(nm), "%s (copy)%s", base, ext);
		else snprintf(nm, sizeof(nm), "%s (copy %d)%s", base, k, ext);
		path_join(out, n, dir, nm);
		if (lstat(out, &st)) return;
	}
}

/* paths of the marked entries, or of the highlighted one */
static char **tg; static int ntg;
static void targets_free(void) { for (int i = 0; i < ntg; i++) free(tg[i]); free(tg); tg = NULL; ntg = 0; }
static void targets_get(void)
{
	char p[PATH_MAX];
	int any = 0;
	targets_free();
	tg = calloc((size_t)nent + 1, sizeof(char *));
	for (int i = 0; i < nent; i++) if (ent[i].mark) any = 1;
	for (int i = 0; i < nent; i++) {
		if (any ? !ent[i].mark : i != sel) continue;
		path_join(p, sizeof(p), cwd, ent[i].name);
		tg[ntg++] = strdup(p);
	}
}

static void clip_clear(void) { for (int i = 0; i < nclip; i++) free(clip[i]); nclip = 0; }

static int is_inside(const char *dir, const char *src)       /* is dir the same as, or below, src? */
{
	size_t l = strlen(src);
	return !strncmp(dir, src, l) && (dir[l] == 0 || dir[l] == '/');
}

static void do_paste(void)
{
	int done = 0, fail = 0;
	char lastname[256] = "";
	busy_title = clip_cut ? "Moving" : "Copying";
	bytes_done = 0; bytes_total = 0; cancelled = 0; busy_n = nclip;
	if (!clip_cut) for (int i = 0; i < nclip; i++) { long c = 0; tree_size(clip[i], &bytes_total, &c); }
	for (int i = 0; i < nclip && !cancelled; i++) {
		struct stat st;
		char dst[PATH_MAX], *nm = strrchr(clip[i], '/');
		nm = nm ? nm + 1 : clip[i];
		busy_i = i; snprintf(busy_name, sizeof(busy_name), "%s", nm);
		if (lstat(clip[i], &st)) { fail++; continue; }
		if (S_ISDIR(st.st_mode) && is_inside(cwd, clip[i])) {
			notice("Cannot paste", "A folder cannot go into", "itself or its own subfolder", "");
			fail++; break;
		}
		{
			char par[PATH_MAX];
			snprintf(par, sizeof(par), "%s", clip[i]);
			*strrchr(par, '/') = 0;
			if (clip_cut && !strcmp(par[0] ? par : "/", cwd)) { done++; continue; }   /* already here */
		}
		unique_dest(cwd, nm, S_ISDIR(st.st_mode), dst, sizeof(dst));
		busy_tick(1);
		if (clip_cut) {
			if (rename(clip[i], dst) && (errno != EXDEV || cp_tree(clip[i], dst) || rm_tree(clip[i]))) { fail++; break; }
		} else if (cp_tree(clip[i], dst)) { fail++; break; }
		snprintf(lastname, sizeof(lastname), "%s", strrchr(dst, '/') + 1);
		done++;
	}
	sync();
	if (clip_cut && !fail && !cancelled) clip_clear();
	load_dir(lastname[0] ? lastname : NULL);
	if (cancelled) set_toast("Cancelled after %d item%s", done, done == 1 ? "" : "s");
	else if (fail) { if (mode != M_NOTICE) notice_err(clip_cut ? "Move failed" : "Copy failed"); }
	else set_toast("%s %d item%s", clip_cut ? "Moved" : "Pasted", done, done == 1 ? "" : "s");
}

static void do_delete(void)
{
	int done = 0, fail = 0;
	targets_get();
	busy_title = "Deleting"; bytes_total = 0; bytes_done = 0; cancelled = 0; busy_n = ntg;
	for (int i = 0; i < ntg && !cancelled; i++) {
		busy_i = i;
		if (rm_tree(tg[i])) { fail = 1; break; }
		done++;
	}
	sync();
	load_dir(NULL);
	if (cancelled) set_toast("Cancelled after %d item%s", done, done == 1 ? "" : "s");
	else if (fail) notice_err("Delete failed");
	else set_toast("Deleted %d item%s", done, done == 1 ? "" : "s");
	targets_free();
}

/* does this operation write to the GALLA boot partition while it is still read-only? */
static int needs_unlock(int id)
{
	int w = 0;
	if (gal_rw) return 0;
	if (id == MI_PASTE) w = in_galla(cwd) || (clip_cut && nclip && in_galla(clip[0]));
	else if (id == MI_DELETE || id == MI_RENAME || id == MI_NEWDIR || id == MI_UNZIP) w = in_galla(cwd);
	return w;
}

static void ask_confirm(int what, const char *t, const char *a, const char *b)
{
	cf_what = what;
	snprintf(cf_t, sizeof(cf_t), "%s", t); snprintf(cf_1, sizeof(cf_1), "%s", a); snprintf(cf_2, sizeof(cf_2), "%s", b);
	mode = M_CONFIRM; dirty = 1;
}

static void kb_open(int kmode, const char *title, const char *init)
{
	kb_mode = kmode; snprintf(kb_title, sizeof(kb_title), "%s", title);
	snprintf(kb_buf, sizeof(kb_buf), "%s", init); kb_len = (int)strlen(kb_buf);
	kb_x = kb_y = 0; kb_shift = 0; mode = M_KEYB; dirty = 1;
}

/* lays out buf (malloc'ed, at least n + 1 bytes; taken over) in the text viewer; total = size of the whole file */
static void view_set(char *buf, long n, long total, const char *name)
{
	free(vbuf); free(voff); free(vlen);
	vbuf = buf; voff = vlen = NULL; nvl = 0; vtop = 0; vsize = total;
	vbuf[n] = 0;
	{
		int cap = 1024, col = 0, start = 0;
		voff = malloc(sizeof(int) * (size_t)cap); vlen = malloc(sizeof(int) * (size_t)cap);
		for (long i = 0; i <= n; i++) {
			int eol = i == n || vbuf[i] == '\n', wrap = !eol && ++col >= VCOLS;
			if (!eol && !wrap) { if (vbuf[i] == '\t') vbuf[i] = ' '; continue; }
			if (nvl >= cap) { cap *= 2; voff = realloc(voff, sizeof(int) * (size_t)cap); vlen = realloc(vlen, sizeof(int) * (size_t)cap); }
			{
				int end = wrap ? (int)i + 1 : (int)i;
				if (end > start && vbuf[end - 1] == '\r') end--;
				voff[nvl] = start; vlen[nvl++] = end - start;
				start = wrap ? (int)i + 1 : (int)i + 1;
			}
			col = 0;
			if (i == n - 1 && vbuf[i] == '\n') break;       /* no phantom last line */
		}
	}
	snprintf(vname, sizeof(vname), "%s", name);
	mode = M_VIEW; dirty = 1;
}

static void view_open(const char *path, const char *name)
{
	FILE *f = fopen(path, "rb");
	char *b;
	long n, total;
	if (!f) { notice_err("Cannot open file"); return; }
	b = malloc(512 * 1024 + 1);
	n = (long)fread(b, 1, 512 * 1024, f);
	fseek(f, 0, SEEK_END); total = ftell(f);
	fclose(f);
	view_set(b, n, total, name);
}

static void info_open(void)
{
	Ent *e = &ent[sel];
	char p[PATH_MAX], a[32], t[40];
	struct tm lt;
	struct statvfs sv;
	ninfo = 0;
	path_join(p, sizeof(p), cwd, e->name);
	snprintf(info[ninfo++], 72, "Name: %.62s", e->name);
	snprintf(info[ninfo++], 72, "Type: %s", e->dir ? "Folder" : is_text_file(p, e->size) ? "Text file" : "File");
	if (e->dir) {
		double b = 0; long c = 0;
		tree_size(p, &b, &c);
		fmt_size(b, a, sizeof(a));
		snprintf(info[ninfo++], 72, "Contents: %ld file%s, %s%s", c, c == 1 ? "" : "s", a, c > 50000 ? "+" : "");
	} else {
		fmt_size((double)e->size, a, sizeof(a));
		snprintf(info[ninfo++], 72, "Size: %s (%lld bytes)", a, (long long)e->size);
	}
	localtime_r(&e->mt, &lt);
	strftime(t, sizeof(t), "%Y-%m-%d %H:%M", &lt);
	snprintf(info[ninfo++], 72, "Modified: %s", t);
	if (!statvfs(cwd, &sv)) {
		fmt_size((double)sv.f_bavail * (double)sv.f_frsize, a, sizeof(a));
		snprintf(info[ninfo++], 72, "Free here: %s%s", a, (sv.f_flag & ST_RDONLY) ? " (read-only)" : "");
	}
	snprintf(info[ninfo++], 72, "Path:");
	fit_tail(p, 190, info[ninfo++], 72);
	mode = M_INFO; dirty = 1;
}

/* ------------------------------------------------------------ zip viewer (miniz) */
typedef struct { char name[256]; uint64_t size, csize; time_t mt; uint32_t crc; int idx; unsigned char dir, mark; } ZEnt;
#define MAXZE 30000
#define ZVIEW_MAX (512 * 1024)
static mz_zip_archive zip;
static int zopen, in_zip, zsel, ztop, nzent, ztrunc;
static ZEnt *zent;
static char zpath[PATH_MAX], zname[256], zcwd[512];      /* zcwd: folder inside the zip, "" or "a/b/" */
static char zdest[256];                                   /* folder made by the last extraction */
static int zx_fd, zx_err;

static int is_zip_name(const char *n)
{
	size_t l = strlen(n);
	return l > 4 && !strcasecmp(n + l - 4, ".zip");
}

/* entry names: '\' becomes '/', bytes that are not valid UTF-8 become '_'.
 * fat = also replace the characters FAT/exFAT cannot store (used when extracting) */
static void zip_clean(const char *in, char *out, size_t n, int fat)
{
	size_t o = 0;
	while (*in && o + 4 < n) {
		unsigned char c = (unsigned char)*in;
		int len = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
		for (int k = 1; len && k < len; k++) if (((unsigned char)in[k] & 0xC0) != 0x80) len = 0;
		if (!len) { out[o++] = '_'; in++; continue; }
		if (len == 1) {
			if (c == '\\') c = '/';
			else if (c < 0x20 || (fat && strchr(":*?\"<>|", c))) c = '_';
			out[o++] = (char)c; in++;
		} else {
			memcpy(out + o, in, (size_t)len); o += (size_t)len; in += len;
		}
	}
	out[o] = 0;
}

static int zip_path_ok(const char *p)                      /* relative, no "." or ".." parts (zip-slip) */
{
	if (!*p || *p == '/') return 0;
	for (const char *s = p; *s;) {
		const char *e = strchr(s, '/');
		size_t l = e ? (size_t)(e - s) : strlen(s);
		if ((l == 2 && !strncmp(s, "..", 2)) || (l == 1 && *s == '.')) return 0;
		if (!e) break;
		s = e + 1;
	}
	return 1;
}

static int cmp_zent(const void *a, const void *b)
{
	const ZEnt *x = a, *y = b;
	int c;
	if (x->dir != y->dir) return y->dir - x->dir;
	if (opt_sort == 1 && x->size != y->size) return x->size < y->size ? 1 : -1;
	if (opt_sort == 2 && x->mt != y->mt) return x->mt < y->mt ? 1 : -1;
	c = strcasecmp(x->name, y->name);
	return c ? c : strcmp(x->name, y->name);
}

/* list the folder zcwd of the open zip: folders are made up from the entry paths */
static void zip_load(const char *keep)
{
	mz_uint n = mz_zip_reader_get_num_files(&zip), pl = (mz_uint)strlen(zcwd);
	if (!zent) zent = malloc(sizeof(ZEnt) * MAXZE);
	nzent = 0; ztrunc = 0;
	for (mz_uint i = 0; i < n; i++) {
		mz_zip_archive_file_stat st;
		char full[560], *rest, *sl;
		ZEnt *e;
		if (!mz_zip_reader_file_stat(&zip, i, &st)) continue;
		zip_clean(st.m_filename, full, sizeof(full), 0);
		if (!zip_path_ok(full) || strncmp(full, zcwd, pl)) continue;
		rest = full + pl;
		if ((sl = strchr(rest, '/'))) *sl = 0;
		if (!*rest) continue;
		if (nzent >= MAXZE) { ztrunc = 1; break; }
		e = &zent[nzent++];
		memset(e, 0, sizeof(*e));
		snprintf(e->name, sizeof(e->name), "%s", rest);
		if (sl || st.m_is_directory) { e->dir = 1; e->idx = -1; }
		else { e->idx = (int)i; e->size = st.m_uncomp_size; e->csize = st.m_comp_size; e->mt = (time_t)st.m_time; e->crc = st.m_crc32; }
	}
	qsort(zent, (size_t)nzent, sizeof(ZEnt), cmp_zent);
	{                                                     /* a folder appears once per file inside it */
		int w = 0;
		for (int i = 0; i < nzent; i++)
			if (!(w && zent[i].dir && zent[w - 1].dir && !strcmp(zent[i].name, zent[w - 1].name))) zent[w++] = zent[i];
		nzent = w;
	}
	zsel = 0; ztop = 0;
	if (keep)
		for (int i = 0; i < nzent; i++) if (!strcmp(zent[i].name, keep)) { zsel = i; break; }
	dirty = 1;
}

static int zip_openfile(const char *path)
{
	const char *b = strrchr(path, '/');
	mz_zip_zero_struct(&zip);
	if (!mz_zip_reader_init_file(&zip, path, 0)) {
		if (mz_zip_get_last_error(&zip) == MZ_ZIP_FILE_OPEN_FAILED) notice_err("Cannot open zip");
		else notice("Cannot open zip", "", "Not a valid zip archive", "or it is damaged.");
		return 0;
	}
	zopen = 1;
	snprintf(zpath, sizeof(zpath), "%s", path);
	snprintf(zname, sizeof(zname), "%s", b ? b + 1 : path);
	return 1;
}

static void zip_close(void)
{
	if (zopen) mz_zip_reader_end(&zip);
	zopen = 0;
}

static int zip_enter(const char *path)
{
	if (!zip_openfile(path)) return 0;
	zcwd[0] = 0; in_zip = 1; mode = M_ZIP;
	zip_load(NULL);
	return 1;
}

/* first bytes of an entry, collected through the extraction callback */
typedef struct { char *buf; size_t n, cap; int full; } ZBuf;
static size_t zbuf_cb(void *op, mz_uint64 ofs, const void *p, size_t n)
{
	ZBuf *z = op;
	size_t room = z->cap - z->n;
	(void)ofs;
	if (n > room) { memcpy(z->buf + z->n, p, room); z->n += room; z->full = 1; return 0; }   /* enough: stop here */
	memcpy(z->buf + z->n, p, n); z->n += n;
	return n;
}

static void zip_info_open(void)
{
	ZEnt *e = &zent[zsel];
	char p[620], a[32], b[32], t[40];
	struct tm lt;
	ninfo = 0;
	snprintf(info[ninfo++], 72, "Name: %.62s", e->name);
	snprintf(info[ninfo++], 72, "Type: %s", e->dir ? "Folder in zip" : "File in zip");
	if (e->dir) {
		char pre[560];
		unsigned long long bytes = 0;
		long count = 0;
		snprintf(pre, sizeof(pre), "%s%s/", zcwd, e->name);
		for (mz_uint i = 0; i < mz_zip_reader_get_num_files(&zip); i++) {
			mz_zip_archive_file_stat st;
			char full[560];
			if (!mz_zip_reader_file_stat(&zip, i, &st) || st.m_is_directory) continue;
			zip_clean(st.m_filename, full, sizeof(full), 0);
			if (!strncmp(full, pre, strlen(pre))) { bytes += st.m_uncomp_size; count++; }
		}
		fmt_size((double)bytes, a, sizeof(a));
		snprintf(info[ninfo++], 72, "Contents: %ld file%s, %s", count, count == 1 ? "" : "s", a);
	} else {
		fmt_size((double)e->size, a, sizeof(a)); fmt_size((double)e->csize, b, sizeof(b));
		snprintf(info[ninfo++], 72, "Size: %s (%llu bytes)", a, (unsigned long long)e->size);
		snprintf(info[ninfo++], 72, "Packed: %s (%d%%)", b, e->size ? (int)(e->csize * 100 / e->size) : 100);
		if (e->mt) {
			localtime_r(&e->mt, &lt);
			strftime(t, sizeof(t), "%Y-%m-%d %H:%M", &lt);
			snprintf(info[ninfo++], 72, "Modified: %s", t);
		}
		snprintf(info[ninfo++], 72, "CRC32: %08X", (unsigned)e->crc);
	}
	snprintf(info[ninfo++], 72, "Path:");
	snprintf(p, sizeof(p), "%s:/%s%s", zname, zcwd, e->name);
	fit_tail(p, 190, info[ninfo++], 72);
	mode = M_INFO; dirty = 1;
}

static void zip_open_selected(void)
{
	ZEnt *e = &zent[zsel];
	mz_zip_archive_file_stat st;
	ZBuf z = { NULL, 0, ZVIEW_MAX, 0 };
	int ok, nul = 0;
	if (e->dir) {
		if (strlen(zcwd) + strlen(e->name) + 2 >= sizeof(zcwd)) return;
		strcat(zcwd, e->name); strcat(zcwd, "/");
		zip_load(NULL);
		return;
	}
	if (!mz_zip_reader_file_stat(&zip, (mz_uint)e->idx, &st)) { zip_info_open(); return; }
	if (st.m_is_encrypted) { notice("Encrypted entry", "", "Password-protected zips", "are not supported."); return; }
	if (!st.m_is_supported) { notice("Unsupported entry", "", "This compression method", "is not supported."); return; }
	z.buf = malloc(z.cap + 1);
	ok = mz_zip_reader_extract_to_callback(&zip, (mz_uint)e->idx, zbuf_cb, &z, 0);
	if (!ok && !z.full) { free(z.buf); notice("Cannot read entry", "", "The zip is damaged.", ""); return; }
	for (size_t i = 0; i < z.n && i < 2048; i++) if (!z.buf[i]) { nul = 1; break; }
	if (nul) { free(z.buf); zip_info_open(); return; }       /* binary: properties instead */
	view_set(z.buf, (long)z.n, (long)st.m_uncomp_size, e->name);
}

/* archive indices to extract: everything, or the marked / highlighted entries (folders bring their contents) */
static int *zip_targets(int all, int *cnt)
{
	mz_uint total = mz_zip_reader_get_num_files(&zip);
	unsigned char *seen = calloc(total ? total : 1, 1);
	int *out = malloc(sizeof(int) * (total ? total : 1)), n = 0, any = 0, npre = 0;
	char **pre = calloc((size_t)nzent + 1, sizeof(char *));
	for (int k = 0; k < nzent; k++) any |= zent[k].mark;
	if (all) memset(seen, 1, total);
	else for (int k = 0; k < nzent; k++) {
		char q[560];
		if (any ? !zent[k].mark : k != zsel) continue;
		if (!zent[k].dir) { if (zent[k].idx >= 0) seen[zent[k].idx] = 1; continue; }
		snprintf(q, sizeof(q), "%s%s/", zcwd, zent[k].name);
		pre[npre++] = strdup(q);
	}
	if (npre)
		for (mz_uint i = 0; i < total; i++) {
			mz_zip_archive_file_stat st;
			char full[560];
			if (seen[i] || !mz_zip_reader_file_stat(&zip, i, &st)) continue;
			zip_clean(st.m_filename, full, sizeof(full), 0);
			for (int j = 0; j < npre; j++) if (!strncmp(full, pre[j], strlen(pre[j]))) { seen[i] = 1; break; }
		}
	for (mz_uint i = 0; i < total; i++) if (seen[i]) out[n++] = (int)i;
	for (int j = 0; j < npre; j++) free(pre[j]);
	free(pre); free(seen);
	*cnt = n;
	return out;
}

static size_t zx_cb(void *op, mz_uint64 ofs, const void *p, size_t n)
{
	const char *b = p;
	(void)op; (void)ofs;
	for (size_t o = 0; o < n;) {
		ssize_t w = write(zx_fd, b + o, n - o);
		if (w < 0) { zx_err = errno; return 0; }
		o += (size_t)w;
	}
	bytes_done += (double)n;
	if (busy_tick(0)) { zx_err = ECANCELED; return 0; }
	return n;
}

static int mkpath(const char *file, size_t skip)          /* create the folders above file, below the first skip chars */
{
	char t[PATH_MAX + 8];
	snprintf(t, sizeof(t), "%s", file);
	for (char *s = t + skip + 1; *s; s++)
		if (*s == '/') {
			*s = 0;
			if (mkdir(t, 0755) && errno != EEXIST) return -1;
			*s = '/';
		}
	return 0;
}

static int hard_err(int e) { return e == ENOSPC || e == EROFS || e == EIO || e == EDQUOT; }

/* extract the given entries into a new folder named after the zip, next to it (cwd) */
static void zip_extract(const int *idx, int n)
{
	char stem[256], root[PATH_MAX], dst[PATH_MAX + 8], full[560], l[64];
	double total = 0;
	int done = 0, skipped = 0, damaged = 0, aborted = 0;
	struct statvfs sv;
	size_t rl;
	for (int i = 0; i < n; i++) {
		mz_zip_archive_file_stat st;
		if (mz_zip_reader_file_stat(&zip, (mz_uint)idx[i], &st) && !st.m_is_directory && !st.m_is_encrypted && st.m_is_supported) total += (double)st.m_uncomp_size;
	}
	if (!statvfs(cwd, &sv) && total + 1048576.0 > (double)sv.f_bavail * (double)sv.f_frsize) {
		char a[32], b[32];
		fmt_size(total, a, sizeof(a)); fmt_size((double)sv.f_bavail * (double)sv.f_frsize, b, sizeof(b));
		snprintf(l, sizeof(l), "Needs %s, %s free", a, b);
		notice("Not enough space", "", l, "");
		return;
	}
	snprintf(stem, sizeof(stem), "%s", zname);
	if (is_zip_name(stem)) stem[strlen(stem) - 4] = 0;
	if (!stem[0]) snprintf(stem, sizeof(stem), "extracted");
	unique_dest(cwd, stem, 1, root, sizeof(root));
	if (mkdir(root, 0755)) { notice_err("Cannot create folder"); return; }
	rl = strlen(root);
	snprintf(zdest, sizeof(zdest), "%s", strrchr(root, '/') + 1);
	busy_title = "Extracting"; bytes_done = 0; bytes_total = total; cancelled = 0; busy_n = n; busy_i = 0;
	snprintf(busy_name, sizeof(busy_name), "%s", zname);
	busy_tick(1);
	for (int i = 0; i < n && !cancelled && !aborted; i++) {
		mz_zip_archive_file_stat st;
		const char *leaf;
		int ok;
		busy_i = i;
		if (!mz_zip_reader_file_stat(&zip, (mz_uint)idx[i], &st)) { damaged++; continue; }
		zip_clean(st.m_filename, full, sizeof(full), 1);
		if (!zip_path_ok(full) || rl + 1 + strlen(full) + 2 >= PATH_MAX) { skipped++; continue; }
		leaf = strrchr(full, '/');
		snprintf(busy_name, sizeof(busy_name), "%s", leaf && leaf[1] ? leaf + 1 : full);
		snprintf(dst, sizeof(dst), "%s/%s", root, full);
		if (st.m_is_directory) {
			if (dst[strlen(dst) - 1] != '/') strcat(dst, "/");
			if (mkpath(dst, rl) && hard_err(errno)) { zx_err = errno; aborted = 1; }
			continue;
		}
		if (st.m_is_encrypted || !st.m_is_supported) { skipped++; continue; }
		if (mkpath(dst, rl)) { if (hard_err(errno)) { zx_err = errno; aborted = 1; } else skipped++; continue; }
		zx_fd = open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0644);
		if (zx_fd < 0) { zx_err = errno; if (hard_err(zx_err)) aborted = 1; else skipped++; continue; }
		zx_err = 0;
		ok = mz_zip_reader_extract_to_callback(&zip, (mz_uint)idx[i], zx_cb, NULL, 0);
		if (close(zx_fd) < 0 && ok && !zx_err) { zx_err = errno; ok = 0; }
		if (!ok) {
			unlink(dst);
			if (cancelled) break;
			if (hard_err(zx_err)) aborted = 1;
			else if (zx_err) skipped++;                   /* cannot write this name */
			else damaged++;                               /* bad data or CRC mismatch */
			continue;
		}
		done++;
	}
	sync();
	if (!done) rmdir(root);                               /* nothing came out: drop the empty folder */
	if (in_zip) for (int i = 0; i < nzent; i++) zent[i].mark = 0;
	if (cancelled) set_toast("Cancelled after %d file%s", done, done == 1 ? "" : "s");
	else if (aborted) { errno = zx_err; notice_err("Extract failed"); }
	else if (skipped || damaged) {
		snprintf(l, sizeof(l), "%d ok, %d skipped, %d damaged", done, skipped, damaged);
		notice("Extracted with problems", "", l, "");
	} else set_toast("Extracted %d file%s", done, done == 1 ? "" : "s");
}

/* browse menu: Extract here, for the highlighted .zip */
static void zip_unzip_here(void)
{
	char p[PATH_MAX];
	int n, *idx;
	path_join(p, sizeof(p), cwd, ent[sel].name);
	if (!zip_openfile(p)) return;
	zdest[0] = 0;
	idx = zip_targets(1, &n);
	if (n) zip_extract(idx, n); else set_toast("The zip is empty");
	free(idx);
	zip_close();
	load_dir(zdest[0] ? zdest : ent[sel].name);
}

static void zip_menu_build(void)
{
	nmenu = 0;
	if (nzent) menu_ids[nmenu++] = MI_ZSEL;
	menu_ids[nmenu++] = MI_ZALL;
	if (nzent) { menu_ids[nmenu++] = MI_INFO; menu_ids[nmenu++] = MI_ALL; }
	menu_ids[nmenu++] = MI_SORT;
	msel = 0; mode = M_MENU; dirty = 1;
}

static void zip_op(int id)
{
	if ((id == MI_ZSEL || id == MI_ZALL) && !gal_rw && in_galla(cwd)) {
		cf_pending = id;
		ask_confirm(C_UNLOCK, "Boot partition", "GALLA holds the kernel. Wrong", "changes can stop it booting.");
		return;
	}
	switch (id) {
	case MI_ZSEL: case MI_ZALL: {
		int n, *idx = zip_targets(id == MI_ZALL, &n);
		if (n) zip_extract(idx, n); else set_toast("Nothing to extract");
		free(idx);
		break;
	}
	case MI_INFO: if (nzent) zip_info_open(); break;
	case MI_ALL: {
		int any = 0;
		for (int i = 0; i < nzent; i++) any |= zent[i].mark;
		for (int i = 0; i < nzent; i++) zent[i].mark = !any;
		break;
	}
	case MI_SORT: {
		char k[256];
		snprintf(k, sizeof(k), "%s", nzent ? zent[zsel].name : "");
		opt_sort = (opt_sort + 1) % 3; cfg_save();
		zip_load(k);
		break;
	}
	}
	dirty = 1;
}

static void zip_up(void)
{
	if (zcwd[0]) {
		char keep[256], *s;
		zcwd[strlen(zcwd) - 1] = 0;
		s = strrchr(zcwd, '/');
		snprintf(keep, sizeof(keep), "%.255s", s ? s + 1 : zcwd);
		if (s) s[1] = 0; else zcwd[0] = 0;
		zip_load(keep);
		return;
	}
	zip_close();
	in_zip = 0; mode = M_BROWSE;
	load_dir(zname);
}

static void zip_handle(int act)
{
	switch (act) {
	case A_UP: if (nzent) zsel = (zsel + nzent - 1) % nzent; break;
	case A_DOWN: if (nzent) zsel = (zsel + 1) % nzent; break;
	case A_LEFT: case A_L: zsel = clampi(zsel - LIST_VIS, 0, nzent ? nzent - 1 : 0); break;
	case A_RIGHT: case A_R: zsel = clampi(zsel + LIST_VIS, 0, nzent ? nzent - 1 : 0); break;
	case A_OK: if (nzent) zip_open_selected(); break;
	case A_BACK: zip_up(); break;
	case A_X: zip_menu_build(); break;
	case A_Y: if (nzent) { zent[zsel].mark = !zent[zsel].mark; zsel = clampi(zsel + 1, 0, nzent - 1); } break;
	case A_START: zip_op(MI_ALL); break;
	}
}

static void start_op(int id)
{
	if (id == MI_COPY || id == MI_CUT) {
		targets_get();
		if (!ntg) { targets_free(); return; }
		clip_clear();
		for (int i = 0; i < ntg && nclip < MAXCLIP; i++) clip[nclip++] = strdup(tg[i]);
		clip_cut = id == MI_CUT;
		set_toast("%s %d item%s", clip_cut ? "Cut" : "Copied", nclip, nclip == 1 ? "" : "s");
		targets_free();
		return;
	}
	if (needs_unlock(id)) {
		cf_pending = id;
		ask_confirm(C_UNLOCK, "Boot partition", "GALLA holds the kernel. Wrong", "changes can stop it booting.");
		return;
	}
	switch (id) {
	case MI_PASTE: if (nclip) do_paste(); break;
	case MI_DELETE: {
		char l[64];
		targets_get();
		if (!ntg) { targets_free(); break; }
		if (ntg == 1) fit_text(strrchr(tg[0], '/') + 1, 150, l, sizeof(l));
		else snprintf(l, sizeof(l), "%d items", ntg);
		ask_confirm(C_DELETE, "Delete", l, "This cannot be undone.");
		break;
	}
	case MI_RENAME: if (nent) kb_open(KB_RENAME, "Rename", ent[sel].name); break;
	case MI_NEWDIR: kb_open(KB_NEWDIR, "New folder", "New folder"); break;
	case MI_INFO: if (nent) info_open(); break;
	case MI_UNZIP: if (nent) zip_unzip_here(); break;
	case MI_ALL: {
		int any = 0;
		for (int i = 0; i < nent; i++) any |= ent[i].mark;
		for (int i = 0; i < nent; i++) ent[i].mark = !any;
		break;
	}
	case MI_HIDDEN: opt_hidden = !opt_hidden; cfg_save(); { char k[256]; snprintf(k, sizeof(k), "%s", nent ? ent[sel].name : ""); load_dir(k); } break;
	case MI_SORT: opt_sort = (opt_sort + 1) % 3; cfg_save(); { char k[256]; snprintf(k, sizeof(k), "%s", nent ? ent[sel].name : ""); load_dir(k); } break;
	}
	dirty = 1;
}

static void menu_build(void)
{
	nmenu = 0;
	if (nent) { menu_ids[nmenu++] = MI_COPY; menu_ids[nmenu++] = MI_CUT; }
	if (nclip) menu_ids[nmenu++] = MI_PASTE;
	if (nent && !ent[sel].dir && is_zip_name(ent[sel].name)) menu_ids[nmenu++] = MI_UNZIP;
	if (nent) { menu_ids[nmenu++] = MI_DELETE; menu_ids[nmenu++] = MI_RENAME; }
	menu_ids[nmenu++] = MI_NEWDIR;
	if (nent) { menu_ids[nmenu++] = MI_INFO; menu_ids[nmenu++] = MI_ALL; }
	menu_ids[nmenu++] = MI_HIDDEN; menu_ids[nmenu++] = MI_SORT;
	msel = 0; mode = M_MENU; dirty = 1;
}

static void menu_label(int id, char *l, size_t ln, char *v, size_t vn)
{
	static const char *const N[] = { "Copy", "Cut", "Paste", "Delete", "Rename", "New folder", "Properties", "Select all", "Show hidden", "Sort by", "Extract here", "Extract this", "Extract all" };
	int any = 0;
	snprintf(l, ln, "%s", N[id]); v[0] = 0;
	if (in_zip) { for (int i = 0; i < nzent; i++) any |= zent[i].mark; }
	else for (int i = 0; i < nent; i++) any |= ent[i].mark;
	if (id == MI_ZSEL && any) snprintf(l, ln, "Extract marked");
	if (id == MI_ALL && any) snprintf(l, ln, "Clear marks");
	if (id == MI_PASTE) snprintf(v, vn, "%d", nclip);
	if (id == MI_HIDDEN) snprintf(v, vn, "%s", opt_hidden ? "On" : "Off");
	if (id == MI_SORT) snprintf(v, vn, "%s", SORT_NAME[opt_sort]);
}

/* ------------------------------------------------------------ keyboard */
static const char *const KROWS[5] = { "1234567890", "qwertyuiop", "asdfghjkl-", "zxcvbnm._ ", "()[]&'#@~+" };

static char kb_char(int x, int y)
{
	char c = KROWS[y][x];
	return kb_shift && c >= 'a' && c <= 'z' ? (char)(c - 32) : c;
}

static void kb_done(void)
{
	char a[PATH_MAX], b[PATH_MAX], keep[256];
	struct stat st;
	while (kb_len && kb_buf[kb_len - 1] == ' ') kb_buf[--kb_len] = 0;
	if (!kb_len || !strcmp(kb_buf, ".") || !strcmp(kb_buf, "..")) { notice("Invalid name", "", "Type a name first.", ""); return; }
	path_join(b, sizeof(b), cwd, kb_buf);
	if (kb_mode == KB_RENAME) {
		path_join(a, sizeof(a), cwd, ent[sel].name);
		if (strcasecmp(kb_buf, ent[sel].name) && !lstat(b, &st)) { notice("Name taken", "", "Something with that name", "already exists."); return; }
		if (rename(a, b)) { notice_err("Rename failed"); return; }
	} else {
		if (!lstat(b, &st)) { notice("Name taken", "", "Something with that name", "already exists."); return; }
		if (mkdir(b, 0755)) { notice_err("Cannot create folder"); return; }
	}
	sync();
	snprintf(keep, sizeof(keep), "%s", kb_buf);
	mode = M_BROWSE;
	load_dir(keep);
	set_toast(kb_mode == KB_RENAME ? "Renamed" : "Folder created");
}

/* ------------------------------------------------------------ drawing */
static void draw_drives(void)
{
	for (int d = 0; d < 2; d++) {
		struct statvfs sv;
		struct stat st;
		int y = 30 + d * 70, on = d == dsel, ok = !stat(root_of(d), &st) && !statvfs(root_of(d), &sv);
		char a[32], b[32], l[64];
		if (on) { pshadow(MARGIN, y, LW - 2 * MARGIN, 62, 110); pbox(MARGIN, y, LW - 2 * MARGIN, 62, K_REDD, K_REDL); }
		else pbox(MARGIN, y, LW - 2 * MARGIN, 62, K_SHADE, K_REDM);
		text(drive_label(d), 2, K_WHITE, MARGIN + 10, y + 8, T_L | T_BOLD, 255);
		text(root_of(d), 1, K_DIM, MARGIN + 10, y + 27, T_L, 255);
		if (d == 1 && ok) text(gal_rw ? "WRITABLE" : (sv.f_flag & ST_RDONLY) ? "READ-ONLY" : "BOOT", 1, gal_rw ? K_REDL : K_MUTE, LW - MARGIN - 8, y + 10, T_R, 255);
		else if (d == 0) text("GAMES + SAVES", 1, K_MUTE, LW - MARGIN - 8, y + 10, T_R, 255);
		pbox(MARGIN + 10, y + 38, LW - 2 * MARGIN - 20, 8, K_BLACK, K_REDM);
		if (!ok) { text("Not mounted", 1, K_MUTE, LW / 2, y + 39, T_C, 255); continue; }
		double tot = (double)sv.f_blocks * (double)sv.f_frsize, fr = (double)sv.f_bavail * (double)sv.f_frsize;
		if (tot > 0) rect(MARGIN + 12, y + 40, (int)((LW - 2 * MARGIN - 24) * (1.0 - fr / tot)), 4, K_RED);
		fmt_size(fr, a, sizeof(a)); fmt_size(tot, b, sizeof(b));
		snprintf(l, sizeof(l), "%s free of %s", a, b);
		text(l, 1, K_DIM, LW - MARGIN - 10, y + 50, T_R, 255);
	}
}

static void draw_browse(void)
{
	int rw = LW - 2 * MARGIN - (nent > LIST_VIS ? 4 : 0), marked = 0;
	char p[96], l[96];
	for (int i = 0; i < nent; i++) marked += ent[i].mark;
	{
		int d = drive_of(cwd);
		snprintf(p, sizeof(p), "%s:%s", drive_label(d), cwd + strlen(root_of(d)));
		fit_tail(p, LW - 2 * MARGIN - 48, l, sizeof(l));
		text(l, 1, K_DIM, MARGIN, 25, T_L, 255);
		if (marked) { snprintf(p, sizeof(p), "%d marked", marked); text(p, 1, K_REDL, LW - MARGIN, 25, T_R, 255); }
		else if (nclip) { snprintf(p, sizeof(p), "%s %d", clip_cut ? "Cut" : "Copy", nclip); text(p, 1, K_MUTE, LW - MARGIN, 25, T_R, 255); }
	}
	if (!nent) { text("Empty folder", 1, K_DIM, LW / 2, 100, T_C, 255); return; }
	sel = clampi(sel, 0, nent - 1);
	if (sel < top) top = sel;
	if (sel >= top + LIST_VIS) top = sel - LIST_VIS + 1;
	for (int i = top; i < nent && i < top + LIST_VIS; i++) {
		Ent *e = &ent[i];
		int y = LIST_TOP + (i - top) * ROW_H, on = i == sel, nx = MARGIN + 16;
		char sz[24];
		if (on) { pshadow(MARGIN, y, rw, ROW_H - 1, 110); pbox(MARGIN, y, rw, ROW_H - 1, K_RED, K_REDL); }
		else if (i & 1) rect_a(MARGIN, y, rw, ROW_H - 1, K_REDD, 120);
		draw_icon(file_kind(e), MARGIN + 4, y + 1, on ? K_WHITE : e->dir ? K_REDL : K_DIM, on ? K_REDM : K_REDD);
		if (e->mark) { text("\xE2\x98\x85", 1, on ? K_WHITE : K_REDL, nx, y + 2, T_L, 255); nx += 8; }
		sz[0] = 0;
		if (!e->dir) fmt_size((double)e->size, sz, sizeof(sz));
		fit_text(e->name, rw - (nx - MARGIN) - 6 - (sz[0] ? text_w(sz, 1, 0) + 6 : 0), l, sizeof(l));
		text(l, 1, on ? K_WHITE : K_DIM, nx, y + 2, T_L, 255);
		text(sz, 1, on ? K_WHITE : K_MUTE, MARGIN + rw - 5, y + 2, T_R, 255);
	}
	if (nent > LIST_VIS) {
		int sh = LIST_VIS * ROW_H - 1, th = clampi(sh * LIST_VIS / nent, 8, sh);
		rect_a(LW - 5, LIST_TOP, 2, sh, K_BLACK, 140);
		rect(LW - 5, LIST_TOP + (sh - th) * top / (nent - LIST_VIS), 2, th, K_REDL);
	}
}

static void draw_menu(void)
{
	int dw = 128, dh = nmenu * 13 + 10, x = LW - MARGIN - dw, y = 36;
	rect_a(0, 0, LW, LH, K_BLACK, 120);
	pshadow(x, y, dw, dh, 160); pbox(x, y, dw, dh, K_REDD, K_WHITE);
	for (int i = 0; i < nmenu; i++) {
		char l[32], v[16];
		int ry = y + 5 + i * 13;
		menu_label(menu_ids[i], l, sizeof(l), v, sizeof(v));
		if (i == msel) pbox(x + 4, ry, dw - 8, 12, K_RED, K_REDL);
		text(l, 1, i == msel ? K_WHITE : K_DIM, x + 9, ry + 3, T_L, 255);
		text(v, 1, i == msel ? K_WHITE : K_MUTE, x + dw - 9, ry + 3, T_R, 255);
	}
}

static void draw_keyboard(void)
{
	char shown[64];
	int n = kb_len, x0 = 10, y0 = 62;
	snprintf(shown, sizeof(shown), "%s%.*s", n > 33 ? "..." : "", n > 33 ? 33 : n, kb_buf + (n > 33 ? n - 33 : 0));
	text(kb_title, 1, K_WHITE, MARGIN, 26, T_L | T_BOLD, 255);
	pbox(MARGIN, 38, LW - 2 * MARGIN, 16, K_BLACK, K_REDM);
	text(shown, 1, K_WHITE, MARGIN + 6, 43, T_L, 255);
	if ((now_ms() / 500) & 1) rect(MARGIN + 6 + text_w(shown, 1, 0) + 2, 42, 1, 9, K_REDL);
	for (int y = 0; y < 5; y++)
		for (int x = 0; x < 10; x++) {
			int cx = x0 + x * 22, cy = y0 + y * 18, on = x == kb_x && y == kb_y;
			char c[2] = { kb_char(x, y), 0 };
			if (c[0] == ' ') c[0] = '_';
			if (on) { pshadow(cx, cy, 20, 16, 110); pbox(cx, cy, 20, 16, K_RED, K_REDL); }
			else pbox(cx, cy, 20, 16, K_PANEL, K_REDM);
			text(c, 1, on ? K_WHITE : K_DIM, cx + 10, cy + 5, T_C, 255);
		}
	if (kb_y == 3 && kb_x == 9) text("Space", 1, K_MUTE, LW / 2, 154, T_C, 255);
	text(kb_shift ? "SHIFT ON" : "", 1, K_REDL, LW - MARGIN, 26, T_R, 255);
}

static void draw_viewer(void)
{
	char l[VCOLS * 4 + 8], pos[48];
	for (int i = 0; i < VROWS && vtop + i < nvl; i++) {
		snprintf(l, sizeof(l), "%.*s", vlen[vtop + i], vbuf + voff[vtop + i]);
		text(l, 1, K_WHITE, MARGIN, 25 + i * PXF_LINE, T_L, 255);
	}
	if (!nvl) text("Empty file", 1, K_DIM, LW / 2, 100, T_C, 255);
	if (nvl > VROWS) {
		int sh = VROWS * PXF_LINE, th = clampi(sh * VROWS / nvl, 8, sh);
		rect_a(LW - 5, 25, 2, sh, K_BLACK, 140);
		rect(LW - 5, 25 + (sh - th) * vtop / (nvl - VROWS), 2, th, K_REDL);
	}
	snprintf(pos, sizeof(pos), "%d/%d%s", nvl ? vtop + 1 : 0, nvl, vsize > 512 * 1024 ? " (first 512K)" : "");
	text(pos, 1, K_DIM, LW - MARGIN, FOOT_Y + 2, T_R, 255);
}

static void draw_zip(void)
{
	int rw = LW - 2 * MARGIN - (nzent > LIST_VIS ? 4 : 0), marked = 0;
	char p[600], l[96];
	for (int i = 0; i < nzent; i++) marked += zent[i].mark;
	snprintf(p, sizeof(p), "%s:/%s", zname, zcwd);
	fit_tail(p, LW - 2 * MARGIN - 48, l, sizeof(l));
	text(l, 1, K_DIM, MARGIN, 25, T_L, 255);
	if (marked) { snprintf(p, sizeof(p), "%d marked", marked); text(p, 1, K_REDL, LW - MARGIN, 25, T_R, 255); }
	else if (ztrunc) { snprintf(p, sizeof(p), "first %d", MAXZE); text(p, 1, K_MUTE, LW - MARGIN, 25, T_R, 255); }
	if (!nzent) { text(zcwd[0] ? "Empty folder" : "Empty archive", 1, K_DIM, LW / 2, 100, T_C, 255); return; }
	zsel = clampi(zsel, 0, nzent - 1);
	if (zsel < ztop) ztop = zsel;
	if (zsel >= ztop + LIST_VIS) ztop = zsel - LIST_VIS + 1;
	for (int i = ztop; i < nzent && i < ztop + LIST_VIS; i++) {
		ZEnt *e = &zent[i];
		int y = LIST_TOP + (i - ztop) * ROW_H, on = i == zsel, nx = MARGIN + 16;
		char sz[24];
		if (on) { pshadow(MARGIN, y, rw, ROW_H - 1, 110); pbox(MARGIN, y, rw, ROW_H - 1, K_RED, K_REDL); }
		else if (i & 1) rect_a(MARGIN, y, rw, ROW_H - 1, K_REDD, 120);
		draw_icon(e->dir ? 0 : 1, MARGIN + 4, y + 1, on ? K_WHITE : e->dir ? K_REDL : K_DIM, on ? K_REDM : K_REDD);
		if (e->mark) { text("\xE2\x98\x85", 1, on ? K_WHITE : K_REDL, nx, y + 2, T_L, 255); nx += 8; }
		sz[0] = 0;
		if (!e->dir) fmt_size((double)e->size, sz, sizeof(sz));
		fit_text(e->name, rw - (nx - MARGIN) - 6 - (sz[0] ? text_w(sz, 1, 0) + 6 : 0), l, sizeof(l));
		text(l, 1, on ? K_WHITE : K_DIM, nx, y + 2, T_L, 255);
		text(sz, 1, on ? K_WHITE : K_MUTE, MARGIN + rw - 5, y + 2, T_R, 255);
	}
	if (nzent > LIST_VIS) {
		int sh = LIST_VIS * ROW_H - 1, th = clampi(sh * LIST_VIS / nzent, 8, sh);
		rect_a(LW - 5, LIST_TOP, 2, sh, K_BLACK, 140);
		rect(LW - 5, LIST_TOP + (sh - th) * ztop / (nzent - LIST_VIS), 2, th, K_REDL);
	}
}

static void render(uint32_t now)
{
	Hint hb[] = { { "A", "Open" }, { "B", "Back" }, { "X", "Menu" }, { "Y", "Mark" } };
	Hint hd[] = { { "A", "Open" }, { "B", "Exit" } };
	Hint hk[] = { { "A", "Type" }, { "Y", "Del" }, { "X", "Shift" }, { "+", "OK" }, { "B", "Cancel" } };
	Hint hv[] = { { "B", "Back" }, { "L", "Pg up" }, { "R", "Pg dn" } };
	int x, y;
	memcpy(cv, bgbuf, sizeof(cv));
	update_battery(now);
	draw_header(mode == M_VIEW ? vname : "Galla Xplorer");
	if (mode == M_VIEW) { draw_viewer(); draw_footer(hv, 3); }
	else if (mode == M_KEYB) { draw_keyboard(); draw_footer(hk, 5); }
	else if (in_zip) { draw_zip(); draw_footer(hb, 4); }
	else if (!cwd[0]) { draw_drives(); draw_footer(hd, 2); }
	else { draw_browse(); draw_footer(hb, 4); }
	if (toast[0] && now < toast_until) {
		int w = text_w(toast, 1, 0) + 14;
		pshadow((LW - w) / 2, FOOT_Y - 22, w, 14, 150);
		pbox((LW - w) / 2, FOOT_Y - 22, w, 14, K_REDD, K_WHITE);
		text(toast, 1, K_WHITE, LW / 2, FOOT_Y - 18, T_C, 255);
	}
	if (mode == M_MENU) draw_menu();
	if (mode == M_CONFIRM) {
		Hint h[] = { { "A", "Confirm" }, { "B", "Cancel" } };
		dialog_box(180, 88, &x, &y);
		if (text_w(cf_t, 2, T_BOLD) > 164) text(cf_t, 1, K_WHITE, LW / 2, y + 16, T_C | T_BOLD, 255);
		else text(cf_t, 2, K_WHITE, LW / 2, y + 12, T_C | T_BOLD, 255);
		text(cf_1, 1, K_WHITE, LW / 2, y + 36, T_C, 255);
		text(cf_2, 1, K_DIM, LW / 2, y + 48, T_C, 255);
		draw_hints(h, 2, (LW - hints_w(h, 2)) / 2, y + 88 - 22);
	}
	if (mode == M_NOTICE) {
		Hint h[] = { { "A", "OK" } };
		dialog_box(190, 96, &x, &y);
		text(nt[0], 1, K_WHITE, LW / 2, y + 12, T_C | T_BOLD, 255);
		text(nt[1], 1, K_DIM, LW / 2, y + 30, T_C, 255);
		text(nt[2], 1, K_WHITE, LW / 2, y + 42, T_C, 255);
		text(nt[3], 1, K_DIM, LW / 2, y + 56, T_C, 255);
		draw_hints(h, 1, (LW - hints_w(h, 1)) / 2, y + 96 - 22);
	}
	if (mode == M_INFO) {
		Hint h[] = { { "A", "OK" } };
		int dh = 30 + ninfo * 12 + 24;
		dialog_box(216, dh, &x, &y);
		text("Properties", 1, K_WHITE, LW / 2, y + 10, T_C | T_BOLD, 255);
		for (int i = 0; i < ninfo; i++) {
			char l[80];
			fit_text(info[i], 200, l, sizeof(l));
			text(l, 1, i == ninfo - 1 ? K_DIM : K_WHITE, x + 8, y + 26 + i * 12, T_L, 255);
		}
		draw_hints(h, 1, (LW - hints_w(h, 1)) / 2, y + dh - 20);
	}
}

/* ------------------------------------------------------------ action dispatch */
static int base_mode(void) { return in_zip ? M_ZIP : M_BROWSE; }     /* where dialogs return to */
static void dispatch_op(int id) { if (in_zip) zip_op(id); else start_op(id); }

static void open_selected(void)
{
	Ent *e = &ent[sel];
	char p[PATH_MAX];
	path_join(p, sizeof(p), cwd, e->name);
	if (e->dir) { enter_dir(p); return; }
	if (is_zip_name(e->name)) { zip_enter(p); return; }
	if (is_text_file(p, e->size)) view_open(p, e->name);
	else info_open();
}

static void handle(int act)
{
	if (act == A_NONE) return;
	dirty = 1;
	switch (mode) {
	case M_NOTICE: if (act == A_OK || act == A_BACK) mode = base_mode(); return;
	case M_INFO: if (act == A_OK || act == A_BACK) mode = base_mode(); return;
	case M_CONFIRM:
		if (act == A_BACK) { mode = base_mode(); return; }
		if (act != A_OK) return;
		mode = base_mode();
		if (cf_what == C_DELETE) do_delete();
		else if (cf_what == C_UNLOCK) {
			if (run_mount("remount,rw")) { notice("Cannot unlock", "", "The boot partition would", "not remount writable."); return; }
			gal_rw = 1;
			dispatch_op(cf_pending);
		}
		return;
	case M_MENU:
		if (act == A_BACK || act == A_X) { mode = base_mode(); return; }
		if (act == A_UP) msel = (msel + nmenu - 1) % nmenu;
		else if (act == A_DOWN) msel = (msel + 1) % nmenu;
		else if (act == A_OK) { int id = menu_ids[msel]; mode = base_mode(); dispatch_op(id); }
		return;
	case M_KEYB:
		if (act == A_BACK) { mode = M_BROWSE; return; }
		if (act == A_LEFT) kb_x = (kb_x + 9) % 10;
		else if (act == A_RIGHT) kb_x = (kb_x + 1) % 10;
		else if (act == A_UP) kb_y = (kb_y + 4) % 5;
		else if (act == A_DOWN) kb_y = (kb_y + 1) % 5;
		else if (act == A_X) kb_shift = !kb_shift;
		else if (act == A_Y || act == A_L) { if (kb_len) kb_buf[--kb_len] = 0; }
		else if (act == A_OK) { if (kb_len < 200) { kb_buf[kb_len++] = kb_char(kb_x, kb_y); kb_buf[kb_len] = 0; } }
		else if (act == A_START) kb_done();
		return;
	case M_VIEW:
		if (act == A_BACK || act == A_OK) { mode = base_mode(); return; }
		if (act == A_UP) vtop--;
		else if (act == A_DOWN) vtop++;
		else if (act == A_L || act == A_LEFT) vtop -= VROWS - 1;
		else if (act == A_R || act == A_RIGHT) vtop += VROWS - 1;
		vtop = clampi(vtop, 0, nvl > VROWS ? nvl - VROWS : 0);
		return;
	case M_ZIP: zip_handle(act); return;
	}
	if (!cwd[0]) {                                  /* drive list */
		struct stat st;
		if (act == A_UP || act == A_DOWN) dsel ^= 1;
		else if (act == A_BACK) quit = 1;
		else if (act == A_OK) {
			if (stat(root_of(dsel), &st) || !S_ISDIR(st.st_mode)) { set_toast("%s is not mounted", drive_label(dsel)); return; }
			enter_dir(root_of(dsel));
		}
		return;
	}
	switch (act) {
	case A_UP: if (nent) sel = (sel + nent - 1) % nent; break;
	case A_DOWN: if (nent) sel = (sel + 1) % nent; break;
	case A_LEFT: case A_L: sel = clampi(sel - LIST_VIS, 0, nent ? nent - 1 : 0); break;
	case A_RIGHT: case A_R: sel = clampi(sel + LIST_VIS, 0, nent ? nent - 1 : 0); break;
	case A_OK: if (nent) open_selected(); break;
	case A_BACK: go_up(); break;
	case A_X: menu_build(); break;
	case A_Y: if (nent) { ent[sel].mark = !ent[sel].mark; sel = clampi(sel + 1, 0, nent - 1); } break;
	case A_START: start_op(MI_ALL); break;
	}
}

#ifndef XP_HEADLESS
/* ------------------------------------------------------------ platform: framebuffer / SDL, evdev */
static int fb_fd = -1, fb_stride, fb_xoff, fb_yoff, OW, OH, UI_SCALE = 3, fb_bgr, fb_dirty;
static size_t fb_len;
static unsigned char *fb_map;
static u32 *fb_row, *fb_prev;
static SDL_Window *win; static SDL_Renderer *pres_ren; static SDL_Texture *pres_tex;

static int fb_open(void)
{
	struct fb_fix_screeninfo fix;
	struct fb_var_screeninfo var;
	const char *force = getenv("GALLA_UI_VIDEO");
	if (force && !strcmp(force, "sdl")) return 0;
	for (int i = 0; i < 10 && fb_fd < 0; i++) { fb_fd = open("/dev/fb0", O_RDWR); if (fb_fd < 0) usleep(100000); }
	if (fb_fd < 0) return 0;
	if (ioctl(fb_fd, FBIOGET_FSCREENINFO, &fix) || ioctl(fb_fd, FBIOGET_VSCREENINFO, &var) || var.bits_per_pixel != 32) goto fail;
	if (var.red.offset == 16 && var.blue.offset == 0) fb_bgr = 0;
	else if (var.red.offset == 0 && var.blue.offset == 16) fb_bgr = 1;
	else goto fail;
	fb_len = fix.smem_len;
	fb_map = mmap(NULL, fb_len, PROT_READ | PROT_WRITE, MAP_SHARED, fb_fd, 0);
	if (fb_map == MAP_FAILED) { fb_map = NULL; goto fail; }
	OW = (int)var.xres; OH = (int)var.yres; fb_stride = (int)fix.line_length;
	UI_SCALE = clampi((OW < OH ? OW : OH) / LW, 1, 16);
	fb_xoff = (OW - LW * UI_SCALE) / 2; fb_yoff = (OH - LH * UI_SCALE) / 2;
	if (fb_xoff < 0) fb_xoff = 0;
	if (fb_yoff < 0) fb_yoff = 0;
	fb_row = malloc((size_t)LW * (size_t)UI_SCALE * 4); fb_prev = malloc((size_t)LW * LH * 4);
	if (!fb_row || !fb_prev) goto fail;
	fb_dirty = 1;
	var.yoffset = 0; ioctl(fb_fd, FBIOPAN_DISPLAY, &var);
	memset(fb_map, 0, fb_len);
	return 1;
fail:
	if (fb_map) { munmap(fb_map, fb_len); fb_map = NULL; }
	close(fb_fd); fb_fd = -1;
	return 0;
}

static void present(void)
{
	if (fb_map) {                                   /* only rows that changed are upscaled and written */
		const int S = UI_SCALE;
		for (int y = 0; y < LH; y++) {
			const u32 *src = cv + y * LW;
			u32 *prev = fb_prev + (size_t)y * LW, *d = fb_row;
			if (!fb_dirty && !memcmp(prev, src, (size_t)LW * 4)) continue;
			memcpy(prev, src, (size_t)LW * 4);
			for (int x = 0; x < LW; x++) {
				u32 px = src[x];
				if (fb_bgr) px = (px & 0xFF00FF00u) | (px >> 16 & 255) | (px & 255) << 16;
				for (int k = 0; k < S; k++) *d++ = px;
			}
			for (int k = 0; k < S; k++) {
				int dy = fb_yoff + y * S + k;
				if (dy >= OH) break;
				memcpy(fb_map + (size_t)dy * (size_t)fb_stride + (size_t)fb_xoff * 4, fb_row, (size_t)LW * (size_t)S * 4);
			}
		}
		fb_dirty = 0;
		return;
	}
	SDL_UpdateTexture(pres_tex, NULL, cv, LW * 4);
	SDL_RenderClear(pres_ren);
	SDL_RenderCopy(pres_ren, pres_tex, NULL, NULL);
	SDL_RenderPresent(pres_ren);
}

static int platform_init(void)
{
	if (fb_open()) return SDL_Init(SDL_INIT_TIMER | SDL_INIT_EVENTS) < 0 ? -1 : 0;
	if (SDL_Init(SDL_INIT_VIDEO) < 0) { fprintf(stderr, "galla-xplorer: SDL_Init: %s\n", SDL_GetError()); return -1; }
	SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0");
	win = SDL_CreateWindow("Galla Xplorer", 0, 0, LW * 3, LH * 3, SDL_WINDOW_FULLSCREEN_DESKTOP);
	if (!win) { fprintf(stderr, "galla-xplorer: window: %s\n", SDL_GetError()); return -1; }
	pres_ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
	if (!pres_ren) pres_ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
	if (!pres_ren) return -1;
	SDL_ShowCursor(SDL_DISABLE);
	SDL_RenderSetLogicalSize(pres_ren, LW, LH);
	SDL_RenderSetIntegerScale(pres_ren, 1);
	pres_tex = SDL_CreateTexture(pres_ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, LW, LH);
	return pres_tex ? 0 : -1;
}

/* pad: straight from evdev, button codes from ROMS:/galla/inputmap like mustard-ui */
enum { KM_UP, KM_DOWN, KM_LEFT, KM_RIGHT, KM_A, KM_B, KM_X, KM_Y, KM_L, KM_R, KM_L2, KM_R2, KM_SEL, KM_STA, KM_MNU, KM_COUNT };
static const char *const KM_KEY[KM_COUNT] = { "up", "down", "left", "right", "a", "b", "x", "y", "l", "r", "l2", "r2", "select", "start", "menu" };
static int kmap[KM_COUNT] = { 544, 545, 546, 547, 305, 304, 307, 308, 310, 311, 312, 313, 314, 315, 316 };
#define VK_L 764
#define VK_R 765
#define VK_U 766
#define VK_D 767
static int evfd[16], nevfd, hat_x, hat_y, rep_code, rep_act;
static uint32_t rep_next, last_scan;
static char held[768];
#define TEST_BIT(a, b) ((a)[(b) / (8 * sizeof(long))] >> ((b) % (8 * sizeof(long))) & 1)

static void inputmap_load(void)
{
	char p[PATH_MAX], b[1024], *line;
	int got[KM_COUNT] = { 0 };
	snprintf(p, sizeof(p), "%s" GALLA_DIR_REL "/inputmap", roms_root);
	if (read_file(p, b, sizeof(b))) return;
	for (line = strtok(b, "\n"); line; line = strtok(NULL, "\n")) {
		char *eq = strchr(line, '=');
		if (!eq) continue;
		*eq = 0;
		for (int k = 0; k < KM_COUNT; k++) if (!strcmp(line, KM_KEY[k])) got[k] = atoi(eq + 1);
	}
	for (int i = 0; i < KM_COUNT; i++) {
		if (got[i] < 1 || got[i] >= 764) return;
		for (int j = 0; j < i; j++) if (got[j] == got[i]) return;
	}
	memcpy(kmap, got, sizeof(kmap));
}

static void scan_input(void)
{
	for (int i = 0; i < nevfd; i++) close(evfd[i]);
	nevfd = 0;
	for (int n = 0; n < 32 && nevfd < 16; n++) {
		char p[64];
		unsigned long keys[KEY_MAX / (8 * sizeof(long)) + 1];
		int fd;
		snprintf(p, sizeof(p), "/dev/input/event%d", n);
		if ((fd = open(p, O_RDONLY | O_NONBLOCK)) < 0) continue;
		memset(keys, 0, sizeof(keys));
		if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keys)), keys) < 0 ||
		    !(TEST_BIT(keys, BTN_SOUTH) || TEST_BIT(keys, BTN_EAST) || TEST_BIT(keys, KEY_ENTER) || TEST_BIT(keys, BTN_DPAD_UP))) { close(fd); continue; }
		evfd[nevfd++] = fd;
	}
}

static int code_action(int c)
{
	if (c == kmap[KM_LEFT] || c == KEY_LEFT || c == VK_L || c == BTN_DPAD_LEFT) return A_LEFT;
	if (c == kmap[KM_RIGHT] || c == KEY_RIGHT || c == VK_R || c == BTN_DPAD_RIGHT) return A_RIGHT;
	if (c == kmap[KM_UP] || c == KEY_UP || c == VK_U || c == BTN_DPAD_UP) return A_UP;
	if (c == kmap[KM_DOWN] || c == KEY_DOWN || c == VK_D || c == BTN_DPAD_DOWN) return A_DOWN;
	if (c == kmap[KM_A] || c == KEY_ENTER || c == KEY_SPACE) return A_OK;
	if (c == kmap[KM_B] || c == KEY_ESC || c == KEY_BACKSPACE) return A_BACK;
	if (c == kmap[KM_X] || c == KEY_F) return A_X;
	if (c == kmap[KM_Y] || c == KEY_Y) return A_Y;
	if (c == kmap[KM_L] || c == KEY_PAGEUP) return A_L;
	if (c == kmap[KM_R] || c == KEY_PAGEDOWN) return A_R;
	if (c == kmap[KM_STA] || c == KEY_S) return A_START;
	return A_NONE;
}

static void key_event(int code, int value, uint32_t now, int *act)
{
	int a;
	if (code < 0 || code >= (int)sizeof(held)) return;
	held[code] = value ? 1 : 0;
	if (!value) { if (rep_code == code) rep_act = A_NONE; return; }
	a = code_action(code);
	if (a != A_NONE && *act == A_NONE) *act = a;
	if (a >= A_LEFT && a <= A_DOWN) { rep_act = a; rep_code = code; rep_next = now + 380; }
}

static void hat_event(int is_y, int v, uint32_t now, int *act)
{
	int nv = v < 0 ? -1 : v > 0 ? 1 : 0, *cur = is_y ? &hat_y : &hat_x;
	int neg = is_y ? VK_U : VK_L, pos = is_y ? VK_D : VK_R;
	if (nv == *cur) return;
	if (*cur < 0) key_event(neg, 0, now, act);
	if (*cur > 0) key_event(pos, 0, now, act);
	*cur = nv;
	if (nv < 0) key_event(neg, 1, now, act);
	if (nv > 0) key_event(pos, 1, now, act);
}

static int poll_input(uint32_t now)
{
	struct input_event ev;
	int act = A_NONE;
	if (!nevfd && now - last_scan > 2000) { last_scan = now; scan_input(); }
	for (int i = 0; i < nevfd; i++) {
		ssize_t r;
		while ((r = read(evfd[i], &ev, sizeof(ev))) == (ssize_t)sizeof(ev)) {
			if (ev.type == EV_ABS && (ev.code == ABS_HAT0X || ev.code == ABS_HAT0Y)) { hat_event(ev.code == ABS_HAT0Y, ev.value, now, &act); continue; }
			if (ev.type == EV_SYN && ev.code == SYN_DROPPED) { rep_act = A_NONE; memset(held, 0, sizeof(held)); continue; }
			if (ev.type != EV_KEY || ev.value == 2) continue;
			key_event(ev.code, ev.value, now, &act);
		}
		if (r < 0 && errno == ENODEV) { close(evfd[i]); evfd[i] = evfd[--nevfd]; i--; }
	}
	if (!fb_map) {                                  /* SDL window mode (PC): the keyboard arrives as SDL events */
		SDL_Event e;
		while (SDL_PollEvent(&e)) {
			if (e.type == SDL_QUIT) quit = 1;
			if (e.type != SDL_KEYDOWN || e.key.repeat) continue;
			switch (e.key.keysym.sym) {
			case SDLK_UP: act = A_UP; break;       case SDLK_DOWN: act = A_DOWN; break;
			case SDLK_LEFT: act = A_LEFT; break;   case SDLK_RIGHT: act = A_RIGHT; break;
			case SDLK_RETURN: act = A_OK; break;   case SDLK_ESCAPE: case SDLK_BACKSPACE: act = A_BACK; break;
			case SDLK_x: act = A_X; break;         case SDLK_y: act = A_Y; break;
			case SDLK_PAGEUP: act = A_L; break;    case SDLK_PAGEDOWN: act = A_R; break;
			case SDLK_s: act = A_START; break;
			}
		}
	}
	if (act == A_NONE && rep_act != A_NONE && !held[rep_code]) rep_act = A_NONE;
	if (act == A_NONE && rep_act != A_NONE && now >= rep_next) { act = rep_act; rep_next = now + 75; }
	return act;
}

int main(int argc, char **argv)
{
	const char *e;
	char p[PATH_MAX];
	uint32_t last_draw = 0;
	if ((e = getenv("XPLORER_ROMS"))) snprintf(roms_root, sizeof(roms_root), "%s", e);
	if ((e = getenv("XPLORER_GALLA"))) snprintf(galla_root, sizeof(galla_root), "%s", e);
	cfg_load(); theme_load(); bake_bg(); inputmap_load();
	if (platform_init()) return 1;
	scan_input();
	if (argc > 1 && realpath(argv[1], p)) { struct stat st; if (!stat(p, &st) && S_ISDIR(st.st_mode)) { dsel = drive_of(p); enter_dir(p); } }
	while (!quit) {
		uint32_t now = now_ms();
		handle(poll_input(now));
		if (dirty || now - last_draw > 1000 || (toast[0] && now < toast_until + 100)) {
			render(now); present(); dirty = 0; last_draw = now;
		}
		usleep(16000);
	}
	galla_lock();
	return 0;
}

#else
/* ------------------------------------------------------------ headless test harness */
static void present(void) {}
static int poll_input(uint32_t now) { (void)now; return A_NONE; }

static void snap(const char *dir, const char *name)
{
	char p[PATH_MAX];
	FILE *f;
	render(now_ms());
	snprintf(p, sizeof(p), "%s/%s.ppm", dir, name);
	if (!(f = fopen(p, "wb"))) return;
	fprintf(f, "P6\n%d %d\n255\n", LW * 3, LH * 3);
	for (int y = 0; y < LH * 3; y++)
		for (int x = 0; x < LW * 3; x++) {
			u32 c = cv[(y / 3) * LW + x / 3];
			fputc(c >> 16 & 255, f); fputc(c >> 8 & 255, f); fputc(c & 255, f);
		}
	fclose(f);
}

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
static int exists(const char *p) { struct stat st; return !stat(p, &st); }
static int sel_name(const char *n) { for (int i = 0; i < nent; i++) if (!strcmp(ent[i].name, n)) { sel = i; return 1; } return 0; }
static void type_text(const char *s)
{
	for (; *s; s++)
		for (int y = 0; y < 5; y++) for (int x = 0; x < 10; x++)
			if (KROWS[y][x] == *s) { kb_x = x; kb_y = y; handle(A_OK); }
}

static int zsel_name(const char *n) { for (int i = 0; i < nzent; i++) if (!strcmp(zent[i].name, n)) { zsel = i; return 1; } return 0; }
static long fsize(const char *p) { struct stat st; return stat(p, &st) ? -1 : (long)st.st_size; }
static void pick(int id) { for (int i = 0; i < nmenu; i++) if (menu_ids[i] == id) msel = i; }

/* names the miniz writer refuses (absolute, backslash) are written with a placeholder and patched in the file */
static void patch_name(char *data, long n, const char *from, const char *to)
{
	size_t l = strlen(from);
	for (long i = 0; i + (long)l <= n; i++) if (!memcmp(data + i, from, l)) memcpy(data + i, to, l);
}

static void make_test_zip(const char *path, const char *corrupt_path)
{
	static char big[600000], zeros[100000], bin[1000];
	mz_zip_archive z;
	FILE *f;
	long n;
	char *data;
	memset(&z, 0, sizeof(z));
	for (size_t i = 0; i < sizeof(big); i++) big[i] = i % 40 == 39 ? '\n' : (char)('a' + i % 26);
	for (size_t i = 0; i < sizeof(bin); i++) bin[i] = (char)i;
	if (!mz_zip_writer_init_file(&z, path, 0)) { printf("cannot write the test zip\n"); exit(1); }
	mz_zip_writer_add_mem(&z, "readme.txt", "Hello from zip\n", 15, MZ_NO_COMPRESSION);
	mz_zip_writer_add_mem(&z, "roms/gb/Tetris.gb", zeros, sizeof(zeros), MZ_BEST_COMPRESSION);
	mz_zip_writer_add_mem(&z, "roms/gb/notes.txt", "notes\n", 6, MZ_BEST_COMPRESSION);
	mz_zip_writer_add_mem(&z, "empty/", NULL, 0, 0);
	mz_zip_writer_add_mem(&z, "../evil.txt", "x", 1, 0);
	mz_zip_writer_add_mem(&z, "#abs.txt", "x", 1, 0);
	mz_zip_writer_add_mem(&z, "dos#win.txt", "windows\n", 8, 0);
	mz_zip_writer_add_mem(&z, "big.log", big, sizeof(big), MZ_BEST_COMPRESSION);
	mz_zip_writer_add_mem(&z, "bad:name?.txt", "x", 1, 0);
	mz_zip_writer_add_mem(&z, "caf\xc3\xa9.txt", "cafe\n", 5, 0);
	mz_zip_writer_add_mem(&z, "stored.bin", bin, sizeof(bin), MZ_NO_COMPRESSION);
	mz_zip_writer_finalize_archive(&z);
	mz_zip_writer_end(&z);
	f = fopen(path, "rb"); fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
	data = malloc((size_t)n); if (fread(data, 1, (size_t)n, f) != (size_t)n) exit(1);
	fclose(f);
	patch_name(data, n, "#abs.txt", "/abs.txt");
	patch_name(data, n, "dos#win.txt", "dos\\win.txt");
	f = fopen(path, "wb"); fwrite(data, 1, (size_t)n, f); fclose(f);
	data[40 + 1] ^= (char)0xFF;                         /* readme.txt's data: CRC no longer matches */
	f = fopen(corrupt_path, "wb"); fwrite(data, 1, (size_t)n, f); fclose(f);
	free(data);
}

int main(int argc, char **argv)
{
	const char *out = argc > 1 ? argv[1] : ".";
	char r[PATH_MAX], g[PATH_MAX], cmd[PATH_MAX * 3], p[PATH_MAX];
	snprintf(r, sizeof(r), "%s/roms-root", out); snprintf(g, sizeof(g), "%s/galla-root", out);
	snprintf(cmd, sizeof(cmd), "rm -rf '%s' '%s' && mkdir -p '%s/roms/gb' '%s/roms/snes' '%s/galla' '%s/bios' '%s'", r, g, r, r, r, r, g);
	if (system(cmd)) return 1;
	snprintf(cmd, sizeof(cmd), "cd '%s' && head -c 1500000 /dev/zero > roms/gb/Tetris.gb && head -c 3000000 /dev/zero > roms/gb/Pokemon.gb && "
		"head -c 4000000 /dev/zero > 'roms/snes/Super Mario World.sfc' && printf 'hidden=0\\nsort=0\\n' > galla/xplorer.cfg && "
		"printf 'ngpc|Neo Geo Pocket Color|NGPC|core.so|.ngc\\n# comment\\ngb|Game Boy|GB|gambatte|.gb .zip\\n' > galla/cores.conf && echo .hid > .secret && head -c 20000000 /dev/zero > bios/bios.bin && "
		"cd '%s' && echo kernel > Image && echo dtb > dtb.img && printf 'console=tty0\\nroot=/dev/ram0\\n' > cmdline.txt", r, g);
	if (system(cmd)) return 1;
	setenv("XPLORER_NOREMOUNT", "1", 1);
	snprintf(roms_root, sizeof(roms_root), "%s", r); snprintf(galla_root, sizeof(galla_root), "%s", g);
	theme_load(); bake_bg();

	snap(out, "01-drives");
	handle(A_OK); CHECK(!strcmp(cwd, r)); CHECK(nent == 3);               /* bios, galla, roms (the .secret file is hidden) */
	CHECK(ent[0].dir && !strcmp(ent[0].name, "bios"));
	snap(out, "02-roms");
	sel_name("roms"); handle(A_OK); sel_name("gb"); handle(A_OK); CHECK(nent == 2);
	snap(out, "03-gb");

	/* mark + copy, paste into snes, check unique naming and content */
	handle(A_Y); handle(A_Y); CHECK(ent[0].mark && ent[1].mark);
	snap(out, "04-marked");
	handle(A_X); CHECK(mode == M_MENU); snap(out, "05-menu");
	handle(A_OK); CHECK(nclip == 2 && !clip_cut);
	handle(A_BACK);                                                      /* up to roms/ */
	sel_name("snes"); handle(A_OK); CHECK(nent == 1);
	handle(A_X); for (int i = 0; i < nmenu; i++) if (menu_ids[i] == MI_PASTE) msel = i; handle(A_OK);
	CHECK(nent == 3);
	snprintf(p, sizeof(p), "%s/roms/snes/Tetris.gb", r); CHECK(exists(p));
	handle(A_X); for (int i = 0; i < nmenu; i++) if (menu_ids[i] == MI_PASTE) msel = i; handle(A_OK);   /* again: collision -> (copy) */
	snprintf(p, sizeof(p), "%s/roms/snes/Tetris (copy).gb", r); CHECK(exists(p));
	snap(out, "06-pasted");

	/* rename through the keyboard */
	sel_name("Tetris (copy).gb");
	handle(A_X); for (int i = 0; i < nmenu; i++) if (menu_ids[i] == MI_RENAME) msel = i; handle(A_OK);
	CHECK(mode == M_KEYB);
	while (kb_len) handle(A_Y);
	kb_shift = 1; type_text("a"); kb_shift = 0; type_text("bc.gb"); snap(out, "07-keyboard");
	handle(A_START);
	snprintf(p, sizeof(p), "%s/roms/snes/Abc.gb", r); CHECK(exists(p));

	/* new folder, then delete the marked + highlighted */
	handle(A_X); for (int i = 0; i < nmenu; i++) if (menu_ids[i] == MI_NEWDIR) msel = i; handle(A_OK);
	handle(A_START); snprintf(p, sizeof(p), "%s/roms/snes/New folder", r); CHECK(exists(p));
	sel_name("Abc.gb");
	handle(A_X); for (int i = 0; i < nmenu; i++) if (menu_ids[i] == MI_DELETE) msel = i; handle(A_OK);
	CHECK(mode == M_CONFIRM); snap(out, "08-confirm"); handle(A_OK);
	snprintf(p, sizeof(p), "%s/roms/snes/Abc.gb", r); CHECK(!exists(p));

	/* cut + move a folder; refuse to paste a folder into itself */
	sel_name("New folder"); handle(A_X); for (int i = 0; i < nmenu; i++) if (menu_ids[i] == MI_CUT) msel = i; handle(A_OK);
	handle(A_OK); CHECK(!strcmp(strrchr(cwd, '/'), "/New folder"));
	handle(A_X); for (int i = 0; i < nmenu; i++) if (menu_ids[i] == MI_PASTE) msel = i; handle(A_OK);
	CHECK(mode == M_NOTICE); handle(A_OK); CHECK(nclip == 1);
	handle(A_BACK);

	/* viewer + properties */
	cwd[0] = 0; dsel = 1; handle(A_OK); CHECK(in_galla(cwd));
	sel_name("cmdline.txt"); handle(A_OK); CHECK(mode == M_VIEW && nvl == 2); snap(out, "09-viewer"); handle(A_BACK);
	sel_name("Image"); handle(A_X); for (int i = 0; i < nmenu; i++) if (menu_ids[i] == MI_INFO) msel = i; handle(A_OK);
	CHECK(mode == M_INFO); snap(out, "10-info"); handle(A_OK);

	/* writing to GALLA asks first */
	handle(A_X); for (int i = 0; i < nmenu; i++) if (menu_ids[i] == MI_DELETE) msel = i; handle(A_OK);
	CHECK(mode == M_CONFIRM && cf_what == C_UNLOCK); snap(out, "11-unlock"); handle(A_BACK);
	CHECK(mode == M_BROWSE && !gal_rw);

	/* ---- zip viewer: browse, view, properties, extract ---- */
	snprintf(p, sizeof(p), "%s/test.zip", r);
	snprintf(cmd, sizeof(cmd), "%s/corrupt.zip", r);
	make_test_zip(p, cmd);
	snprintf(cmd, sizeof(cmd), "cd '%s' && echo 'not a zip' > bad.zip && head -c 600 test.zip > cut.zip && cp test.zip '%s/test.zip'", r, g);
	if (system(cmd)) return 1;
	cwd[0] = 0; dsel = 0; handle(A_OK); CHECK(!strcmp(cwd, r));
	sel_name("bad.zip"); handle(A_OK); CHECK(mode == M_NOTICE && !in_zip); handle(A_OK);
	sel_name("cut.zip"); handle(A_OK); CHECK(mode == M_NOTICE && !in_zip); handle(A_OK);
	sel_name("test.zip"); handle(A_X); pick(MI_UNZIP);
	{ int have = 0; for (int i = 0; i < nmenu; i++) have |= menu_ids[i] == MI_UNZIP; CHECK(have); }
	handle(A_BACK);
	handle(A_OK); CHECK(in_zip && mode == M_ZIP);
	CHECK(nzent == 8);                                                    /* dos, empty, roms + 5 files; evil and abs hidden */
	CHECK(zent[0].dir && !strcmp(zent[0].name, "dos") && !strcmp(zent[1].name, "empty") && !strcmp(zent[2].name, "roms"));
	snap(out, "12-zip");
	zsel_name("readme.txt"); handle(A_OK); CHECK(mode == M_VIEW && nvl == 1); snap(out, "13-zip-view");
	handle(A_BACK); CHECK(mode == M_ZIP);
	zsel_name("big.log"); handle(A_OK); CHECK(mode == M_VIEW && vsize == 600000 && strlen(vbuf) == 512 * 1024); handle(A_BACK);
	zsel_name("stored.bin"); handle(A_OK); CHECK(mode == M_INFO); snap(out, "14-zip-info"); handle(A_OK); CHECK(mode == M_ZIP);
	zsel_name("roms"); handle(A_OK); CHECK(!strcmp(zcwd, "roms/") && nzent == 1 && zent[0].dir);
	handle(A_OK); CHECK(!strcmp(zcwd, "roms/gb/") && nzent == 2); snap(out, "15-zip-sub");
	handle(A_BACK); CHECK(!strcmp(zcwd, "roms/") && !strcmp(zent[zsel].name, "gb"));
	handle(A_BACK); CHECK(!zcwd[0] && in_zip && !strcmp(zent[zsel].name, "roms"));

	/* extract the marked entries (a folder brings its contents) */
	zsel_name("roms"); handle(A_Y); zsel_name("readme.txt"); handle(A_Y);
	handle(A_X); CHECK(mode == M_MENU); snap(out, "16-zip-menu");
	pick(MI_ZSEL); handle(A_OK);
	CHECK(mode == M_ZIP);
	snprintf(p, sizeof(p), "%s/test/readme.txt", r); CHECK(fsize(p) == 15);
	snprintf(p, sizeof(p), "%s/test/roms/gb/Tetris.gb", r); CHECK(fsize(p) == 100000);
	snprintf(p, sizeof(p), "%s/test/roms/gb/notes.txt", r); CHECK(fsize(p) == 6);
	snprintf(p, sizeof(p), "%s/test/big.log", r); CHECK(!exists(p));
	CHECK(!zent[0].mark && !zent[1].mark);

	/* extract everything: new folder, unsafe names stay out, odd names are cleaned */
	handle(A_X); pick(MI_ZALL); handle(A_OK);
	CHECK(mode == M_NOTICE);                                               /* evil.txt and abs.txt were skipped: the user is told */
	handle(A_OK); CHECK(mode == M_ZIP);
	snprintf(p, sizeof(p), "%s/test (copy)/big.log", r); CHECK(fsize(p) == 600000);
	snprintf(p, sizeof(p), "%s/test (copy)/dos/win.txt", r); CHECK(fsize(p) == 8);
	snprintf(p, sizeof(p), "%s/test (copy)/bad_name_.txt", r); CHECK(exists(p));
	snprintf(p, sizeof(p), "%s/test (copy)/caf\xc3\xa9.txt", r); CHECK(fsize(p) == 5);
	snprintf(p, sizeof(p), "%s/test (copy)/stored.bin", r); CHECK(fsize(p) == 1000);
	snprintf(p, sizeof(p), "%s/test (copy)/empty", r); CHECK(exists(p));
	snprintf(p, sizeof(p), "%s/evil.txt", r); CHECK(!exists(p));
	CHECK(!exists("/abs.txt"));
	zsel_name("readme.txt"); handle(A_X); pick(MI_INFO); handle(A_OK); CHECK(mode == M_INFO && ninfo >= 6); handle(A_OK);
	handle(A_X); pick(MI_SORT); handle(A_OK); CHECK(opt_sort == 1); handle(A_X); pick(MI_SORT); handle(A_OK); handle(A_X); pick(MI_SORT); handle(A_OK); CHECK(opt_sort == 0);
	handle(A_BACK); CHECK(!in_zip && mode == M_BROWSE);

	/* Extract here from the browser */
	sel_name("test.zip"); handle(A_X); pick(MI_UNZIP); handle(A_OK);
	snprintf(p, sizeof(p), "%s/test (copy 2)/roms/gb/Tetris.gb", r); CHECK(fsize(p) == 100000);
	CHECK(mode == M_NOTICE); handle(A_OK);                                /* the two unsafe names were skipped */
	CHECK(!in_zip && mode == M_BROWSE && !strcmp(ent[sel].name, "test (copy 2)"));

	/* a damaged entry is reported, the rest still comes out */
	sel_name("corrupt.zip"); handle(A_OK); CHECK(in_zip);
	handle(A_X); pick(MI_ZALL); handle(A_OK);
	CHECK(mode == M_NOTICE); snap(out, "17-zip-problems"); handle(A_OK);
	snprintf(p, sizeof(p), "%s/corrupt/readme.txt", r); CHECK(!exists(p));
	snprintf(p, sizeof(p), "%s/corrupt/big.log", r); CHECK(fsize(p) == 600000);
	handle(A_BACK); CHECK(!in_zip);

	/* a zip on GALLA asks before extracting */
	cwd[0] = 0; dsel = 1; handle(A_OK); CHECK(in_galla(cwd));
	sel_name("test.zip"); handle(A_OK); CHECK(in_zip);
	handle(A_X); pick(MI_ZALL); handle(A_OK);
	CHECK(mode == M_CONFIRM && cf_what == C_UNLOCK); handle(A_BACK); CHECK(mode == M_ZIP && !gal_rw);
	handle(A_BACK); CHECK(!in_zip && mode == M_BROWSE);
	printf(fails ? "%d FAILED\n" : "all checks passed\n", fails);
	return fails != 0;
}
#endif
