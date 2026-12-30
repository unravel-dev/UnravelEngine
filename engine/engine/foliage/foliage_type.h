#pragma once
#include <engine/engine_export.h>

#include <engine/assets/asset_handle.h>
#include <engine/foliage/foliage_impostor.h>
#include <engine/rendering/lod_screen_sizes.h>

#include <hpp/optional.hpp>
#include <math/math.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace gfx
{
struct texture;
}

namespace unravel
{

class mesh;
class material;

/// The most levels of detail a foliage type draws, its impostor included.
constexpr uint32_t FOLIAGE_MAX_LODS = 8;

/// How a Foliage Type's plants collide with the bodies that come near them (foliage_collision.h). The values are saved:
/// append only.
enum class foliage_collision : uint8_t
{
    /// They do not: bodies and characters pass through.
    none,
    /// Their trunk does: a capsule standing where the mesh's trunk is (mesh::get_trunk_bounds), for trees.
    trunk,
    /// Their whole shape does: the convex hull of the mesh, for rocks and boulders.
    convex,
    /// As the plant suits, worked out from it (get_foliage_type_collision): trees by their trunk, rocks, stumps and
    /// logs by their hull, grass and shrubs not at all.
    automatic,
};

/// How a Foliage Type sets how far bodies lay its plants over (get_foliage_type_interaction). The values are saved:
/// append only.
enum class foliage_interaction_mode : uint8_t
{
    /// Worked out from the plant: whether it leans in the wind, and its height.
    automatic,
    /// Its Interaction Amount.
    custom,
};

/**
 * @struct foliage_type
 * @brief One kind of plant or rock that a Foliage component places many of (a .foliage asset): its mesh with the mesh's
 * levels of detail, its materials, how far and how small it is drawn, its shadow, and how a brush places it.
 *
 * Sizes on screen are shares of the view's height covered by the bounding sphere of the mesh's full-detail level
 * (mesh::get_detail_bounds), as a model's Cull Screen Size and LOD screen sizes are, so a type draws the levels and
 * fades out where a model of its mesh would. A mesh whose coarser levels grow their pieces (Preserve Area) is the
 * exception: a model measures the box of every level, the plant the size it is drawn at up close.
 */
struct foliage_type
{
    using sptr = std::shared_ptr<foliage_type>;

    /// The mesh drawn, with the levels of detail its import made.
    asset_handle<mesh> mesh_asset;
    /// One material per material slot of the mesh; a slot left empty draws the mesh's imported material.
    std::vector<asset_handle<material>> materials;

    /// The screen size at which each level of detail takes over from the one before, level 0 first; empty takes the
    /// default sizes (resolve_lod_screen_sizes).
    std::vector<float> lod_screen_sizes;
    /// Below this screen size the plant is not drawn and casts no shadow.
    float cull_screen_size = 0.01f;
    /// 0 to 1: the share of a level's screen size over which it dithers into the next level, and of the Cull Screen
    /// Size over which the plant dithers out, so no change pops.
    float fade_width = 0.15f;
    /// Metres: the plant is not drawn past this distance from the camera; 0 for no limit.
    float max_distance = 0.0f;
    /// Below this screen size the plants thin out on their way to the Cull Screen Size, where Thinned To of them are
    /// left, and the ones left grow wider so the ground stays as covered: ground cover reaches further for the same
    /// cost. 0, or a size not above the Cull Screen Size, thins none, and so does a type that draws an impostor
    /// (use_impostor): thinning is for ground cover.
    float thinning_screen_size = 0.0f;
    /// 0 to 1: the share of the plants left at the Cull Screen Size when they thin out.
    float thinning_keep = 0.25f;
    /// 0 to 1: how much of the colour, normal and roughness of the ground under it a plant takes on while it thins out,
    /// this much at the Cull Screen Size, so its last plants match the terrain beyond them. The ground is the scene's
    /// terrains as they draw from above.
    float ground_blend = 0.0f;
    /// 0 to FOLIAGE_MAX_BASE_SHADE: how dark the plant is at its base, where the plants around it shade it. The light
    /// reaching it falls off from its top down as through an even canopy, and at its lowest point this share of it is
    /// lost; the colour and subsurface colour darken so for every light (not the specular), without a shadow pass. A
    /// type that draws an impostor (use_impostor) is not shaded: its impostor is baked without it.
    float base_shade = 0.0f;
    /// 0 to FOLIAGE_MAX_CANOPY_OCCLUSION: how much of the light from the sky and the surroundings the middle of the
    /// plant's canopy loses, the ellipsoid its mesh's leaf cards fill, or the whole mesh without separate cards
    /// (mesh::get_canopy_bounds). That light falls off from the canopy's surface inward as through an even canopy, so a
    /// crown's inner leaves and the branches among them are darker than its outer ones, up close and as an impostor. It
    /// is their ambient occlusion: their highlights and the sunlight they scatter dim with it too, while the sunlight
    /// falling on them is left to the shadows. A mesh with bones or morph targets has no canopy.
    float canopy_occlusion = 0.0f;

    /// The plant casts a shadow.
    bool casts_shadows = true;
    /// Metres from the camera within which the plant casts its shadow; 0 as far as it is drawn.
    float shadow_distance = 0.0f;

    /// The smallest and largest uniform scale a brush gives a new plant.
    math::vec2 scale_range{0.8f, 1.2f};
    /// A brush turns each new plant to a random direction about its up axis.
    bool random_yaw = true;
    /// 0 to 1: how far a new plant leans from straight up toward the ground's normal.
    float align_to_normal = 0.0f;
    /// Metres a new plant is set into the ground along its up axis, at a scale of 1.
    float sink = 0.0f;
    /// Metres: the radius of the plant's base at a scale of 1. On a slope a new plant also sinks as far as the ground
    /// falls across its base (get_foliage_sink), so its downhill side meets the ground, and none goes where the ground
    /// under its base is too uneven; 0 sinks it by Sink alone.
    float base_radius = 0.0f;
    /// Metres: the least distance a brush keeps between two plants of this type, divided by the square root of a
    /// brush Density above 1.
    float min_spacing = 2.0f;
    /// Plants a brush places on 100 square metres at a brush Density of 1.
    float density = 4.0f;
    /// Degrees: a brush places no plant on ground steeper than this.
    float max_slope = 45.0f;

    /// 0 to 2: how far the plant leans in the wind (the scene's Wind component): grass 1, shrubs 0.5, trees 0.2; 0
    /// (rocks) stands it still.
    float wind_bend = 0.0f;
    /// 0 to 0.95: the share of the plant's height, from its base up, that does not lean in the wind: 0 bends it from the
    /// ground (grass), about 0.4 keeps a tree's trunk upright. Its branches still sway there (wind_branch) and its leaves
    /// still flutter.
    float wind_stiffness = 0.0f;
    /// 0 to 1: how much its blades and leaves flutter in the wind.
    float wind_flutter = 0.0f;
    /// 0 to 1: how far its branches and leaf clusters sway on their own in the wind, the more the farther they hang out
    /// from the trunk, those around the plant in turn.
    float wind_branch = 0.0f;
    /// How far its plants lay over away from the characters and bodies that walk or roll through them, standing up
    /// again over the project's Interaction Recovery: worked out from the plant, or its Interaction Amount
    /// (get_foliage_type_interaction).
    foliage_interaction_mode interaction_mode = foliage_interaction_mode::automatic;
    /// 0 to 1: how far its plants lay over with a Custom Interaction; 0 lays none over.
    float interaction_amount = 0.0f;
    /// Metres from the camera past which the plant stands still in the wind; 0 sways it as far as it is drawn. Still far
    /// plants cost no velocity draw and keep their shadows cached.
    float wind_distance = 120.0f;

    /// Far away a plant draws as an impostor: one quad showing the mesh baked from many directions, dithered in from
    /// the coarsest LOD. It needs a bake (impostor_color, impostor_normal, impostor_subsurface).
    bool use_impostor = false;
    /// Below this screen size a plant draws as its impostor.
    float impostor_screen_size = 0.05f;
    /// Below this screen size the impostor draws its far form (foliage_lod_table::far_impostor_lod): the one of its
    /// frames nearest the view instead of a blend of three, a third of the texture reads. 0, or a size not between the
    /// Cull Screen Size and the Impostor Screen Size, keeps the full impostor down to the cull size.
    float far_impostor_screen_size = 0.02f;
    /// Frames along each side of the impostor's atlases (get_foliage_impostor_layout), at most
    /// FOLIAGE_MAX_IMPOSTOR_FRAMES.
    uint32_t impostor_frames = 8;
    /// The frames see the plant from the upper half of the directions only, so they are finer for plants seen from
    /// above and the side.
    bool impostor_upper_half = true;
    /// Pixels along each frame's side.
    uint32_t impostor_frame_size = 128;
    /// The bake's atlases, generated assets beside the type: base colour and coverage; normal, depth and roughness;
    /// subsurface colour and opacity.
    asset_handle<gfx::texture> impostor_color;
    asset_handle<gfx::texture> impostor_normal;
    asset_handle<gfx::texture> impostor_subsurface;
    /// The fingerprint of what the atlases were baked from (get_foliage_impostor_source): a bake is current while it
    /// matches.
    uint64_t impostor_source = 0;
    /// Past where they stop drawing, the plants stand on as the far canopy (foliage_far_canopy.h): the terrain under
    /// them lifted by their crowns and coloured by them, so a forest stays in view without drawing its plants, within
    /// the far canopy map's square around the camera. For meshes with leaf cards (a rock has none); needs a current
    /// impostor bake for its colour.
    bool far_canopy = true;
    /// The plant's colour seen from afar, linear, from its impostor's bake (get_foliage_impostor_far_colour); its alpha
    /// is 1 once baked, 0 before.
    math::vec4 impostor_far_colour{0.0f};
    /// How the plants collide with bodies near them while the physics runs: as the plant suits, never, by their trunk,
    /// or by their hull (get_foliage_type_collision).
    foliage_collision collision = foliage_collision::automatic;
};

// The Auto heights and trunk share below are named in the Interaction and Collision tooltips (meta foliage_type.cpp)
// and in the MCP components guide: change them together.

/// Metres: with Auto Interaction, plants up to this tall lay over in full, and taller ones less
/// (get_foliage_type_interaction).
constexpr float FOLIAGE_AUTO_FULL_BEND_HEIGHT = 1.0f;
/// Metres: plants this tall are trees to Auto: bodies lay them over not at all, and their trunks collide.
constexpr float FOLIAGE_AUTO_TREE_HEIGHT = 3.0f;
/// Metres: with Auto Collision, what is no plant (a rock, a stump, a log) collides by its hull from this tall up;
/// bodies step and roll over lower ones.
constexpr float FOLIAGE_AUTO_SOLID_HEIGHT = 0.25f;
/// The most of a plant's width its trunk spans for has_foliage_narrow_trunk.
constexpr float FOLIAGE_AUTO_TRUNK_SHARE = 0.25f;

/// What Auto works a Foliage Type's plants out from (get_foliage_plant_measures).
struct foliage_plant_measures
{
    /// The box of the mesh's full-detail level (mesh::get_detail_bounds); empty for a mesh that measures nothing.
    math::bbox detail;
    /// The box of its trunk (mesh::get_trunk_bounds); empty without one.
    math::bbox trunk;
    /// Its compile found the points of its convex hull (mesh::get_hull_points).
    bool has_hull = false;
    /// The area of its leaf cards at full detail (mesh::get_canopy_leaf_area); 0 without separate cards.
    float leaf_area = 0.0f;
    /// A material the type draws has the Foliage shading model; read only for a type its Wind Bend and leaf cards do
    /// not make a plant.
    bool has_foliage_material = false;
    /// Every material it draws that was read has finished loading, so has_foliage_material is known: a slot whose
    /// material failed to load draws none.
    bool are_materials_loaded = true;
};

/// What @p type's plants measure, drawing @p mesh_ref with the type's materials.
ENGINE_EXPORT auto get_foliage_plant_measures(const foliage_type& type, const mesh& mesh_ref) -> foliage_plant_measures;

/// Metres: how tall @p type's plants stand at the middle of its Scale Range, by the full-detail box @p detail; 0 for
/// an empty box.
ENGINE_EXPORT auto get_foliage_type_height(const foliage_type& type, const math::bbox& detail) -> float;

/// Whether plants of these @p measures stand on a trunk at most FOLIAGE_AUTO_TRUNK_SHARE of their width across, as a
/// tree does.
ENGINE_EXPORT auto has_foliage_narrow_trunk(const foliage_plant_measures& measures) -> bool;

/// Whether @p type draws a plant rather than a rock, a stump or a log, by its @p measures: it leans in the wind (its
/// Wind Bend), has separate leaf cards, or draws a material with the Foliage shading model.
ENGINE_EXPORT auto is_foliage_type_plant(const foliage_type& type, const foliage_plant_measures& measures) -> bool;

/**
 * @brief 0 to 1: how far bodies lay @p type's plants over. Custom: its Interaction Amount. Auto, by @p mesh_ptr: for a
 * plant that leans in the wind (a Wind Bend above 0), 1 up to FOLIAGE_AUTO_FULL_BEND_HEIGHT tall, falling to nothing
 * at FOLIAGE_AUTO_TREE_HEIGHT; 0 for anything else, and while the mesh is not loaded (null) or measures nothing.
 */
ENGINE_EXPORT auto get_foliage_type_interaction(const foliage_type& type, const mesh* mesh_ptr) -> float;

/**
 * @brief How @p type's plants collide: its Collision, or for Auto, by their @p measures: a plant
 * (is_foliage_type_plant), or anything on a narrow trunk (has_foliage_narrow_trunk), by its trunk from
 * FOLIAGE_AUTO_TREE_HEIGHT tall, anything else by its hull from FOLIAGE_AUTO_SOLID_HEIGHT tall, and lower ones not at
 * all; none for a mesh that measures nothing. Auto picks only a shape the mesh has; a set Collision may name one it
 * lacks (make_foliage_collision_shape).
 */
ENGINE_EXPORT auto get_foliage_type_collision(const foliage_type& type, const foliage_plant_measures& measures)
    -> foliage_collision;

/// How @p type's plants collide, drawing @p mesh_ptr (get_foliage_plant_measures): none for Auto while the mesh is not
/// loaded (null).
ENGINE_EXPORT auto get_foliage_type_collision(const foliage_type& type, const mesh* mesh_ptr) -> foliage_collision;

/// The least share of its pixels a fading plant keeps: a dither of 0 would draw it whole (lod_params.x of 0).
constexpr float FOLIAGE_MIN_FADE = 1.0f / 256.0f;

/// How far below a plant's rank the share kept falls while the plant dithers away, as a share of the share: a plant
/// ranked r fades out as the share falls from r to r / 1.25, so a fifth of the plants drawn at any distance are fading
/// and none pops.
constexpr float FOLIAGE_THINNING_FADE = 0.25f;

/// The fewest of its plants a type's thinning keeps: the ones left grow as wide as one over its square root.
constexpr float FOLIAGE_MIN_THINNING_KEEP = 0.05f;

/// The darkest a type's Base Shade makes its plants' base: some light always reaches it.
constexpr float FOLIAGE_MAX_BASE_SHADE = 0.95f;

/// The most a type's Canopy Occlusion takes of the ambient light at its canopy's middle: some always reaches it.
constexpr float FOLIAGE_MAX_CANOPY_OCCLUSION = 0.95f;

/// The least share of its pixels a plant that thinning leaves out keeps and still casts its shadow: a shadow has no
/// dither, so a plant casts while it is mostly there.
constexpr float FOLIAGE_SHADOW_MIN_PRESENCE = 0.5f;

/**
 * @brief The share of its pixels a plant keeps where a view keeps @p share of the plants (foliage_lod_table::
 * get_thinning_share): whole while its rank is within the share, then dithering away until the share is
 * FOLIAGE_THINNING_FADE below its rank, so its presence falls smoothly from 1 to 0 as it goes away, and every plant is
 * whole while all are kept. @p rank is the plant's thinning rank over the density drawn (foliage_thinning_rank /
 * density, below 1), so the density's own plants thin.
 */
inline auto get_foliage_thinning_presence(float rank, float share) -> float
{
    if(!(share > 0.0f))
    {
        return 0.0f;
    }
    const float presence = (share * (1.0f + FOLIAGE_THINNING_FADE) - rank) / (share * FOLIAGE_THINNING_FADE);
    return std::clamp(presence, 0.0f, 1.0f);
}

/// The most frames along an impostor atlas's side: a bake draws every frame of every submesh in one frame.
constexpr uint32_t FOLIAGE_MAX_IMPOSTOR_FRAMES = 16;

/// The frames of @p type's impostor atlases.
ENGINE_EXPORT auto get_foliage_impostor_layout(const foliage_type& type) -> foliage_impostor_layout;

/**
 * @brief The fingerprint of what @p type's impostor is baked from: its mesh and materials, its frame settings, the
 * bounds of the mesh it draws now (@p mesh_bounds), which place the frames, and how far the mesh's leaf cards were bent
 * toward its canopy (@p mesh_canopy_normals, mesh::get_canopy_normals), which the normals show. The same on every
 * platform (XXH3), so a bake made on one machine is current in every build.
 */
ENGINE_EXPORT auto get_foliage_impostor_source(const foliage_type& type, const math::bbox& mesh_bounds, float mesh_canopy_normals)
    -> uint64_t;

/// Whether @p type draws an impostor: Impostor is on and its atlases were baked from what it draws now, its mesh at
/// @p mesh_bounds with its leaf cards bent by @p mesh_canopy_normals.
ENGINE_EXPORT auto has_current_foliage_impostor(const foliage_type& type, const math::bbox& mesh_bounds, float mesh_canopy_normals)
    -> bool;

/// Whether @p type, drawing a mesh of @p mesh_lod_count levels, draws its impostor's far form
/// (foliage_lod_table::far_impostor_lod): Impostor is on, its Far Impostor Screen Size lies between its Cull Screen Size
/// and its Impostor Screen Size, and a level is left for it after the mesh's.
ENGINE_EXPORT auto has_foliage_far_impostor(const foliage_type& type, uint32_t mesh_lod_count) -> bool;

/// The material slot @p slot of @p type draws with: the type's own, else the mesh's imported one (@p imported), else
/// the default surface, as a model's slot draws.
ENGINE_EXPORT auto get_foliage_slot_material(const foliage_type& type,
                                             const std::vector<asset_handle<material>>& imported,
                                             size_t slot) -> const asset_handle<material>&;

/// What @p mesh_ref knows of its levels (mesh::get_lod_unseen_sizes) as plants of @p type draw it, with the mesh's
/// @p imported materials. Nothing is known where the wind, bodies or a material move the vertices.
ENGINE_EXPORT auto get_foliage_lod_unseen_sizes(const foliage_type& type,
                                                const mesh& mesh_ref,
                                                const std::vector<asset_handle<material>>& imported) -> lod_unseen_sizes;

/// The steepest angle (degrees) between a plant's up axis and the ground's normal that get_foliage_sink fits its base
/// to: steeper ground sinks it as far as this angle does.
constexpr float FOLIAGE_MAX_FIT_ANGLE = 75.0f;

/// The points evenly around a plant's base where get_foliage_sink reads the ground, beside the one straight downhill.
constexpr uint32_t FOLIAGE_BASE_RIM_SAMPLES = 8;

/// The most rounds get_foliage_sink settles a base in, and the share of its radius a rim may still stand above the
/// ground when it stops.
constexpr uint32_t FOLIAGE_BASE_FIT_ROUNDS = 4;
constexpr float FOLIAGE_BASE_FIT_TOLERANCE = 0.01f;

/// The share of its radius the ground under a base may fall below the base's own slope (a ridge, a drop) for a plant
/// to stand there: on rougher ground get_foliage_sink finds no place, as a rock set there would bridge the gap or,
/// sunk far enough, come out through the other side.
constexpr float FOLIAGE_MAX_BASE_UNEVENNESS = 0.5f;

/// The ground's height under a point (x, z) of the space a plant is placed in, or nothing where there is no ground.
using foliage_ground_sampler = std::function<hpp::optional<float>(const math::vec2&)>;

/**
 * @brief Metres a plant of @p scale goes into the ground along its @p up axis, standing on the ground at @p ground
 * where its normal is @p normal: its type's @p sink, and how far the ground falls across its base of @p base_radius,
 * so the downhill edge of its base meets the ground. The fall is the slope's across the base, and more where
 * @p height_at finds the ground under the sunk base's rim lower still, as on a convex slope, settled in up to
 * FOLIAGE_BASE_FIT_ROUNDS rounds; at most what a slope of FOLIAGE_MAX_FIT_ANGLE gives. Nothing where the rim's ground
 * falls more than FOLIAGE_MAX_BASE_UNEVENNESS of the radius below the slope, or where the base has not settled after
 * the last round: the plant does not stand there. Sink and
 * Base Radius are at a scale of 1 and grow with the plant.
 */
ENGINE_EXPORT auto get_foliage_sink(float sink,
                                    float base_radius,
                                    float scale,
                                    const math::vec3& ground,
                                    const math::vec3& up,
                                    const math::vec3& normal,
                                    const foliage_ground_sampler& height_at = {}) -> hpp::optional<float>;

/// What a plant of a type draws for one view: a level, and the dither it draws it with (lod_params.x of the G-buffer
/// shaders: above 0 the share of the pixels it keeps, below 0 the share a fading-in level keeps, 0 all of them).
struct foliage_lod_draw
{
    uint8_t lod = 0;
    float param = 0.0f;
};

/// The levels a plant of a type draws in a view: none, one, or two while it dithers from one level into the next.
struct foliage_lod_choice
{
    foliage_lod_draw draws[2]{};
    uint8_t count = 0;
};

/**
 * @brief The screen size thresholds of a type, prepared once per type and view for the per-plant choice.
 */
struct foliage_lod_table
{
    /// The screen size at which each level takes over (foliage_type::lod_screen_sizes or the default sizes), one per
    /// level.
    std::vector<float> screen_sizes;
    float cull_screen_size = 0.01f;
    float fade_width = 0.15f;
    uint8_t lod_count = 1;

    /// The level that draws the impostor, after the mesh levels kept; lod_count when the type draws none.
    uint8_t impostor_lod = 1;
    /// The level that draws the impostor's far form (foliage_type::far_impostor_screen_size), after the impostor's, when
    /// a level is left for it; lod_count when the type draws none.
    uint8_t far_impostor_lod = 1;

    /// The screen size below which the plants thin out (foliage_type::thinning_screen_size), above cull_screen_size;
    /// 0 when they do not.
    float thinning_screen_size = 0.0f;
    /// The share of the plants left at the cull size when they thin out.
    float thinning_keep = 1.0f;

    /// Fills the table for a mesh of @p lod_count levels, and with @p with_impostor an impostor level that takes over
    /// at the type's Impostor Screen Size, after the mesh levels that draw above it (the ones below are left out), and
    /// the impostor's far form's level after it, from the type's Far Impostor Screen Size. @p unseen_sizes are
    /// the mesh's (mesh::get_lod_unseen_sizes).
    ENGINE_EXPORT void prepare(const foliage_type& type,
                               uint32_t lod_count,
                               bool with_impostor = false,
                               const lod_unseen_sizes& unseen_sizes = {});

    /**
     * @brief The levels a plant covering @p screen_size of the view's height draws: the coarsest level whose size still
     * holds it, dithered into the next one within fade_width of their boundary, and dithered out within fade_width
     * above cull_screen_size. The two levels of a transition get +p and -(1 - p), which cover every pixel once. A plant
     * that thinning leaves out, keeping @p presence of its pixels (get_foliage_thinning_presence), draws its base
     * level alone, dithered by the lesser of its presence and its fade-out.
     */
    ENGINE_EXPORT auto choose(float screen_size, float presence = 1.0f) const -> foliage_lod_choice;

    /**
     * @brief How far a plant covering @p screen_size is through its thinning: 0 at the Thinning Screen Size and above,
     * 1 at the cull size and below, in proportion to its distance between (a screen size falls as one over the
     * distance). 0 when the type thins none.
     */
    ENGINE_EXPORT auto get_thinning_progress(float screen_size) const -> float;

    /// The share of the plants a view keeps at @p screen_size: 1 down to thinning_keep through the thinning.
    ENGINE_EXPORT auto get_thinning_share(float screen_size) const -> float;

    /// How much wider than its mesh a plant at a thinning share of @p share is drawn (foliage_instance.sh): one over
    /// the share's square root, so the plants kept cover the ground as all of them did.
    static auto get_thinning_widening(float share) -> float
    {
        return 1.0f / std::sqrt(std::max(share, FOLIAGE_MIN_THINNING_KEEP));
    }

    /// The most a plant of this type is widened: at the cull size, where thinning keeps the fewest.
    auto get_max_thinning_widening() const -> float
    {
        return thinning_screen_size > 0.0f ? get_thinning_widening(thinning_keep) : 1.0f;
    }

    /// The one level a shadow draws for @p screen_size: the level that covers most of the plant, none once it is mostly
    /// faded out.
    ENGINE_EXPORT auto choose_single(float screen_size) const -> int;

    /// The coarsest level whose screen size still holds @p screen_size, ignoring the cull size and the transitions:
    /// level 0 for a size above every level's.
    ENGINE_EXPORT auto find_base_lod(float screen_size) const -> int;
};

/**
 * @brief The screen size (share of the view's height) of a sphere of @p radius whose centre is @p distance_squared
 * from the eye, under a projection whose larger focal scale is @p focal (max of |P[0][0]|, |P[1][1]|): as
 * compute_bounds_screen_radius_squared measures a model, doubled to a diameter.
 */
inline auto get_foliage_screen_size(float radius, float distance_squared, float focal) -> float
{
    constexpr float min_distance_squared = 0.0001f;
    return focal * radius / std::sqrt(std::max(distance_squared, min_distance_squared));
}

} // namespace unravel
