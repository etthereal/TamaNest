/* TamaNest skins: players' own pictures from the SD card (SD:/skins/<game>/), PNG or BMP, scaled to the size
 * TamaNest needs. Nothing is shipped: the folder is for art the player made or brought themselves. */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* Load a PNG (8/16-bit grey, grey+alpha, RGB, RGBA; 1/2/4/8-bit palette with transparency; not interlaced) or a
 * BMP (24/32-bit) and scale it to w x h (box average when shrinking, nearest pixel when growing).
 * rgb: w*h RGB565 out; alpha: w*h out (0 = transparent) or NULL. src_w/src_h (may be NULL) get the file's size.
 * Returns false with a short reason in err (for the log) when the file is missing, broken or too big. */
bool img_load(const char *path, int w, int h, uint16_t *rgb, uint8_t *alpha, int *src_w, int *src_h, char *err, size_t errn);

/* Only read the size (true if the file is a PNG or BMP we can load). */
bool img_size(const char *path, int *w, int *h);
