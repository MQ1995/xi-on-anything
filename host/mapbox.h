/* Map Window: the game's map in a box (mapbox.c). */
#pragma once

#include "build.h"

/* The build has the map's sites (tools/version/map_sites.py). */
#if defined(FFXI_WRAP_MAP_IMAGE) && defined(FFXI_WRAP_MAP_LIMITS) &&     \
	defined(FFXI_WRAP_MAP_CLOSE) && defined(FFXI_WRAP_ANALOG_KEY) && \
	defined(FFXI_MAP_DRAW) && defined(FFXI_MAP_PAN_KEY_Y)
#define MAPBOX 1

#include "guest.h"

extern GuestFn rt_wrap_map_image, rt_wrap_map_limits, rt_wrap_map_close,
	rt_wrap_analog_key;
extern const GuestFn rt_orig_map_image, rt_orig_map_limits, rt_orig_map_close,
	rt_orig_analog_key;
#endif

/* Installs the wraps. A build without the map's sites keeps the game's map. */
void mapbox_setup(void);
/*
 * on 0: the game's full-screen map. x and y: the box's place, 0 at the
 * screen's left (top) edge, 1 at its right (bottom). size: its side, a
 * fraction of the screen's height.
 */
void mapbox_set(int on, float x, float y, float size);
void mapbox_get(int *on, float *x, float *y, float *size);
/* Set by Config > Modern: the box was moved or sized, to be saved. */
extern void (*mapbox_placed)(void);
