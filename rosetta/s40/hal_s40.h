/* SPDX-License-Identifier: MIT */
#ifndef ROSETTA_HAL_S40_H
#define ROSETTA_HAL_S40_H
#include "../hal/rosetta_hal.h"
typedef struct s40_rosetta s40_rosetta;
/* root is a drive-absolute SDK path with trailing backslash. */
s40_rosetta *s40_rosetta_create(const char *root);
void s40_rosetta_destroy(s40_rosetta *ctx);
rosetta_hal *s40_rosetta_hal(s40_rosetta *ctx);
#endif
