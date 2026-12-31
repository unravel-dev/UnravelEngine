#ifndef FOLIAGE_CULL_CONSTANTS_SH_HEADER_GUARD
#define FOLIAGE_CULL_CONSTANTS_SH_HEADER_GUARD

/*
 * MIRROR of engine/engine/foliage/foliage_cull_constants.h: what the foliage GPU cull's kernels share with the CPU
 * that writes their tables. Add a constant there first: the foliage suite parses this file and fails on a value
 * that differs, and on a FOLIAGE_ define here that the header's table does not own.
 */

#define FOLIAGE_CULL_GROUP                    64
#define FOLIAGE_CULL_MAX_FACES                6
#define FOLIAGE_CULL_FACE_PLANES              6
#define FOLIAGE_CULL_PLANES                   72
#define FOLIAGE_CULL_ROW_GROUPS               65535
#define FOLIAGE_MAX_LODS                      8
#define FOLIAGE_MIN_FADE                      0.00390625
#define FOLIAGE_CULL_TYPE_DRAWN               1
#define FOLIAGE_CULL_TYPE_CASTS_SHADOWS       2
#define FOLIAGE_STORE_PLANT_WORDS             6
#define FOLIAGE_STORE_CELL_WORDS              8
#define FOLIAGE_CHUNK_UINTS                   4
#define FOLIAGE_RUN_UINTS                     2
#define FOLIAGE_DRAW_UINTS                    4
#define FOLIAGE_TYPE_UINTS                    22
#define FOLIAGE_TYPE_RADIUS                   0
#define FOLIAGE_TYPE_CULL_RADIUS              1
#define FOLIAGE_TYPE_CENTRE_HEIGHT            2
#define FOLIAGE_TYPE_MAX_DISTANCE_SQUARED     3
#define FOLIAGE_TYPE_SHADOW_DISTANCE_SQUARED  4
#define FOLIAGE_TYPE_CULL_SCREEN_SIZE         5
#define FOLIAGE_TYPE_FADE_WIDTH               6
#define FOLIAGE_TYPE_FLAGS_AND_LEVELS         7
#define FOLIAGE_TYPE_SCREEN_SIZES             8
#define FOLIAGE_TYPE_THINNING_SCREEN_SIZE     16
#define FOLIAGE_TYPE_THINNING_KEEP            17
#define FOLIAGE_TYPE_OFFSET_MARGIN            18
#define FOLIAGE_TYPE_INTERACTION              19
#define FOLIAGE_TYPE_INTERACTION_HALF_WIDTH   20
#define FOLIAGE_TYPE_INTERACTION_HALF_HEIGHT  21
#define FOLIAGE_INTERACTION_STAMPS            32
#define FOLIAGE_INTERACTION_STAMP_VECTORS     64
#define FOLIAGE_INTERACTION_PACK_STEPS        2047
#define FOLIAGE_INTERACTION_PACK_ROW          4096
#define FOLIAGE_INTERACTION_MIN_RADIUS        0.01
#define FOLIAGE_INTERACTION_WAKE              1.0
#define FOLIAGE_INTERACTION_MAX_WAKE          0.5
#define FOLIAGE_INTERACTION_FULL_DEPTH        0.5
#define FOLIAGE_THINNING_FADE                 0.25
#define FOLIAGE_SHADOW_MIN_PRESENCE           0.5
#define FOLIAGE_GI_CANOPY_TYPE_UINTS          8
#define FOLIAGE_GI_CANOPY_FIXED_POINT         4096
#define FOLIAGE_FAR_CANOPY_TYPE_UINTS         8
#define FOLIAGE_FAR_CANOPY_SUMS               8

#endif // FOLIAGE_CULL_CONSTANTS_SH_HEADER_GUARD
