// Water reflections (water.c, vk_water_hist.c): lakes, rivers and the open sea mirror what is on screen.
#pragma once
#include <stdint.h>

#include "grass_bend.h"

// What the rewritten water shaders read, in the support buffer after the bending grass's inputs. vk_exec_draw.c fills it
// for their draws only, in a buffer of their own. Vec4s:
//   0 the world's up in view space; the sky map's level in the picture (0: none yet)
//   1 the world's x axis in view space; the weight of last frame's picture
//   2 the projection's P00 P11 P02 P12      3 its P03 P13; the scene depth's scale and offset
//   4-6 rows from this view to the picture's   7 the picture's P00 P11 P02 P12   8 its P03 P13
#define WATER_SUPPORT_OFFSET (1424u + 4u * GRASS_BEND_FLOATS)
#define WATER_VEC4S 9
#define WATER_FLOATS (4 * WATER_VEC4S)
#define WATER_SUPPORT_END (WATER_SUPPORT_OFFSET + 4u * WATER_FLOATS)

// The rewritten version (malloc'd) of a translated fragment shader that draws water; w stays as it is. Returns the added
// texture's binding + 1 (last frame's picture, vk_water_hist.c), or 0 when it is no water shader of a known form. *sea: it
// draws the open sea, else a lake, a river or the like.
int water_spirv(const uint32_t *w, uint64_t n, uint32_t **out, uint64_t *out_n, int *sea);
// Vec4s 0-3 from a draw's vertex camera block (0x300 bytes: view rows 0-2, OpenGL projection rows 3-6), the rest zero.
// 0 when that is no perspective camera.
int water_fields(const float *c3, float o[WATER_FLOATS]);
