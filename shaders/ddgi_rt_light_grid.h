#pragma once

// t528 is a uint4 stream. Two transform rows, then three arrays of
// axis masks per 128 lights, then three float4 rows per point/spot.
#define DDGI_AXIS_BINS 64
#define DDGI_MASK_GROUPS 3
#define DDGI_LIGHT_ROWS (2 + DDGI_MASK_GROUPS * 3 * DDGI_AXIS_BINS)
