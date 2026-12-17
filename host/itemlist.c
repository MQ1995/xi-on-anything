/*
 * Item Lists: the game's item lists with more rows than its 10.
 *
 * The Items list and the Mog House's lists (YkWndList in the PS2 client's
 * names) draw one row per button of their window (CTkMenuCtrlData). The
 * window's menu resource lays out 10 buttons, and the window counts them:
 * that count is where the cursor stops, what the scroll bar shows and where
 * the mouse looks for a row. So a list gets more rows by its window getting
 * more buttons. They are made as the game makes its own: each a copy of the
 * last row's record one row further down. The window is then made taller
 * with the game's own resize, and the list told its new rows a page.
 *
 * The item details window, which the game puts under a list, goes beside
 * the taller list instead.
 *
 * VanaCore's src/core/itemlist.cpp (CatsAndBoats/VanaCore) found the layout
 * and the functions used here.
 */
#include "itemlist.h"

#include <string.h>

#include "addons/game.h"
#include "gthread.h"

#ifdef ITEMLIST

/* A list (YkWndList) */
#define L_WINDOW 0x08
#define L_PAGE 0x18 /* s16: rows a page */
#define L_PITCH 0x26 /* s16: a row's height */
#define L_CONTROLLER 0x5C
#define L_CONTAINER 0x64 /* 0: the inventory, else a Mog House storage */

/* A window (CTkMenuCtrlData) */
#define W_DATA 0x04 /* its menu data: the layout's name at +0x46 */
#define W_NAME 0x46
#define W_PRIMITIVE 0x0C
#define W_ELEMENTS 0x14 /* a list of nodes: +0 next, +0x10 the element */
#define W_RECT 0x3A /* s16: left, top, right, bottom */
#define W_X 0x52
#define W_Y 0x54
#define W_BUTTONS 0x58 /* s16 */
#define W_ZOOM 0x99 /* u8 */
#define W_AREA_TOP 0xBE /* s16: the top of the area it keeps clear */

/* A button (CTkDrawCtrlButton) */
#define B_TYPE 0x00 /* s16: 1 for a button */
#define B_RECORD 0x0C /* the resource's record it was made from */
#define B_TOP 0x34
#define B_BOTTOM 0x38
#define B_NUMBER 0x3A /* s16: from 1 */
#define BUTTON_SIZE 0x60

/* The window frame's sprites: one list, the item slots' boxes among them */
#define F_SPRITES 0x08 /* +4 of it: a list like the window's elements */
#define SPRITE_SIZE 0xE0
#define S_NAME 0x32
#define S_VERTICES 0x50 /* 4 of x, y, z, rhw, colour, u, v floats */
#define S_VERTEX 0x1C
#define S_RECT 0xC8 /* s16: top twice, bottom twice */

#define NODE_NEXT 0x00
#define NODE_ELEMENT 0x10

#define GAME_ROWS 10
#define MOST_ROWS 30
#define WALK_MOST 256 /* nodes walked at most */

#define GAP 2 /* units between the item details window and a list */

static const char INVENTORY[16] = "menu    inventor";
static const char STORAGE[16] = "menu    bank    ";

static int g_rows = GAME_ROWS;

static int ok(uint32_t a)
{
	return a >= 0x10000u;
}

static int16_t s16(uint32_t a)
{
	return (int16_t)rd16(a);
}

/* Which list window ctrl is: 1 the inventory's, 2 a storage's, 0 neither. */
static int kind(uint32_t ctrl)
{
	uint32_t data = xi_game_rd32(ctrl + W_DATA);
	char name[16];

	if (!ok(data) || !xi_game_rd(data + W_NAME, name, sizeof(name)))
		return 0;
	if (!memcmp(name, INVENTORY, sizeof(name)))
		return 1;
	if (!memcmp(name, STORAGE, sizeof(name)))
		return 2;
	return 0;
}

/*
 * The right edge of the open lists given more rows that reach below y, or
 * 0 if none. A window can be torn down while its node is still linked, so
 * every read here is checked.
 */
static int lists_right(int y)
{
	uint32_t node = xi_game_rd32(FFXI_UI_WINDOWS), ctrl;
	int right = 0, r;

	for (int n = 0; ok(node) && n < WALK_MOST; n++) {
		ctrl = xi_game_rd32(node + NODE_ELEMENT);
		node = xi_game_rd32(node + NODE_NEXT);
		if (!ok(ctrl) || !kind(ctrl) ||
		    (int16_t)xi_game_rd16(ctrl + W_BUTTONS) <= GAME_ROWS ||
		    (int16_t)xi_game_rd16(ctrl + W_RECT + 6) <= y)
			continue;
		r = (int16_t)xi_game_rd16(ctrl + W_RECT + 4);
		if (r > right)
			right = r;
	}
	return right;
}

static uint32_t info_window(void)
{
	uint32_t info = rd32(FFXI_ITEM_INFO);

	return ok(info) ? rd32(info + L_WINDOW) : 0;
}

/* The item details window, if it is open, placed again through the wrap. */
static void move_info(void)
{
	uint32_t ctrl = info_window(), a[2];

	if (!ok(ctrl) || !ok(rd32(ctrl + W_PRIMITIVE)))
		return;
	a[0] = (uint32_t)(int32_t)s16(ctrl + W_X);
	a[1] = (uint32_t)(int32_t)s16(ctrl + W_Y);
	guest_thiscall(FFXI_WRAP_LIST_REPOSITION, ctrl, 2, a);
}

static uint32_t game_new(uint32_t size)
{
	uint32_t a[1] = { size };

	return guest_call(FFXI_GAME_NEW, 1, a);
}

static const char ITEM_SLOT[16] = "menu    itemslot";

static float rdf(uint32_t a)
{
	uint32_t u = rd32(a);
	float f;

	memcpy(&f, &u, 4);
	return f;
}

static void wrf(uint32_t a, float f)
{
	uint32_t u;

	memcpy(&u, &f, 4);
	wr32(a, u);
}

/*
 * The empty box drawn under each row is a sprite of the window's frame,
 * made from the layout for the game's rows. The frame is kept from one
 * opening to the next, so the boxes given to rows after the tenth stay
 * in it: they are made once, then placed again at each opening.
 * Boxes past the rows are given no height.
 */
static void set_slots(uint32_t ctrl, int rows)
{
	uint32_t node = rd32(ctrl + W_ELEMENTS), frame = 0, list, el;
	uint32_t slot[MOST_ROWS], tenth, ninth, box, a[1];
	int count = 0, di, top, step;
	char name[16];
	float dy, y;

	for (int n = 0; ok(node) && n < WALK_MOST && !frame; n++) {
		el = rd32(node + NODE_ELEMENT);
		node = rd32(node + NODE_NEXT);
		if (ok(el) && s16(el + B_TYPE) == 0)
			frame = el;
	}
	if (!frame || !ok(rd32(frame + F_SPRITES)))
		return;
	list = rd32(frame + F_SPRITES) + 4;
	node = rd32(list);
	for (int n = 0; ok(node) && n < WALK_MOST && count < MOST_ROWS; n++) {
		el = rd32(node + NODE_ELEMENT);
		node = rd32(node + NODE_NEXT);
		if (ok(el) && xi_game_rd(el + S_NAME, name, sizeof(name)) &&
		    !memcmp(name, ITEM_SLOT, sizeof(name)))
			slot[count++] = el;
	}
	if (count < GAME_ROWS)
		return;
	tenth = slot[GAME_ROWS - 1];
	ninth = slot[GAME_ROWS - 2];
	dy = rdf(tenth + S_VERTICES + 4) - rdf(ninth + S_VERTICES + 4);
	di = s16(tenth + S_RECT) - s16(ninth + S_RECT);
	while (count < rows) {
		box = game_new(SPRITE_SIZE);
		if (!ok(box))
			break;
		for (int b = 0; b < SPRITE_SIZE; b += 4)
			wr32(box + b, rd32(tenth + b));
		a[0] = box;
		guest_thiscall(FFXI_LIST_ADD_TAIL, list, 1, a);
		slot[count++] = box;
	}
	for (int i = GAME_ROWS; i < count; i++) {
		step = i + 1 - GAME_ROWS;
		for (int v = 0; v < 4; v++) {
			y = rdf(tenth + S_VERTICES + v * S_VERTEX + 4);
			if (i >= rows)
				y = rdf(tenth + S_VERTICES + 4);
			wrf(slot[i] + S_VERTICES + v * S_VERTEX + 4,
			    y + dy * step);
		}
		for (int b = 0; b < 8; b += 2) {
			top = s16(tenth + S_RECT + (i >= rows ? 0 : b));
			wr16(slot[i] + S_RECT + b, (uint16_t)(top + di * step));
		}
	}
}

/*
 * Buttons after the last, last, numbered on to rows: each a copy of its
 * record pitch further down. Returns how many were made.
 */
static int add_rows(uint32_t ctrl, uint32_t last, int pitch, int rows)
{
	uint32_t record = rd32(last + B_RECORD), button, a[3];
	int number = s16(last + B_NUMBER), top = s16(last + B_TOP);
	int bottom = s16(last + B_BOTTOM), added = 0;
	uint32_t x = (uint32_t)(int32_t)s16(ctrl + W_X);
	uint32_t y = (uint32_t)(int32_t)s16(ctrl + W_Y);
	uint32_t zoom = rd8(ctrl + W_ZOOM);

	if (!ok(record))
		return 0;
	for (int i = 1; number + i <= rows; i++) {
		button = game_new(BUTTON_SIZE);
		if (!ok(button))
			break;
		a[0] = ctrl;
		if (!guest_thiscall(FFXI_BUTTON_CTOR, button, 1, a))
			break;
		a[0] = record;
		guest_thiscall(FFXI_BUTTON_RESOURCE, button, 1, a);
		wr16(button + B_TOP, (uint16_t)(top + pitch * i));
		wr16(button + B_BOTTOM, (uint16_t)(bottom + pitch * i));
		wr16(button + B_NUMBER, (uint16_t)(number + i));
		a[0] = x;
		a[1] = y;
		a[2] = zoom;
		guest_thiscall(FFXI_BUTTON_LOCATE, button, 3, a);
		a[0] = zoom;
		guest_thiscall(FFXI_BUTTON_SHAPE, button, 1, a);
		a[0] = button;
		guest_thiscall(FFXI_LIST_ADD_TAIL, ctrl + W_ELEMENTS, 1, a);
		wr16(ctrl + W_BUTTONS, (uint16_t)(s16(ctrl + W_BUTTONS) + 1));
		added++;
	}
	return added;
}

/*
 * The list self in its window ctrl given more rows. Only a window with
 * the game's 10 buttons, numbered 1 to 10: one given rows keeps them.
 */
static void extend(uint32_t self, uint32_t ctrl, int rows)
{
	uint32_t node = rd32(ctrl + W_ELEMENTS), el, first = 0, second = 0;
	uint32_t last = 0, a[7];
	int buttons = 0, most = 0, number, pitch, added;
	int16_t l, t, r, b;

	for (int n = 0; ok(node) && n < WALK_MOST; n++) {
		el = rd32(node + NODE_ELEMENT);
		node = rd32(node + NODE_NEXT);
		if (!ok(el) || s16(el + B_TYPE) != 1)
			continue;
		number = s16(el + B_NUMBER);
		if (number == 1)
			first = el;
		else if (number == 2)
			second = el;
		if (number > most) {
			most = number;
			last = el;
		}
		buttons++;
	}
	if (!last || !first || !second || most != buttons ||
	    buttons != GAME_ROWS)
		return;
	if (buttons >= rows) {
		set_slots(ctrl, GAME_ROWS); /* boxes left from more rows */
		return;
	}
	pitch = s16(second + B_TOP) - s16(first + B_TOP);
	if (pitch <= 0)
		pitch = s16(self + L_PITCH);
	if (pitch <= 0 || pitch > 100)
		return;
	added = add_rows(ctrl, last, pitch, rows);
	if (!added)
		return;
	l = s16(ctrl + W_RECT);
	t = s16(ctrl + W_RECT + 2);
	r = s16(ctrl + W_RECT + 4);
	b = s16(ctrl + W_RECT + 6);
	a[0] = (uint32_t)(int32_t)l;
	a[1] = (uint32_t)(int32_t)t;
	a[2] = (uint32_t)(r - l);
	a[3] = (uint32_t)(b - t + pitch * added);
	a[4] = 1; /* the size kept in its frame */
	a[5] = 0;
	a[6] = 0;
	guest_thiscall(FFXI_LIST_RESIZE, ctrl, 7, a);
	set_slots(ctrl, most + added);
	a[0] = (uint32_t)(most + added);
	guest_thiscall(FFXI_WRAP_LIST_SET_LINE, self, 1, a);
	guest_thiscall(FFXI_LIST_CLIP, self, 0, NULL);
	move_info();
}

/*
 * A window with more rows comes back when a list opens while its last
 * window is still closing: the game reuses it, with its buttons. Its list
 * is given its rows again.
 */
static void keep_rows(uint32_t self, uint32_t ctrl)
{
	int16_t buttons = s16(ctrl + W_BUTTONS);
	uint32_t a[1];

	if (buttons > GAME_ROWS && s16(self + L_PAGE) != buttons) {
		a[0] = (uint32_t)buttons;
		guest_thiscall(FFXI_WRAP_LIST_SET_LINE, self, 1, a);
		guest_thiscall(FFXI_LIST_CLIP, self, 0, NULL);
	}
}

/*
 * Every list, once its window is made. The Items menu's and the Mog
 * House's inventory lists, and the storages' lists, get their rows. Others
 * on the same window (a trade's, the action menu's Items...) keep 10.
 */
static void wrap_init(Guest *g)
{
	uint32_t self = g->ecx, ctrl = rd32(self + L_WINDOW), by;
	int k = ok(ctrl) ? kind(ctrl) : 0, rows = GAME_ROWS;

	if (k == 2) {
		rows = g_rows;
	} else if (k == 1) {
		by = rd32(self + L_CONTROLLER);
		if (ok(by) && (by == rd32(FFXI_ITEM_CTRL_LIST) ||
			       by == rd32(FFXI_ITEM_CTRL_MOVE) ||
			       rd32(self + L_CONTAINER)))
			rows = g_rows;
	}
	if (k)
		extend(self, ctrl, rows);
	if (k)
		keep_rows(self, ctrl);
	rt_orig_list_init(g);
}

/* The game gives a list 10 rows a page as it opens: a taller one keeps its. */
static void wrap_set_line(Guest *g)
{
	uint32_t self = g->ecx, ctrl = rd32(self + L_WINDOW);
	int16_t rows = (int16_t)rd32(g->esp + 4), buttons;

	if (rows == GAME_ROWS && ok(ctrl) && kind(ctrl)) {
		buttons = s16(ctrl + W_BUTTONS);
		if (buttons > GAME_ROWS)
			wr32(g->esp + 4, (uint32_t)buttons);
	}
	rt_orig_list_set_line(g);
}

/*
 * A window's move. The game keeps the item details window under the
 * list, just over the chat. A taller list reaches down there, so the
 * window goes beside it instead, at the height the game picked.
 */
static void wrap_reposition(Guest *g)
{
	uint32_t ctrl = g->ecx;
	int16_t x = (int16_t)rd32(g->esp + 4), y = (int16_t)rd32(g->esp + 8);
	int right;

	if (ctrl == info_window()) {
		right = lists_right(y);
		if (right && x < right)
			wr32(g->esp + 4, (uint32_t)(right + GAP));
	}
	rt_orig_list_reposition(g);
}

/* The open list window with more rows whose menu data is data, or 0. */
static uint32_t extended(uint32_t data)
{
	uint32_t node = xi_game_rd32(FFXI_UI_WINDOWS), ctrl;

	for (int n = 0; ok(node) && n < WALK_MOST; n++) {
		ctrl = xi_game_rd32(node + NODE_ELEMENT);
		node = xi_game_rd32(node + NODE_NEXT);
		if (ok(ctrl) && xi_game_rd32(ctrl + W_DATA) == data &&
		    kind(ctrl) &&
		    (int16_t)xi_game_rd16(ctrl + W_BUTTONS) > GAME_ROWS)
			return ctrl;
	}
	return 0;
}

static int g_asking;

/* The game's own jump from cursor for key. */
static int16_t game_jump(uint32_t data, int cursor, int key)
{
	uint32_t a[2] = { (uint32_t)cursor, (uint32_t)key };
	uint32_t r;

	g_asking = 1;
	r = guest_thiscall(FFXI_WRAP_LIST_JUMP, data, 2, a);
	g_asking = 0;
	return (int16_t)r;
}

/*
 * Where a key takes the cursor from a row. The menu resource's jumps stop
 * at the game's tenth row, so Down and Up step through the rows after it.
 * Which key is which comes from the game's jumps for row 2.
 */
static void wrap_jump(Guest *g)
{
	uint32_t data = g->ecx;
	int cursor = (int16_t)rt_arg(g, 0), key = (int16_t)rt_arg(g, 1);
	uint32_t ctrl = g_asking ? 0 : extended(data);
	int rows, probe, to;

	if (!ctrl) {
		rt_orig_list_jump(g);
		return;
	}
	rows = (int16_t)xi_game_rd16(ctrl + W_BUTTONS);
	if (cursor < 1 || cursor > rows) {
		rt_orig_list_jump(g);
		return;
	}
	probe = game_jump(data, 2, key);
	if (cursor < GAME_ROWS || (cursor == GAME_ROWS && probe != 3)) {
		rt_orig_list_jump(g);
		return;
	}
	if (probe == 3 && cursor < rows)
		to = cursor + 1;
	else if (probe == 1)
		to = cursor - 1;
	else if (probe == 3)
		to = cursor; /* the last row: the list scrolls */
	else
		to = game_jump(data, GAME_ROWS, key);
	if (to == GAME_ROWS && cursor > GAME_ROWS && probe != 1)
		to = cursor;
	rt_return(g, (g->eax & 0xffff0000u) | (uint16_t)to, 8);
}

void itemlist_set_rows(int rows)
{
	g_rows = rows < GAME_ROWS ? GAME_ROWS :
		 rows > MOST_ROWS ? MOST_ROWS :
				    rows;
}

int itemlist_rows(void)
{
	return g_rows;
}

void itemlist_setup(void)
{
	rt_wrap_list_init = wrap_init;
	rt_wrap_list_set_line = wrap_set_line;
	rt_wrap_list_reposition = wrap_reposition;
	rt_wrap_list_jump = wrap_jump;
}

#else

void itemlist_set_rows(int rows)
{
	(void)rows;
}

int itemlist_rows(void)
{
	return 10;
}

void itemlist_setup(void)
{
}

#endif
