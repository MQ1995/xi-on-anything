/*
 * Map Window: the game's map (Main menu > Map) in a box over the world, not
 * across the whole screen.
 *
 * The map is a picture the game draws across the interface. Its window keeps
 * a pan, the pan's limits, a cursor, the cursor's limits and a scale, all
 * worked out from the interface's whole area. The box keeps the game's own
 * map: the limits are worked out again for the box, the scale is made the
 * box's, and the map's draws are clipped to it (d3d8_map_clip). So the game
 * still does the map's markers, its zoom and its glides.
 *
 * The wheel over the box zooms the map, a left drag moves it
 * (user32_map_input). With the map in the box you walk and turn the camera,
 * and your marker on the map moves with you.
 *
 * The map window's layout is the PC client's YkWndImage. VanaCore's
 * src/core/mapwin.cpp (CatsAndBoats/VanaCore) found the layout and the
 * functions used here.
 */
#include "mapbox.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "addons/host.h"
#include "addons/xi.h"
#include "gfx.h"
#include "gthread.h"
#include "runtime.h"
#include "../runtime/portable/winapi/d3d8.h"
#include "../runtime/portable/winapi/user32.h"

#ifdef MAPBOX

/* YkWndImage */
#define M_STAT 0x14 /* u16 */
#define M_PLAYER 0x20 /* s16 x, y: you, in map units */
#define M_CURSOR 0x1c /* s16 x, y */
#define M_PAN 0x24
#define M_TARGET 0x2c /* a glide's */
#define M_PAN_LIMITS 0x34 /* min x, min y, max x, max y */
#define M_CURSOR_LIMITS 0x44
#define M_OFFSET 0x54 /* s16 x, y */
#define M_SCALE 0x58
#define M_SCALE_TO 0x5c
#define M_SCALE_MIN 0x60
#define M_SCALE_MAX 0x64
#define M_SCALE_OPEN 0x68
#define M_GLIDE_OFFSET 0x6c /* s16 x, y */
#define M_MARGIN_A 0x7c /* s16 x, y */
#define M_MARGIN_B 0x80
#define M_PICTURES 0x8c /* the first picture: s16 left, right, top, bottom */
#define M_BOUNDS 0x20
#define M_YOU_MARKS 0x98
#define M_YOU_MARKER 0x674
#define M_CTRL 0x08
#define CTRL_CURSOR_SHOWN 0x62
#define STAT_GLIDING 0x08
#define VTABLE_DRAW 4

/* the keys */
#define KEYS_WALK 0x18 /* walking and the camera */
#define KEYS_ANY 0xffffu /* the level with no menu open */

#define CURSOR_INSET 0.05f /* past it, the map scrolls */
#define SHOWN_NS 250000000ull
#define FINISH_RATE 0.3f
#define FINISH_NEAR 0.25f
#define GAME_MIDDLE_X (200.0f / 512.0f)
#define HINT_MODE 207 /* the chat mode of the host's own lines */

struct box {
	float x, y, w, h; /* the box, in the interface's units */
	float aw, ah; /* the whole interface */
};

static struct {
	int on;
	/* the box's place: 0 at the left (top) edge, 1 at the right (bottom) */
	float x, y;
	float size; /* its side, a fraction of the interface's height */
	float aw, ah; /* the interface, as the map's last draw had it */
	uint32_t obj; /* the map the scales were made the box's on */
	float min_left, open_left, ratio;
	int left_set;
	uint32_t limits_obj;
	float limits_aw, limits_ah;
	uint64_t shown_until;
	int was_gliding, finishing;
	float seen_x, seen_y;
	int hinted; /* the hint shown, once a run */
} g_mb = { .x = 0.5f, .y = 0.5f, .size = 0.7f, .ratio = 1.0f };

static float rdf(uint32_t a)
{
	uint32_t v = rd32(a);
	float f;

	memcpy(&f, &v, 4);
	return f;
}

static void wrf(uint32_t a, float f)
{
	uint32_t v;

	memcpy(&v, &f, 4);
	wr32(a, v);
}

static uint32_t f2u(float f)
{
	uint32_t v;

	memcpy(&v, &f, 4);
	return v;
}

static float rds(uint32_t a)
{
	return (float)(int16_t)rd16(a);
}

static float clampf(float v, float lo, float hi)
{
	return v < lo ? lo : v > hi ? hi : v;
}

/* The zone map: a YkWndImage whose draw (its vtable's slot 4) is the map's. */
static int zone_map(uint32_t self)
{
	uint32_t vt;

	if (self < 0x10000u)
		return 0;
	vt = rd32(self);
	return vt >= 0x10000u && rd32(vt + 4 * VTABLE_DRAW) == FFXI_MAP_DRAW;
}

static int box(struct box *b)
{
	float side;

	b->aw = g_mb.aw;
	b->ah = g_mb.ah;
	if (!(b->aw > 0) || !(b->ah > 0))
		return 0;
	side = roundf(b->ah * g_mb.size);
	side = clampf(side, 64.0f, b->aw < b->ah ? b->aw : b->ah);
	b->w = side;
	b->h = side;
	b->x = roundf((b->aw - side) * g_mb.x);
	b->y = roundf((b->ah - side) * g_mb.y);
	return 1;
}

/* The box's scale over the game's: the game's fills the interface's width. */
static float wanted(void)
{
	struct box b;

	return box(&b) ? b.w / b.aw : 1.0f;
}

/* The first picture's size with its margins, and where it starts. */
static int content(uint32_t self, float *x, float *y, float *w, float *h)
{
	uint32_t pics = rd32(self + M_PICTURES), p;
	float mx, my;

	if (pics < 0x10000u || rd32(pics) < 0x10000u)
		return 0;
	p = rd32(pics) + M_BOUNDS;
	mx = rds(self + M_MARGIN_A) + rds(self + M_MARGIN_B);
	my = rds(self + M_MARGIN_A + 2) + rds(self + M_MARGIN_B + 2);
	*w = rds(p + 2) - rds(p) + 2 * mx;
	*h = rds(p + 6) - rds(p + 4) + 2 * my;
	*x = rds(self + M_OFFSET) - mx;
	*y = rds(self + M_OFFSET + 2) - my;
	return *w > 0 && *h > 0;
}

/*
 * The zoom's range, the opening scale and the scale, made the box's. The game
 * sets them from the interface's width when it loads a map, so a value other
 * than the one left here is the game's.
 */
static void rescale(uint32_t self, float want)
{
	float lo = rdf(self + M_SCALE_MIN), hi = rdf(self + M_SCALE_MAX);
	float open = rdf(self + M_SCALE_OPEN), scale = rdf(self + M_SCALE);
	float to = rdf(self + M_SCALE_TO);
	float change;

	if (self != g_mb.obj) {
		g_mb.obj = self;
		g_mb.left_set = 0;
		g_mb.ratio = 1.0f;
	}
	change = want / g_mb.ratio;
	if (!g_mb.left_set || lo != g_mb.min_left) {
		lo *= want;
		hi *= want;
	} else if (change != 1.0f) {
		lo *= change;
		hi *= change;
	}
	if (!g_mb.left_set || open != g_mb.open_left) {
		open *= want;
		scale *= want;
	} else if (change != 1.0f) {
		open *= change;
		scale *= change;
		to *= change;
	}
	if (lo > 0 && hi >= lo)
		scale = clampf(scale, lo, hi);
	wrf(self + M_SCALE_MIN, lo);
	wrf(self + M_SCALE_MAX, hi);
	wrf(self + M_SCALE_OPEN, open);
	wrf(self + M_SCALE, scale);
	wrf(self + M_SCALE_TO, to);
	g_mb.min_left = lo;
	g_mb.open_left = open;
	g_mb.ratio = want;
	g_mb.left_set = 1;
}

static void cursor_limits(uint32_t self, const struct box *b)
{
	wrf(self + M_CURSOR_LIMITS, b->x + b->w * CURSOR_INSET);
	wrf(self + M_CURSOR_LIMITS + 4, b->y + b->h * CURSOR_INSET);
	wrf(self + M_CURSOR_LIMITS + 8, b->x + b->w * (1 - CURSOR_INSET));
	wrf(self + M_CURSOR_LIMITS + 12, b->y + b->h * (1 - CURSOR_INSET));
}

/*
 * One axis of the pan's limits. The map scrolls inside the box, or sits in
 * its middle when it is smaller.
 */
static void axis_limits(float scale, float start, float size, float place,
			float box, uint32_t lo, uint32_t hi)
{
	float v;

	if (size * scale > box) {
		wrf(lo, start - place / scale);
		wrf(hi, start + size - box / scale - place / scale);
		return;
	}
	v = start - (place + (box - size * scale) * 0.5f) / scale;
	wrf(lo, v);
	wrf(hi, v);
}

static void box_limits(uint32_t self, const struct box *b)
{
	float x, y, w, h, scale = rdf(self + M_SCALE);

	if (!(scale > 0) || !content(self, &x, &y, &w, &h))
		return;
	axis_limits(scale, x, w, b->x, b->w, self + M_PAN_LIMITS,
		    self + M_PAN_LIMITS + 8);
	axis_limits(scale, y, h, b->y, b->h, self + M_PAN_LIMITS + 4,
		    self + M_PAN_LIMITS + 12);
	cursor_limits(self, b);
}

/* The game's CalcLimit: the pan's and the cursor's limits, the box's here. */
static void wrap_limits(Guest *g)
{
	uint32_t self = g->ecx;
	int mine = g_mb.on && zone_map(self);
	struct box b;

	if (mine)
		rescale(self, wanted());
	rt_orig_map_limits(g);
	if (mine && box(&b)) {
		box_limits(self, &b);
		g_mb.limits_obj = self;
		g_mb.limits_aw = b.aw;
		g_mb.limits_ah = b.ah;
	}
}

/*
 * The limits worked out again when the interface changed size or they are
 * not known yet, and the pan brought inside them.
 */
static void reapply(uint32_t self)
{
	if (self == g_mb.limits_obj && g_mb.limits_aw == g_mb.aw &&
	    g_mb.limits_ah == g_mb.ah)
		return;
	guest_thiscall(FFXI_WRAP_MAP_LIMITS, self, 0, NULL);
	for (int i = 0; i < 2; ++i) {
		float lo = rdf(self + M_PAN_LIMITS + 4 * i);
		float hi = rdf(self + M_PAN_LIMITS + 8 + 4 * i);
		uint32_t at = self + M_PAN + 4 * i;

		wrf(at, clampf(rdf(at), lo, hi > lo ? hi : lo));
	}
}

static float shown_middle(const struct box *b, int i, uint32_t self)
{
	float lo = rdf(self + M_CURSOR_LIMITS + 4 * i);
	float hi = rdf(self + M_CURSOR_LIMITS + 8 + 4 * i);
	float mid = i ? b->y + b->h * 0.5f : b->x + b->w * 0.5f;

	return roundf(clampf(mid, lo, hi > lo ? hi : lo));
}

/*
 * Just opened: the cursor goes in the box's middle, and the game's glide
 * brings you under it.
 */
static void center(uint32_t self, const struct box *b)
{
	uint32_t args[2];

	wr16(self + M_CURSOR, (uint16_t)(int16_t)shown_middle(b, 0, self));
	wr16(self + M_CURSOR + 2, (uint16_t)(int16_t)shown_middle(b, 1, self));
	if (rd16(self + M_STAT) & STAT_GLIDING)
		return;
	args[0] = f2u(rds(self + M_PLAYER));
	args[1] = f2u(rds(self + M_PLAYER + 2));
	guest_thiscall(FFXI_MAP_GLIDE, self, 2, args);
}

/*
 * The cursor kept in the box. The game puts it in the middle of the whole
 * interface (the map's open, its reset), and its glides bring their point to
 * the cursor: one left there would end against the box's edge.
 */
static void keep_cursor(uint32_t self, const struct box *b)
{
	float x = rds(self + M_CURSOR), y = rds(self + M_CURSOR + 2);
	float l0 = rdf(self + M_CURSOR_LIMITS);
	float t0 = rdf(self + M_CURSOR_LIMITS + 4);
	float r0 = rdf(self + M_CURSOR_LIMITS + 8);
	float b0 = rdf(self + M_CURSOR_LIMITS + 12);
	float mx = shown_middle(b, 0, self), my = shown_middle(b, 1, self);
	int inside = x >= l0 && x <= (r0 > l0 ? r0 : l0) && y >= t0 &&
		     y <= (b0 > t0 ? b0 : t0);
	int games = fabsf(x - b->aw * GAME_MIDDLE_X) <= 1.0f &&
		    fabsf(y - b->ah * 0.5f) <= 1.0f;

	if ((inside && !games) || (x == mx && y == my))
		return;
	wr16(self + M_CURSOR, (uint16_t)(int16_t)mx);
	wr16(self + M_CURSOR + 2, (uint16_t)(int16_t)my);
}

/*
 * A new glide. The game adds the picture's margin to its target, which in
 * the box leaves the point off the middle, so the margin is taken off again.
 */
static void new_glide(uint32_t self)
{
	float tx = rdf(self + M_TARGET), ty = rdf(self + M_TARGET + 4);
	int fresh = tx != g_mb.seen_x || ty != g_mb.seen_y;

	if (fresh && (rd16(self + M_STAT) & STAT_GLIDING)) {
		tx -= rds(self + M_MARGIN_A);
		ty -= rds(self + M_MARGIN_A + 2);
		wrf(self + M_TARGET, tx);
		wrf(self + M_TARGET + 4, ty);
	}
	g_mb.seen_x = tx;
	g_mb.seen_y = ty;
}

/*
 * The game's glide stops near its target, short of the box's middle. The
 * rest is eased out here.
 */
static void finish_glide(uint32_t self)
{
	float scale = rdf(self + M_SCALE);
	int there = 1;

	if (rd16(self + M_STAT) & STAT_GLIDING) {
		g_mb.was_gliding = 1;
		g_mb.finishing = 0;
		return;
	}
	if (g_mb.was_gliding) {
		g_mb.was_gliding = 0;
		g_mb.finishing = 1;
	}
	if (!g_mb.finishing || !(scale > 0))
		return;
	for (int i = 0; i < 2; ++i) {
		float lo = rdf(self + M_PAN_LIMITS + 4 * i);
		float hi = rdf(self + M_PAN_LIMITS + 8 + 4 * i);
		float under = rds(self + M_CURSOR + 2 * i) / scale + 0.5f +
			      rds(self + M_GLIDE_OFFSET + 2 * i);
		float want = clampf(rdf(self + M_TARGET + 4 * i) - under, lo,
				    hi > lo ? hi : lo);
		uint32_t at = self + M_PAN + 4 * i;
		float left = want - rdf(at);

		if (fabsf(left) <= FINISH_NEAR) {
			wrf(at, want);
		} else {
			wrf(at, rdf(at) + left * FINISH_RATE);
			there = 0;
		}
	}
	if (there)
		g_mb.finishing = 0;
}

void (*mapbox_placed)(void);

/* Shift: a drag moves the box, the wheel sizes it. Both are kept at once. */
static void place(const struct box *b, const struct user32_map_input *in)
{
	float fw = b->aw - b->w, fh = b->ah - b->h;
	float x = g_mb.x, y = g_mb.y, size = g_mb.size;

	if (in->mx != 0 && fw > 0)
		x = clampf(x + in->mx * b->aw / fw, 0, 1);
	if (in->my != 0 && fh > 0)
		y = clampf(y + in->my * b->ah / fh, 0, 1);
	if (in->grow != 1.0f && isfinite(in->grow))
		size = clampf(size * in->grow, 0.3f, 1.0f);
	if (x != g_mb.x || y != g_mb.y || size != g_mb.size)
		mapbox_set(g_mb.on, x, y, size);
	if ((in->placed || in->grow != 1.0f) && mapbox_placed)
		mapbox_placed();
}

/*
 * The wheel and a drag since the last draw: the game's zoom, about the map's
 * cursor, and the pan. A drag stops a glide.
 */
static void mouse(uint32_t self, const struct box *b)
{
	struct user32_map_input in;
	float scale, lo, hi, d[2];
	uint16_t stat;

	user32_map_input(&in);
	place(b, &in);
	scale = rdf(self + M_SCALE);
	lo = rdf(self + M_SCALE_MIN);
	hi = rdf(self + M_SCALE_MAX);
	if (in.zoom != 1.0f && scale > 0 && lo > 0 && hi >= lo &&
	    isfinite(in.zoom)) {
		uint32_t change = f2u(scale * (in.zoom - 1.0f));

		guest_thiscall(FFXI_MAP_ZOOM, self, 1, &change);
		scale = rdf(self + M_SCALE);
	}
	if ((in.dx == 0 && in.dy == 0) || !(scale > 0))
		return;
	g_mb.was_gliding = 0;
	g_mb.finishing = 0;
	d[0] = in.dx * b->aw;
	d[1] = in.dy * b->ah;
	for (int i = 0; i < 2; ++i) {
		float plo = rdf(self + M_PAN_LIMITS + 4 * i);
		float phi = rdf(self + M_PAN_LIMITS + 8 + 4 * i);
		uint32_t at = self + M_PAN + 4 * i;

		wrf(at,
		    clampf(rdf(at) - d[i] / scale, plo, phi > plo ? phi : plo));
	}
	stat = rd16(self + M_STAT);
	if (stat & STAT_GLIDING) {
		uint32_t ctrl = rd32(self + M_CTRL);

		wr16(self + M_STAT, stat & ~STAT_GLIDING);
		if (ctrl >= 0x10000u)
			wr8(ctrl + CTRL_CURSOR_SHOWN, 1);
	}
}

static int shown(void)
{
	return g_mb.on && gfx_now_ns() < g_mb.shown_until;
}

/*
 * The map's open takes walking and the camera from the keys. They are given
 * back while it is in the box.
 */
static void let_walk(void)
{
	uint32_t level = rd32(FFXI_KEY_LEVEL);

	if (level != KEYS_ANY && (level & KEYS_WALK) != KEYS_WALK)
		wr32(FFXI_KEY_LEVEL, level | KEYS_WALK);
}

/*
 * Your marker from where you are now. The game puts it only at the open, and
 * on your own zone's map. The pan stays where it is.
 */
static void track(uint32_t self)
{
	float px, py;
	uint32_t one = 1;

	if (rd32(self + M_YOU_MARKS) != self + M_YOU_MARKER)
		return;
	px = rdf(self + M_PAN);
	py = rdf(self + M_PAN + 4);
	guest_thiscall(FFXI_MAP_SET_PLAYER, self, 1, &one);
	wrf(self + M_PAN, px);
	wrf(self + M_PAN + 4, py);
}

/* The map's picture and markers. */
static void wrap_image(Guest *g)
{
	uint32_t self = g->ecx;
	struct box b;
	int opened;

	if (!g_mb.on || !zone_map(self)) {
		rt_orig_map_image(g);
		return;
	}
	d3d8_ui_target(&g_mb.aw, &g_mb.ah);
	if (!box(&b)) {
		rt_orig_map_image(g);
		return;
	}
	opened = gfx_now_ns() >= g_mb.shown_until;
	reapply(self);
	cursor_limits(self, &b);
	if (opened && !g_mb.hinted) {
		g_mb.hinted = 1;
		xi_chat_write(
			HINT_MODE,
			"Map: Shift+drag moves the box, Shift+wheel sizes it.");
	}
	if (opened) {
		struct user32_map_input stale;

		user32_map_input(&stale);
		g_mb.was_gliding = 0;
		g_mb.finishing = 0;
		center(self, &b);
	}
	keep_cursor(self, &b);
	new_glide(self);
	mouse(self, &b);
	finish_glide(self);
	let_walk();
	track(self);
	g_mb.shown_until = gfx_now_ns() + SHOWN_NS;
	user32_set_map_box(b.x / b.aw, b.y / b.ah, (b.x + b.w) / b.aw,
			   (b.y + b.h) / b.ah);
	d3d8_map_clip(1, b.x, b.y, b.x + b.w, b.y + b.h);
	rt_orig_map_image(g);
	d3d8_map_clip(0, 0, 0, 0, 0);
}

/*
 * The map's close saves its zoom as the game's. The box's ratio is taken off
 * for it, or each open would start further out.
 */
static void wrap_close(Guest *g)
{
	uint32_t self = g->ecx;
	float kept = rdf(self + M_SCALE);
	int scaled = g_mb.on && self == g_mb.obj && g_mb.ratio > 0 &&
		     g_mb.ratio != 1.0f && zone_map(self);

	if (scaled)
		wrf(self + M_SCALE, kept / g_mb.ratio);
	rt_orig_map_close(g);
	if (scaled)
		wrf(self + M_SCALE, kept);
}

/* The map's scrolling keys read nothing while it is in the box: they walk. */
static void wrap_analog_key(Guest *g)
{
	uint32_t ret = rd32(g->esp), level;

	if ((ret != FFXI_MAP_PAN_KEY_X && ret != FFXI_MAP_PAN_KEY_Y) ||
	    !shown()) {
		rt_orig_analog_key(g);
		return;
	}
	level = rd32(FFXI_KEY_LEVEL);
	wr32(FFXI_KEY_LEVEL, 0); /* no key's kind in it: it reads 0 */
	rt_orig_analog_key(g);
	wr32(FFXI_KEY_LEVEL, level);
}

/* M, as in Ashita's bind that opens the map, closes it, but not in the chat. */
static int closer(int scancode, int mods)
{
	if (scancode != SDL_SCANCODE_M ||
	    (mods &
	     (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI | SDL_KMOD_SHIFT)) ||
	    !shown())
		return 0;
	return !xi_chat_typing();
}

void mapbox_set(int on, float x, float y, float size)
{
	g_mb.on = on;
	g_mb.size = clampf(size, 0.3f, 1.0f);
	g_mb.x = clampf(x, 0, 1);
	g_mb.y = clampf(y, 0, 1);
	g_mb.limits_obj = 0; /* worked out again at the next draw */
}

void mapbox_get(int *on, float *x, float *y, float *size)
{
	*on = g_mb.on;
	*x = g_mb.x;
	*y = g_mb.y;
	*size = g_mb.size;
}

void mapbox_setup(void)
{
	rt_wrap_map_image = wrap_image;
	rt_wrap_map_limits = wrap_limits;
	rt_wrap_map_close = wrap_close;
	rt_wrap_analog_key = wrap_analog_key;
	user32_map_closer = closer;
}

#else

void (*mapbox_placed)(void);

void mapbox_set(int on, float x, float y, float size)
{
}

void mapbox_get(int *on, float *x, float *y, float *size)
{
	*on = 0;
	*x = 0.5f;
	*y = 0.5f;
	*size = 0.7f;
}

void mapbox_setup(void)
{
}

#endif
