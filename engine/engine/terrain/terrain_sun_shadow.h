#pragma once
#include <engine/engine_export.h>

#include <engine/rendering/gpu_program.h>

#include <graphics/frame_buffer.h>
#include <graphics/texture.h>
#include <hpp/optional.hpp>
#include <math/math.h>

#include <entt/entity/fwd.hpp>

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace unravel
{

class camera;
class terrain_renderer;
struct terrain_draw;

/// How far up the sun ray, in steps of the sweep, the nearest ground that can shadow a point lies: a point never
/// shadows itself, and nearer ground is the cascades' to shadow (and a slope turned from the sun is dark already).
constexpr float TERRAIN_SUN_SHADOW_START = 2.0f;
static_assert(TERRAIN_SUN_SHADOW_START == float(int(TERRAIN_SUN_SHADOW_START)), "The sweep reads whole steps ahead.");
/// Each pass after the first reads one, two and three strides ahead along a row, so it multiplies by this the steps
/// the map reaches: few passes, and so few half-float roundings of a texel's height.
constexpr uint32_t TERRAIN_SUN_SHADOW_RADIX = 4;
/// The shadow height of a texel that no terrain toward the sun shadows: below every receiver. The map stores no
/// lower height, and a height below TERRAIN_SUN_SHADOW_KNOWN is this one.
constexpr float TERRAIN_SUN_SHADOW_NONE = -60000.0f;
constexpr float TERRAIN_SUN_SHADOW_KNOWN = -30000.0f;
/// The farthest the map tells the ground that sets a texel's shadow height to lie, in metres: farther ground counts as
/// this far (a half float holds no more than 65504).
constexpr float TERRAIN_SUN_SHADOW_MAX_DISTANCE = 60000.0f;
/// The step the sun's direction is rounded to for the map, in radians: 0.05 degrees, which moves the end of a shadow
/// 4 km long by about 3.5 m. The map is built for the rounded sun, and again only when the rounded sun changes.
constexpr float TERRAIN_SUN_SHADOW_SUN_STEP = 0.05f * 3.14159265f / 180.0f;
/// The sun's elevation the map is built for, at least and at most, in radians: a sun on or below the horizon leaves
/// all but the peaks in shadow, and one overhead shadows nothing. The most stays clear of the sun's disc around the
/// zenith, where the soft edge of the ground just ahead (TERRAIN_SUN_SHADOW_START) would dim flat ground.
constexpr float TERRAIN_SUN_SHADOW_MIN_ELEVATION = 0.1f * 3.14159265f / 180.0f;
constexpr float TERRAIN_SUN_SHADOW_MAX_ELEVATION = 89.5f * 3.14159265f / 180.0f;
/// The sun's angular radius, in radians (0.27 degrees): how much a far shadow's edge softens with the distance to the
/// ground that casts it.
constexpr float TERRAIN_SUN_SHADOW_SUN_RADIUS = 0.27f * 3.14159265f / 180.0f;
/// Render frames between two height grids drawn for terrains that keep changing (sculpting, a drag): the map follows
/// them at this pace.
constexpr uint32_t TERRAIN_SUN_SHADOW_GRID_FRAMES = 8;
/// Render frames before textures of a size the device could not make are tried again.
constexpr uint32_t TERRAIN_SUN_SHADOW_RETRY_FRAMES = 300;
/// Render frames a terrain whose baked data has not arrived holds the next map back: one whose bake cannot be read
/// stops holding it then, and the map is built again when the data comes.
constexpr uint32_t TERRAIN_SUN_SHADOW_LOAD_FRAMES = 300;

/// How far past a far canopy's square, on x and z, the height grid sees it from: so far that every crown stands at its
/// full height (foliage/foliage_far_canopy.sh, far_canopy_weight), with a focal of 1.
constexpr float TERRAIN_SUN_SHADOW_CANOPY_EYE = 1.0e7f;

/// Where the height grid sees a far canopy whose square's minimum corner is @p corner (world x and z) from.
inline auto get_terrain_sun_shadow_canopy_eye(const math::vec2& corner) -> math::vec3
{
    return {corner.x + TERRAIN_SUN_SHADOW_CANOPY_EYE, 0.0f, corner.y + TERRAIN_SUN_SHADOW_CANOPY_EYE};
}
/// Metres the height grid takes in above the casting terrains' highest ground with a far canopy: crowns rising higher
/// there are cut at it. Its D16 depth stays finer than a few centimetres over any terrain's heights and this.
constexpr float TERRAIN_SUN_SHADOW_CANOPY_HEADROOM = 300.0f;
/// The grids in a row drawn without their far canopy for want of room in the frame's instance buffers before the map
/// keeps the terrains alone until its canopy changes.
constexpr uint32_t TERRAIN_SUN_SHADOW_CANOPY_TRIES = 4;

/**
 * @brief A far canopy whose crowns cast into the sun shadow map with the terrains (foliage_far_canopy_map): its maps,
 * their square and what they hold. The height grid takes the far canopy's shell over the casting terrains as an eye
 * far past its square sees it (get_terrain_sun_shadow_canopy_eye), so forests shadow the ground beside them at any
 * distance.
 */
struct terrain_sun_shadow_canopy
{
    /// RGBA16F, times the crowns' coverage: their colour and the coverage, and their top, cull reach, fade start and
    /// inverse max distance (foliage/foliage_far_canopy.sh).
    gfx::texture::ptr color;
    gfx::texture::ptr params;
    /// The square's minimum corner in world x and z, its edge in metres and its texels a side.
    math::vec2 corner{0.0f};
    float size = 0.0f;
    uint32_t texels = 0;
    /// What the maps hold over their square: another key draws the grid again.
    uint64_t key = 0;
    /// Whether crowns can stand in a world box (a terrain patch's bounds); null for anywhere.
    std::function<bool(const math::bbox&)> covers;
};

/// A terrain that casts into the sun shadow map, as the map's key and bounds see it.
struct terrain_sun_shadow_caster
{
    /// The content key of the baked data it draws.
    uint64_t data_key = 0;
    /// The world position of its first sample at height 0.
    math::vec3 origin{0.0f};
    /// Its world box.
    math::bbox bounds;
};

/**
 * @brief Where a terrain sun shadow map lies and how its sweep runs.
 *
 * The height grid covers the casting terrains' box (x and z) with square texels, the highest terrain's height a texel.
 * The map holds, for points over the grid, S, the height above the map's base below which a point is in the terrains'
 * shadow, and L, how far across the ground toward the sun the ground that sets S lies:
 *
 *     S(p) = max over steps t >= TERRAIN_SUN_SHADOW_START of H(p + t * step) - t * step_drop
 *
 * A step goes one grid texel toward the sun along the grid's major axis for the sun (x or z), and a fraction of one
 * along the other. The map is the grid sheared so each of its rows is one sun ray: map x runs along the major axis,
 * map y across it less the shear. The sweep's passes then read whole texels along a row, and multiply the steps they
 * reach by TERRAIN_SUN_SHADOW_RADIX (get_terrain_sun_shadow_pass); only the first reads the grid between two texels,
 * across the ray.
 *
 * The map holds the ground over the grid and the rows through it: a shadow cast past the casters' box on the side
 * away from the sun is not in it.
 */
struct terrain_sun_shadow_frame
{
    /// Texels of the height grid along world x and world z (row 0 at the box's +z edge).
    math::uvec2 grid_size{0u};
    /// A texel's edge in metres.
    float texel = 0.0f;
    /// The world box the grid covers: the casters' x and z grown to whole texels, their heights.
    math::bbox bounds;
    /// The grid's coordinates of a world point: u = dot(grid_rows[0].xy, world xz) + grid_rows[0].z, v the same with
    /// grid_rows[1], 0 to 1 across the grid.
    std::array<math::vec3, 2> grid_rows{};
    /// Texels of the map texture: room for the rows of a sun in any direction, so the sun turns without new textures.
    math::uvec2 size{0u};
    /// Texels of the map this sun's rows fill: along the major axis, and across it.
    math::uvec2 swept{0u};
    /// The map's coordinates of a world point, as grid_rows give the grid's.
    std::array<math::vec3, 2> rows{};
    /// The sun the map is built for: the unit direction toward it, rounded (round_terrain_sun_direction).
    math::vec3 sun{0.0f, 1.0f, 0.0f};
    /// Whether the major axis is the grid's x (else its z), and which way along it the sun lies: +1 or -1.
    bool is_major_x = true;
    float direction = 1.0f;
    /// Grid texels across the major axis per texel along it, toward the sun (-1 to 1), and the map row of a ray whose
    /// first texel lies at grid row 0: map y = grid minor - shear * grid major + row_offset, in texels.
    float shear = 0.0f;
    float row_offset = 0.0f;
    /// Metres across the ground one step covers, and metres the sun ray falls over it.
    float step_length = 0.0f;
    float step_drop = 0.0f;
    /// The sweep's passes: the first, from the height grid, and the ones after it along the rows.
    uint32_t pass_count = 0;
    /// The passes of a sun along the grid's longer side: the most a sun in any direction takes over this grid.
    uint32_t most_pass_count = 0;
    /// The world height of shadow height 0: the middle of the casters' heights, so the half floats the map stores hold
    /// the heights over them as finely as they can.
    float base = 0.0f;
    /// The height grid's depth to height above the base: depth * grid_depth.x + grid_depth.y.
    math::vec2 grid_depth{0.0f};
    /// How wide, in metres, a shadow's soft edge grows per metre of the distance to the ground that casts it: the
    /// sun's angular size seen across the ground (2 tan(r) / cos^2(elevation)).
    float edge_per_distance = 0.0f;
};

/// One pass of the sweep: its stride in steps toward the sun, and how far the sun ray falls and travels across the
/// ground over one stride. The first pass reads the grid one stride ahead, each after it the pass before one, two and
/// three strides ahead.
struct terrain_sun_shadow_pass
{
    float steps = 0.0f;
    float drop = 0.0f;
    float distance = 0.0f;
};

/// @p toward_sun (any length) as a unit direction whose components are rounded to TERRAIN_SUN_SHADOW_SUN_STEP and
/// whose elevation lies between TERRAIN_SUN_SHADOW_MIN_ELEVATION and TERRAIN_SUN_SHADOW_MAX_ELEVATION; straight up for
/// a zero vector.
ENGINE_EXPORT auto round_terrain_sun_direction(const math::vec3& toward_sun) -> math::vec3;

/**
 * @brief The frame of a map over a height grid of @p resolution texels along its longer side over the world box
 * @p casters, for the sun toward @p toward_sun (rounded by round_terrain_sun_direction). None for a box with no extent
 * or a resolution of 0.
 */
ENGINE_EXPORT auto make_terrain_sun_shadow_frame(const math::bbox& casters, const math::vec3& toward_sun, uint32_t resolution)
    -> hpp::optional<terrain_sun_shadow_frame>;

/// The orthographic camera that draws @p frame's height grid: straight down over its box from above its highest
/// terrain, with a camera's reversed depth, a grid texel a pixel.
ENGINE_EXPORT auto make_terrain_sun_shadow_camera(const terrain_sun_shadow_frame& frame) -> camera;

/// Pass @p index of @p frame's sweep: the first's stride is TERRAIN_SUN_SHADOW_START steps, pass k after it strides
/// TERRAIN_SUN_SHADOW_RADIX^(k-1) steps.
ENGINE_EXPORT auto get_terrain_sun_shadow_pass(const terrain_sun_shadow_frame& frame, uint32_t index) -> terrain_sun_shadow_pass;

/// The key of the height grid of @p casters at @p resolution with the far canopy of @p canopy_key (0 for none): what
/// they draw and where. Their order does not count.
ENGINE_EXPORT auto make_terrain_sun_shadow_grid_key(std::vector<terrain_sun_shadow_caster> casters,
                                                    uint32_t resolution,
                                                    uint64_t canopy_key = 0) -> uint64_t;

/// The key of a map over the grid of @p grid_key for the sun toward @p sun (a direction round_terrain_sun_direction
/// gave).
ENGINE_EXPORT auto make_terrain_sun_shadow_key(uint64_t grid_key, const math::vec3& sun) -> uint64_t;

/**
 * @brief What a reader of @p frame's map binds (terrain_sun_shadow.sh's u_terrain_sun_shadow): the two rows from world
 * x and z to the map with, in their w, the map coordinates past which the sweep wrote nothing (swept / size); and
 * (base, edge_per_distance, the least edge width, a height bias) in metres. The least width and the bias cover the
 * ground between the texels the grid samples, and the bias the rounding of the heights the map stores.
 */
ENGINE_EXPORT auto get_terrain_sun_shadow_reader_params(const terrain_sun_shadow_frame& frame) -> std::array<math::vec4, 3>;

/**
 * @class terrain_sun_shadow
 * @brief One scene's terrain sun shadow map (terrain_sun_shadow_frame), RG16F: per texel the height below which the
 * terrains that cast shadows hide the sun, and how far toward the sun the ground that does lies. Readers bind the last
 * finished map (terrain_sun_shadow.sh).
 *
 * Built in steps on every backend, as fragment draws: the casting terrains drawn straight down into a height grid (D16)
 * at the level of detail of a texel (when they change, at most every TERRAIN_SUN_SHADOW_GRID_FRAMES render frames),
 * then the sweep's passes along the map's rows, at most a budget a frame. The map's textures have room for the rows of
 * a sun in any direction (terrain_sun_shadow_frame::size), so a turning sun makes no new texture. The map is
 * world-locked: the camera never rebuilds it, a turn of the sun by TERRAIN_SUN_SHADOW_SUN_STEP or a change of the
 * terrains does. Every view of the scene shares it, so the terrains cast into it on every layer, whichever layers a
 * view draws. A scene with no terrain that casts shadows keeps no texture.
 */
class ENGINE_EXPORT terrain_sun_shadow
{
public:
    /// How a map is built.
    struct settings
    {
        /// Height grid texels along the longer side of the casting terrains' box; 0 builds no map. The project's
        /// graphics settings give it (settings::graphics_settings::terrain_settings).
        uint32_t resolution = 0;
        /// The sweep's passes one render frame runs at most; 0 for all of them.
        uint32_t passes_per_frame = 0;
    };

    /// A finished map: its texture (S and L, filtered), its frame and a number no other map published before it had,
    /// which a reader that keeps what it computed from the map compares.
    struct map
    {
        gfx::texture::ptr texture;
        terrain_sun_shadow_frame frame;
        uint64_t serial = 0;
    };

    /// Where the map stands after the last update.
    enum class status : uint8_t
    {
        /// A finished map is there to read.
        built,
        /// No map yet: the first is being built, or the terrains' baked data is still loading.
        building,
        /// No active terrain casts shadows.
        no_casters,
        /// The device could not make the map's textures.
        no_textures,
        /// The settings ask for no map: a resolution of 0.
        off,
    };

    terrain_sun_shadow();
    ~terrain_sun_shadow();
    terrain_sun_shadow(const terrain_sun_shadow&) = delete;
    auto operator=(const terrain_sun_shadow&) -> terrain_sun_shadow& = delete;

    /**
     * @brief Brings the map toward @p registry's active terrains that cast shadows, under the sun toward @p toward_sun:
     * draws their height grid with @p renderer when they changed, then runs the sweep's passes within @p config's
     * budget. Once a render frame: a later call in the same frame does nothing, so every view of the scene reads the
     * map of the first view's sun that frame. A terrain whose baked data is still loading holds the next map back, for
     * TERRAIN_SUN_SHADOW_LOAD_FRAMES at most. With no such terrain the map and its textures go. @p canopy (null for
     * none), that first view's far canopy, casts with the terrains once its program can draw; it is read during this
     * call only.
     */
    void update(entt::registry& registry,
                terrain_renderer& renderer,
                const math::vec3& toward_sun,
                const settings& config,
                const terrain_sun_shadow_canopy* canopy = nullptr);

    /// The last finished map; null before the first.
    auto get_map() const -> const map*;

    /// Where the map stands after the last update.
    auto get_status() const -> status;

    /// The render frame update was last called in.
    auto get_used_frame() const -> uint32_t
    {
        return used_frame_;
    }

    /// The bytes of the textures it holds.
    auto get_texture_bytes() const -> size_t;

    /// Lets go of the map, its textures and its programs.
    void release();

private:
    /// A build under way: what it builds and where it stands.
    struct build
    {
        uint64_t key = 0;
        uint64_t grid_key = 0;
        terrain_sun_shadow_frame frame;
        /// The next pass to run.
        uint32_t next_pass = 0;
        /// The program revision its first pass ran with.
        uint64_t revision = 0;
        /// The two targets it writes in turn, by index into targets_.
        std::array<size_t, 2> slots{0, 1};
    };

    /// Textures of one size the device could not make, and the render frame it could not.
    struct failed_targets
    {
        hpp::optional<math::uvec2> size;
        uint32_t frame = 0;
    };

    /// Whether this is the render frame's first update; marks the frame as used.
    auto begin_frame() -> bool;
    /// Whether @p failed holds @p size, failed too recently to try again.
    auto is_known_failure(const failed_targets& failed, const math::uvec2& size) const -> bool;
    /// Makes the two work targets of @p frame's size; false, the failure remembered and said once, when the device
    /// could not.
    auto make_work_targets(const terrain_sun_shadow_frame& frame) -> bool;
    /// Makes a third target of @p frame's size, so a build over several frames keeps the published map; false, the
    /// failure remembered, when the device could not.
    auto make_spare_target(const terrain_sun_shadow_frame& frame) -> bool;
    /// Lets the third target go, keeping the published map's texture: builds that run in one frame write two. Call
    /// while no build runs.
    void release_spare_target();
    /// Whether the published map lies over the ground of @p frame: the same grid over the same box.
    auto is_map_over(const terrain_sun_shadow_frame& frame) const -> bool;
    /// Whether the published map holds @p key, built with the programs as they are.
    auto is_map_current(uint64_t key) -> bool;
    /// Whether a change of the terrains to @p grid_key waits for the grid's pace: a grid was drawn fewer than
    /// TERRAIN_SUN_SHADOW_GRID_FRAMES frames ago.
    auto waits_for_grid_pace(uint64_t grid_key) const -> bool;
    /// Whether the build under way is planned again for @p frame: it has not run its first pass (a newer key and budget
    /// take its place), or @p frame has another resolution (the map it would publish would go at once).
    auto is_build_replanned(const terrain_sun_shadow_frame& frame) const -> bool;
    /// Plans a build of @p key over the grid of @p grid_key, or keeps the one under way; false when none is to run
    /// this frame (the map is up to date, the terrains wait for the grid's pace, or the targets could not be made).
    auto plan_build(uint64_t key, uint64_t grid_key, const terrain_sun_shadow_frame& frame, uint32_t budget) -> bool;
    /// Loads the programs and the uniforms, once; false while the shaders load.
    auto prepare_programs() -> bool;
    /// How often the sweep's programs were built (gpu_program::get_revision): a reloaded shader builds the map again.
    auto get_program_revision() const -> uint64_t;
    /// Makes the grid and @p count work targets of @p frame's size, keeping the published map's texture; false when
    /// the device could not make them.
    auto prepare_targets(const terrain_sun_shadow_frame& frame, size_t count) -> bool;
    /// Starts a build of @p key: which targets it writes in turn, so a build over several frames keeps the published
    /// map. False when the targets could not be made.
    auto start_build(uint64_t key, uint64_t grid_key, const terrain_sun_shadow_frame& frame, bool finishes_now) -> bool;
    /// Draws the build's terrains @p draws into the height grid when it holds others; false when they could not all be
    /// drawn this frame.
    auto prepare_grid(const std::vector<terrain_draw>& draws, terrain_renderer& renderer, const terrain_sun_shadow_canopy* canopy)
        -> bool;
    /// Draws @p draws into the height grid, and over them the far canopy @p canopy (null for none); false unless every
    /// patch of them that can draw was drawn.
    auto draw_grid(const std::vector<terrain_draw>& draws, terrain_renderer& renderer, const terrain_sun_shadow_canopy* canopy)
        -> bool;
    /// Counts a grid kept without the far canopy @p missed for want of room (null: kept with its canopy, or none).
    void count_canopy_miss(const terrain_sun_shadow_canopy* missed);
    /// Draws @p canopy's shell over @p draws into the height grid's view @p view with render @p state, every crown at
    /// its full height, over the patches it can stand on; false unless every such patch was drawn.
    auto draw_grid_canopy(bgfx::ViewId view,
                          const std::vector<terrain_draw>& draws,
                          terrain_renderer& renderer,
                          const terrain_sun_shadow_canopy& canopy,
                          uint64_t state) -> bool;
    /// Runs the build's next pass.
    void run_pass();
    /// Makes the build the published map once its last pass ran.
    void publish_finished_build();

    std::unique_ptr<gpu_program> start_program_;
    std::unique_ptr<gpu_program> sweep_program_;
    asset_handle<gfx::shader> grid_fragment_;
    gfx::program::uniform_ptr u_build_;
    gfx::program::uniform_ptr s_source_;
    /// The far canopy's maps and uniforms, as the terrain vertex shader's far_canopy variant reads them.
    gfx::program::uniform_ptr s_canopy_color_;
    gfx::program::uniform_ptr s_canopy_params_;
    gfx::program::uniform_ptr u_canopy_map_;
    gfx::program::uniform_ptr u_canopy_view_;

    /// The height grid (D16) and the frame buffer over it.
    gfx::texture::ptr grid_;
    gfx::frame_buffer::ptr grid_buffer_;
    /// The key of the terrains the grid holds, and the render frame it was drawn in.
    uint64_t grid_key_ = 0;
    uint32_t grid_frame_ = 0;
    bool has_grid_ = false;
    /// Whether a grid was drawn whole since the textures were made: the grid's pace counts from it.
    bool has_drawn_grid_ = false;
    /// Whether the grid was drawn without the far canopy its key holds (no room for it in the frame): it is drawn again,
    /// and its map built again, at the grid's pace, until TERRAIN_SUN_SHADOW_CANOPY_TRIES grids in a row have left it
    /// out.
    bool lacks_canopy_ = false;
    /// Whether the grid drawn last left out a far canopy for want of room (draw_grid), counted once the grid is kept.
    bool has_missed_canopy_ = false;
    /// The grids in a row drawn without the far canopy of key missed_canopy_key_.
    uint32_t canopy_misses_ = 0;
    uint64_t missed_canopy_key_ = 0;
    /// The RG16F targets the sweep writes in turn: two, or three while a build over several frames keeps the
    /// published map.
    std::vector<gfx::texture::ptr> targets_;
    std::vector<gfx::frame_buffer::ptr> target_buffers_;

    hpp::optional<build> build_;
    hpp::optional<map> map_;
    /// A map size the device could not make two work targets of, and one it could not make a third of: tried again
    /// after TERRAIN_SUN_SHADOW_RETRY_FRAMES. Without a third, a build over several frames lets the published map go
    /// first.
    failed_targets failed_work_;
    failed_targets failed_spare_;
    /// The key of what the published map holds (make_terrain_sun_shadow_key).
    uint64_t map_key_ = 0;
    /// The program revision the published map was built with.
    uint64_t map_revision_ = 0;
    /// Where the map stands while there is none to read (get_status).
    status status_ = status::building;
    /// The render frame terrains began to wait for their data, while some do.
    hpp::optional<uint32_t> waiting_since_;
    uint32_t updated_frame_ = 0;
    uint32_t used_frame_ = 0;
    bool has_updated_ = false;
};

} // namespace unravel
