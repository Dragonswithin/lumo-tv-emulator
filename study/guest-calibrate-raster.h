// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <stdint.h>

enum { TILE_W = 320, TILE_H = 180, TILES = 4 };
typedef uint32_t SourceRows[TILE_H + 1][TILE_W + 1];
typedef uint32_t Pictures[TILES][TILE_H][TILE_W];
typedef void Paint(const SourceRows, Pictures);

Paint paint_scalar;
Paint paint_neon;
