#pragma once

#include <engine/foliage/foliage_type.h>
#include <engine/rendering/pipeline/passes/pass_helpers.h>

#include <cstddef>
#include <cstdint>

/*
 * Single owner of what the GPU cull of foliage shares with its kernels (foliage/foliage_cull.sh, which
 * cs_foliage_cull.eshader and cs_foliage_occlusion.eshader include, and cs_foliage_draw_args.eshader): the tables
 * the CPU writes, laid out as the structs below, and the constants the kernels read them with. The shader mirror is
 * engine_data/data/shaders/foliage/foliage_cull_constants.sh; the foliage suite parses it and fails on a value that
 * differs, and on a FOLIAGE_ define there that FOLIAGE_CULL_CONSTANTS does not own.
 */

namespace unravel
{

/// Plants one group of the cull tests: a chunk of one visible cell (NUM_THREADS of cs_foliage_cull.eshader).
constexpr uint32_t FOLIAGE_CULL_GROUP = 64;
/// Faces one shadow cull tests at most: a point light's six.
constexpr uint32_t FOLIAGE_CULL_MAX_FACES = 6;
/// Planes a face has: a frustum's six.
constexpr uint32_t FOLIAGE_CULL_FACE_PLANES = 6;
/// Planes one cull tests at most: those of every face, then those of what every face leaves out.
constexpr uint32_t FOLIAGE_CULL_PLANES = 2 * FOLIAGE_CULL_MAX_FACES * FOLIAGE_CULL_FACE_PLANES;
/// The flags of a type's row: its mesh is loaded; it casts shadows.
constexpr uint32_t FOLIAGE_CULL_TYPE_DRAWN = 1;
constexpr uint32_t FOLIAGE_CULL_TYPE_CASTS_SHADOWS = 2;
/// The words of a plant in the GPU store (foliage_gpu_store.h), and of a cell's box at the store's start.
constexpr uint32_t FOLIAGE_STORE_PLANT_WORDS = 6;
constexpr uint32_t FOLIAGE_STORE_CELL_WORDS = 8;
/// The words of a type's row in the GI canopy splat (cs_foliage_gi_canopy.eshader): its canopy's centre, its
/// extinction, its radii, and one unused.
constexpr uint32_t FOLIAGE_GI_CANOPY_TYPE_UINTS = 8;
/// What the splat's sums count a unit of extinction as: fixed point, as atomic sums of floats are not everywhere.
constexpr uint32_t FOLIAGE_GI_CANOPY_FIXED_POINT = 4096;
/// The words of a type's row in the far canopy splat (cs_foliage_far_canopy.eshader): its far colour, its crown's
/// radius and top, its cull reach at unit focal, its max distance and its fade width.
constexpr uint32_t FOLIAGE_FAR_CANOPY_TYPE_UINTS = 8;
/// The most stamps that bend a draw's plants (select_foliage_interaction), the ones nearest its camera: the cull
/// kernel reads them from a uniform array.
constexpr uint32_t FOLIAGE_INTERACTION_STAMPS = 32;
/// The steps a plant's bend's x and z are packed in (pack_foliage_interaction_bend): each from -this to this, a row of
/// FOLIAGE_INTERACTION_PACK_ROW of them, so both fit a float's whole numbers exactly.
constexpr float FOLIAGE_INTERACTION_PACK_STEPS = 2047.0f;
constexpr float FOLIAGE_INTERACTION_PACK_ROW = 4096.0f;
/// The least half width of a plant its bend fades out over (get_foliage_interaction_bend), in metres.
constexpr float FOLIAGE_INTERACTION_MIN_RADIUS = 0.01f;
/// How far past a body's side its wake lays plants over, as a share of the body's width at their height, and at most
/// how many metres: they lean away from it, fully where it reaches into them and less out to the wake's edge
/// (get_foliage_interaction_bend), so the bending shows around the body and not only under it. The cap keeps a large
/// body's wake, and a long body's trail stamp widened to its footprint, near a person's.
constexpr float FOLIAGE_INTERACTION_WAKE = 1.0f;
constexpr float FOLIAGE_INTERACTION_MAX_WAKE = 0.5f;
/// How deep a body's side reaches into a plant, as a share of the plant's half width, where it lays the plant over in
/// full (get_foliage_interaction_bend): a plant the body brushes against lays well over, not only one under it.
constexpr float FOLIAGE_INTERACTION_FULL_DEPTH = 0.5f;

/// The fixed-point sums the far canopy splat keeps for each texel of its map.
constexpr uint32_t FOLIAGE_FAR_CANOPY_SUMS = 8;

/// A chunk of a visible cell's plants the cull tests (foliage_gpu_cull_plan::chunks).
struct foliage_cull_chunk
{
    /// The GPU index of its first plant.
    uint32_t first = 0;
    /// Its plants, at most FOLIAGE_CULL_GROUP.
    uint32_t count = 0;
    /// The faces its cell reaches, a bit a face (shadows; 0 for a camera's view).
    uint32_t face_mask = 0;
    uint32_t unused = 0;
};
static_assert(sizeof(foliage_cull_chunk) == 16, "a chunk is the 4 uints cs_foliage_cull.eshader reads");

/// A type as the cull reads it (foliage_gpu_cull_plan::types), its lengths in the component's world.
struct foliage_cull_type_row
{
    /// The radius a plant's screen size is measured by, per unit of its scale.
    float radius = 0.0f;
    /// The radius of the sphere the frustum tests, per unit of its scale.
    float cull_radius = 0.0f;
    /// How high along its up axis the sphere's centre rises, per unit of its scale (component space).
    float centre_height = 0.0f;
    float max_distance_squared = 0.0f;
    float shadow_distance_squared = 0.0f;
    float cull_screen_size = 0.0f;
    float fade_width = 0.0f;
    /// FOLIAGE_CULL_TYPE_* flags in the low byte, the level count above them.
    uint32_t flags_and_levels = 0;
    /// The screen size of each level (foliage_lod_table::screen_sizes).
    float screen_sizes[FOLIAGE_MAX_LODS] = {};
    /// foliage_lod_table::thinning_screen_size (0 thins none) and thinning_keep.
    float thinning_screen_size = 0.0f;
    float thinning_keep = 1.0f;
    /// Metres the frustum's sphere grows by whatever the plant's scale (foliage_select_type::offset_margin).
    float offset_margin = 0.0f;
    /// How far bodies lay the plants over (foliage_select_type::interaction); 0 works out no bend.
    float interaction = 0.0f;
    /// The half width and half height a body reaches into, per unit of the plant's scale
    /// (foliage_select_type::get_interaction_half_size).
    float interaction_half_width = 0.0f;
    float interaction_half_height = 0.0f;
};
static_assert(sizeof(foliage_cull_type_row) == 88, "a type's row is the 22 uints cs_foliage_cull.eshader reads");

/// A run of records the cull appends to (foliage_gpu_cull_plan::runs).
struct foliage_cull_run
{
    uint32_t first = 0;
    uint32_t size = 0;
};
static_assert(sizeof(foliage_cull_run) == 8, "a run is the 2 uints the kernels read");

/// An indirect draw cs_foliage_draw_args.eshader writes the arguments of.
struct foliage_cull_draw
{
    /// The key of the run it draws.
    uint32_t key = 0;
    uint32_t index_count = 0;
    uint32_t first_index = 0;
    uint32_t unused = 0;
};
static_assert(sizeof(foliage_cull_draw) == 16, "a draw is the 4 uints cs_foliage_draw_args.eshader reads");

/// The key of the run of type @p type's plants at level @p lod drawn into face @p face, among @p type_count types.
constexpr auto make_foliage_run_key(uint32_t face, uint32_t type, uint32_t lod, uint32_t type_count) -> uint32_t
{
    return (face * type_count + type) * FOLIAGE_MAX_LODS + lod;
}

/// The face, type and level of run key @p key among @p type_count types.
struct foliage_run_key_parts
{
    uint32_t face = 0;
    uint32_t type = 0;
    uint32_t lod = 0;
};

constexpr auto split_foliage_run_key(uint32_t key, uint32_t type_count) -> foliage_run_key_parts
{
    const uint32_t face_type = key / FOLIAGE_MAX_LODS;
    return {face_type / type_count, face_type % type_count, key % FOLIAGE_MAX_LODS};
}

/// A constant the kernels mirror, under the name foliage_cull_constants.sh defines it by.
struct foliage_cull_constant
{
    const char* name;
    double value;
};

/// Every constant foliage_cull_constants.sh mirrors.
inline constexpr foliage_cull_constant FOLIAGE_CULL_CONSTANTS[] = {
    {"FOLIAGE_CULL_GROUP", FOLIAGE_CULL_GROUP},
    {"FOLIAGE_CULL_MAX_FACES", FOLIAGE_CULL_MAX_FACES},
    {"FOLIAGE_CULL_FACE_PLANES", FOLIAGE_CULL_FACE_PLANES},
    {"FOLIAGE_CULL_PLANES", FOLIAGE_CULL_PLANES},
    {"FOLIAGE_CULL_ROW_GROUPS", MAX_DISPATCH_GROUPS_PER_AXIS},
    {"FOLIAGE_MAX_LODS", FOLIAGE_MAX_LODS},
    {"FOLIAGE_MIN_FADE", FOLIAGE_MIN_FADE},
    {"FOLIAGE_CULL_TYPE_DRAWN", FOLIAGE_CULL_TYPE_DRAWN},
    {"FOLIAGE_CULL_TYPE_CASTS_SHADOWS", FOLIAGE_CULL_TYPE_CASTS_SHADOWS},
    {"FOLIAGE_STORE_PLANT_WORDS", FOLIAGE_STORE_PLANT_WORDS},
    {"FOLIAGE_STORE_CELL_WORDS", FOLIAGE_STORE_CELL_WORDS},
    {"FOLIAGE_CHUNK_UINTS", sizeof(foliage_cull_chunk) / 4},
    {"FOLIAGE_RUN_UINTS", sizeof(foliage_cull_run) / 4},
    {"FOLIAGE_DRAW_UINTS", sizeof(foliage_cull_draw) / 4},
    {"FOLIAGE_TYPE_UINTS", sizeof(foliage_cull_type_row) / 4},
    {"FOLIAGE_TYPE_RADIUS", offsetof(foliage_cull_type_row, radius) / 4},
    {"FOLIAGE_TYPE_CULL_RADIUS", offsetof(foliage_cull_type_row, cull_radius) / 4},
    {"FOLIAGE_TYPE_CENTRE_HEIGHT", offsetof(foliage_cull_type_row, centre_height) / 4},
    {"FOLIAGE_TYPE_MAX_DISTANCE_SQUARED", offsetof(foliage_cull_type_row, max_distance_squared) / 4},
    {"FOLIAGE_TYPE_SHADOW_DISTANCE_SQUARED", offsetof(foliage_cull_type_row, shadow_distance_squared) / 4},
    {"FOLIAGE_TYPE_CULL_SCREEN_SIZE", offsetof(foliage_cull_type_row, cull_screen_size) / 4},
    {"FOLIAGE_TYPE_FADE_WIDTH", offsetof(foliage_cull_type_row, fade_width) / 4},
    {"FOLIAGE_TYPE_FLAGS_AND_LEVELS", offsetof(foliage_cull_type_row, flags_and_levels) / 4},
    {"FOLIAGE_TYPE_SCREEN_SIZES", offsetof(foliage_cull_type_row, screen_sizes) / 4},
    {"FOLIAGE_TYPE_THINNING_SCREEN_SIZE", offsetof(foliage_cull_type_row, thinning_screen_size) / 4},
    {"FOLIAGE_TYPE_THINNING_KEEP", offsetof(foliage_cull_type_row, thinning_keep) / 4},
    {"FOLIAGE_TYPE_OFFSET_MARGIN", offsetof(foliage_cull_type_row, offset_margin) / 4},
    {"FOLIAGE_TYPE_INTERACTION", offsetof(foliage_cull_type_row, interaction) / 4},
    {"FOLIAGE_TYPE_INTERACTION_HALF_WIDTH", offsetof(foliage_cull_type_row, interaction_half_width) / 4},
    {"FOLIAGE_TYPE_INTERACTION_HALF_HEIGHT", offsetof(foliage_cull_type_row, interaction_half_height) / 4},
    {"FOLIAGE_INTERACTION_STAMPS", FOLIAGE_INTERACTION_STAMPS},
    {"FOLIAGE_INTERACTION_STAMP_VECTORS", FOLIAGE_INTERACTION_STAMPS * 2},
    {"FOLIAGE_INTERACTION_PACK_STEPS", FOLIAGE_INTERACTION_PACK_STEPS},
    {"FOLIAGE_INTERACTION_PACK_ROW", FOLIAGE_INTERACTION_PACK_ROW},
    {"FOLIAGE_INTERACTION_MIN_RADIUS", FOLIAGE_INTERACTION_MIN_RADIUS},
    {"FOLIAGE_INTERACTION_WAKE", FOLIAGE_INTERACTION_WAKE},
    {"FOLIAGE_INTERACTION_MAX_WAKE", FOLIAGE_INTERACTION_MAX_WAKE},
    {"FOLIAGE_INTERACTION_FULL_DEPTH", FOLIAGE_INTERACTION_FULL_DEPTH},
    {"FOLIAGE_THINNING_FADE", FOLIAGE_THINNING_FADE},
    {"FOLIAGE_SHADOW_MIN_PRESENCE", FOLIAGE_SHADOW_MIN_PRESENCE},
    {"FOLIAGE_GI_CANOPY_TYPE_UINTS", FOLIAGE_GI_CANOPY_TYPE_UINTS},
    {"FOLIAGE_GI_CANOPY_FIXED_POINT", FOLIAGE_GI_CANOPY_FIXED_POINT},
    {"FOLIAGE_FAR_CANOPY_TYPE_UINTS", FOLIAGE_FAR_CANOPY_TYPE_UINTS},
    {"FOLIAGE_FAR_CANOPY_SUMS", FOLIAGE_FAR_CANOPY_SUMS},
};

} // namespace unravel
