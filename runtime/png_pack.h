// A PNG file in memory, for the pictures players keep: the F12 screenshot (screenshot.c) and the flight recorder's
// thumbnails (flight.c). Test pictures use rt_write_png (boot.c), which stores the pixels as they are.
#pragma once
#include <stddef.h>
#include <stdint.h>

// rgba: w * h * 4 bytes, alpha ignored. 8-bit RGB, every row with the Paeth filter, one fixed-Huffman deflate block.
// The file, malloc'd, its size in *n; NULL out of memory.
uint8_t *png_pack(const uint8_t *rgba, uint32_t w, uint32_t h, size_t *n);
