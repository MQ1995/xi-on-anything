/* Item Lists: the item lists' windows given more rows (itemlist.c). */
#pragma once

#include "build.h"

/* The build has the lists' sites (tools/version/list_sites.py). */
#if defined(FFXI_WRAP_LIST_INIT) && defined(FFXI_WRAP_LIST_SET_LINE) &&       \
	defined(FFXI_WRAP_LIST_REPOSITION) && defined(FFXI_WRAP_LIST_JUMP) && \
	defined(FFXI_UI_WINDOWS)
#define ITEMLIST 1

#include "guest.h"

extern GuestFn rt_wrap_list_init, rt_wrap_list_set_line,
	rt_wrap_list_reposition, rt_wrap_list_jump;
extern const GuestFn rt_orig_list_init, rt_orig_list_set_line,
	rt_orig_list_reposition, rt_orig_list_jump;
#endif

/* Installs the wraps. A build without the lists' sites keeps 10 rows. */
void itemlist_setup(void);
/* The rows a list opened from now on shows: 10 (the game's) to 30. */
void itemlist_set_rows(int rows);
int itemlist_rows(void);
