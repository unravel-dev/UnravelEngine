#pragma once

/*
 * Single owner of every cross-pass GI constant.
 *
 * Every entry carries its UNIT and its JUSTIFICATION - one of:
 *   - derived:   follows arithmetically from another value here or from a documented argument;
 *   - tuned:     a chosen value; the entry states what it trades off;
 *   - setting:   deliberately exposed on gi_component instead of living here.
 * A constant that fits none of those is a defect. The gi_* passes' own parameters live in gi_pass_constants.h.
 *
 * The shader mirror is engine_data/data/shaders/gi/gi_constants.sh. shaderc cannot consume this
 * header, so the mirror is plain #defines - and the pair is kept honest by a TEST, not a comment:
 * the GI test suite parses the .sh for `#define GI_*` and asserts every table entry matches and no
 * shader-side constant is missing from this table. Editing one side alone fails the suite.
 */

// clang-format off
#define GI_CONSTANTS_TABLE(X)                                                                      \
    /* --- instances --- */                                                                        \
    X(GI_SDF_PARAMS_VEC4, 4,                                                                       \
      "vec4s", "derived: u_sdf_params - [0] grid origin + cell size, [1] cell counts + the"        \
      " instance base, [2] atlas bricks, atlas voxels, instance count, [3] the first rows of the"  \
      " headers, the grid and the indirection in the tables")                                      \
    X(GI_EMISSIVE_LIGHT_SOURCE_MIN_LUMINANCE, 0.05f,                                               \
      "radiance luminance", "tuned: a material emitting at least this marks its placements as"     \
      " emissive light sources, derived from the material rather than authored, which the GI"      \
      " keeps however small (cards resident down to one texel, composed into every global SDF"     \
      " level); dimmer emission is ordinary surface lighting the probes find on their own rays")   \
    /* --- global distance field --- */                                                            \
    X(GI_CLIPMAP_EDIT_THROTTLE_FRAMES, 8,                                                          \
      "frames", "derived: a content change too large for a partial update recomposes the whole"    \
      " level, a full non-toroidal distance volume, so a continuous stream of them (a"             \
      " drag of many instances) coalesces to one per this many frames per level (the pending"     \
      " fingerprint diff persists, so the final state lands within one window of release; origin" \
      " re-snaps and partial updates stay immediate)")                                             \
    X(GI_CLIPMAP_PARTIAL_UPDATES_PER_FRAME, 2,                                                     \
      "levels", "tuned: global SDF levels that take their partial updates per frame: at 2,"        \
      " level 0 every frame and levels 1, 2 and 3 every 2nd, 4th and 4th frame in distinct"        \
      " phases, one of them per frame (global_sdf_clipmap::is_partial_update_due); more cost"      \
      " more compose work per frame, fewer delay edits in the coarse levels")                      \
    X(GI_CLIPMAP_MAX_PARTIAL_INSTANCES, 1024,                                                      \
      "instances", "tuned: a level whose instance set differs from its composed set in more"       \
      " places than this recomposes in full, under the level budget, instead of planning a box"    \
      " per difference; more keeps larger edits partial at the cost of a longer per-level diff")   \
    X(GI_CLIPMAP_MAX_PARTIAL_BOXES, 64,                                                            \
      "boxes", "derived: a partial update dispatches one compose per box; beyond this many the"    \
      " boxes merge into their bounds, which costs voxels rather than dispatches")                \
    X(GI_CLIPMAP_PARTIAL_BOX_ALIGNMENT, 4,                                                         \
      "voxels", "derived: partial boxes start and end on multiples of the compose group edge, a"   \
      " multiple of the coverage downsample and of the object grid cell (2 voxels each)")          \
    X(GI_CLIPMAP_MAX_PARTIAL_FRACTION, 0.25f,                                                      \
      "share of a level", "derived: partial boxes over this share of a level's voxels cost about"  \
      " a full recompose, which then takes the per-update level budget instead of bypassing it")   \
    /* --- exposure --- */                                                                         \
    X(GI_CACHED_LIGHTING_PRE_EXPOSURE, 1.0f,                                                       \
      "scale", "derived: the scale the PERSISTENT stores (the surface cache's lighting atlases,"   \
      " the radiance cache) hold their lighting at. It must be a CONSTANT: the stores outlive"     \
      " any one frame's exposure, so a view-dependent scale would have to invalidate them on"      \
      " every adaptation step. 1 (0 EV) because this engine's light units sit well inside"         \
      " float16's range, so the stores hold them without an offset; the per-frame side gets its"   \
      " precision from the view pre-exposure instead (gi_pre_exposure.sh)")
// clang-format on

namespace unravel::gi
{

/// The constants as typed constexpr values, generated from the one table above.
#define GI_CONSTANT_EMIT(name, value, unit, why) inline constexpr auto name = value;
GI_CONSTANTS_TABLE(GI_CONSTANT_EMIT)
#undef GI_CONSTANT_EMIT

/// One table row, as the parity test consumes it.
struct gi_constant_row
{
    const char* name;
    double value;
};

/// Every constant with its numeric value, for enumeration by tests and debug UI.
inline constexpr gi_constant_row gi_constant_rows[] = {
#define GI_CONSTANT_ROW(name, value, unit, why) {#name, double(value)},
    GI_CONSTANTS_TABLE(GI_CONSTANT_ROW)
#undef GI_CONSTANT_ROW
};

} // namespace unravel::gi
