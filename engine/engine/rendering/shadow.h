#pragma once
#include "glm/gtc/type_ptr.hpp"
#include <engine/engine_export.h>

#include <engine/ecs/ecs.h>
#include <engine/rendering/camera.h>
#include <engine/rendering/cascade_placement.h>
#include <engine/rendering/held_cascades.h>
#include <engine/rendering/held_casters.h>
#include <engine/rendering/shadow_caster_view.h>
#include <engine/rendering/light.h>
#include <engine/rendering/batch_collector.h>
#include <engine/rendering/instanced_mesh_source.h>
#include <engine/rendering/model.h>
#include <engine/rendering/model_render_records.h>
#include <engine/rendering/pipeline/pipeline.h>
#include <engine/rendering/shadow_atlas.h>
#include <engine/rendering/shadow_geometry_source.h>
#include <engine/rendering/raster_tiles.h>
#include <engine/rendering/shadow_resources.h>

#include <base/basetypes.hpp>

#include <graphics/graphics.h>
#include <hpp/small_vector.hpp>
#include <hpp/string_view.hpp>

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace unravel
{
namespace shadow
{
struct TetrahedronFaces
{
    enum Enum
    {
        Green,
        Yellow,
        Blue,
        Red,

        Count
    };
};

struct ProjType
{
    enum Enum
    {
        Horizontal,
        Vertical,

        Count
    };
};

/**
 * @brief Perspective projection of a spot light or of one point light face, in the two forms
 * the generator needs.
 *
 * @c render_proj is what the shadow pass renders with. For linear depth its z rows are divided
 * by the far plane (the pack shaders then store view depth / far without a per-pixel divide),
 * which stops it being a projection a frustum can be extracted from: the far plane test
 * degenerates and the light's range no longer culls anything. @c cull_proj is the same
 * projection as built, the one frustum::update needs whatever the depth mode.
 */
struct light_projection
{
    float render_proj[16];
    float cull_proj[16];
};

/**
 * @brief Builds a light_projection, to clip depth 0..1.
 * @param fov_y_degrees Vertical field of view in degrees.
 * @param is_linear_depth True for sm_depth::linear (rescales render_proj only).
 */
auto make_light_projection(float fov_y_degrees, float aspect, float near_plane, float far_plane, bool is_linear_depth)
    -> light_projection;

struct ShadowMapRenderTargets
{
    enum Enum
    {
        First,
        Second,
        Third,
        Fourth,

        Count
    };
};

/// How deep a point lies in the view of one camera, for shaders that draw another camera's image.
struct view_depth_axis
{
    /// The way the camera looks, and where it stands.
    math::vec3 direction{0.0f, 0.0f, 1.0f};
    math::vec3 eye{0.0f, 0.0f, 0.0f};

    static auto of(const camera& cam) -> view_depth_axis;
    /// The row whose product with (offset, 1) is the depth of the point at @p offset from @p origin: the z row of the
    /// camera's own relative view, bit for bit, when @p origin is where it stands.
    auto make_row(const math::vec3& origin) const -> math::vec4;
};

/// What a light sets the shared uniforms (shadow_uniforms) to, beside its matrices.
struct shadow_uniform_values
{
    /// The share of the light its shadows take away (light::shadowmap_params::strength).
    float strength = 1.0f;
    /// Constant receiver depth bias, in shadow-map texels.
    float bias = 0.0f;
    /// Receiver normal offset, in shadow-map texels.
    float normal_offset = 0.0f;
    /// The filter's own parameters: VSM's smallest variance or ESM's hardness, then what multiplies the depth of either.
    float filter_params[2] = {};
    /// How far PCSS's penumbra, or the blur of a VSM or ESM map, reaches across the map and down it.
    float filter_offset[2] = {};
    /// The contrast the Inspector's preview shows the map with.
    float preview_power = 1.0f;
    bool shows_coverage = false;
    /// One texel of the map in its uv.
    float texel_size = 1.0f;
    /// Share of the Shadow Distance where a directional light's last cascade starts to fade out
    /// (get_cascade_fade_start, the light's Fade Distance).
    float cascade_fade_start = 0.0f;
    /// Where each cascade ends, as a depth along csm_depth.
    float csm_far_distances[4] = {};
    /// The depth in the view of the camera the cascades are placed around.
    view_depth_axis csm_depth;
    /// World size of one shadow-map texel per cascade (directional lights).
    float csm_texel_world[4] = {};
    /// x = slope-scaled bias (texels per unit slope), y = d(stored depth)/d(world depth) for
    /// ortho and linear maps, z = the same numerator for perspective 1/z maps (the shader
    /// divides by w^2), w = z for the vertical tetrahedron faces (stencil-packed point lights).
    float bias_params[4] = {};
    /// Perspective maps: x = texel world size per unit distance along the light axis,
    /// y / z = map width / height per unit distance (spot and point lights).
    float persp_texel_params[4] = {};
    /// World-space unit vectors along +u and +v of a spot light's map, for the receiver-plane bias (zero for the other lights, whose
    /// maps would each need their own pair).
    float axis_u[4] = {};
    float axis_v[4] = {};
};

/// How a view's casters are drawn, but for the sides they cull (their material's, apply_shadow_cull).
struct caster_render_state
{
    uint64_t state = 0;
    uint32_t stencil = BGFX_STENCIL_NONE;
};

struct PosColorTexCoord0Vertex : gfx::vertex<PosColorTexCoord0Vertex>
{
    float m_x;
    float m_y;
    float m_z;
    uint32_t m_rgba;
    float m_u;
    float m_v;

    static void init(bgfx::VertexLayout& decl)
    {
        decl.begin()
            .add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float)
            .add(bgfx::Attrib::Color0, 4, bgfx::AttribType::Uint8, true)
            .add(bgfx::Attrib::TexCoord0, 2, bgfx::AttribType::Float)
            .end();
    }
};

struct PosVertex : gfx::vertex<PosVertex>
{
    float m_x;
    float m_y;
    float m_z;
    static void init(bgfx::VertexLayout& decl)
    {
        decl.begin().add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float).end();
    }
};

/// How a light's maps are laid out and drawn, as its last update read it from the light.
struct shadow_map_settings
{
    light_type type = light_type::spot;
    sm_impl impl = sm_impl::hard;
    sm_depth depth = sm_depth::invz;
    /// Where the depth the maps hold ends: a spot or point light's range, a directional light's Shadow Distance.
    float far_plane = 1.0f;
    /// Where it starts, for a spot or point light.
    float near_plane = 0.0f;
    /// Whether the map is blurred once it rendered (VSM and ESM, by the light's choice).
    bool is_blurred = false;
    /// A directional light's.
    uint8_t cascade_count = 4;
    /// A point light's: its faces overlap in the map, split by a stencil mask.
    bool is_stencil_packed = true;
};

struct shadow_visibility_data
{
    entt::handle entity;
    /// The caster's world AABB, which its shadow is culled by.
    math::bbox world_bounds;
    /// Set for an instanced source (mesh particles, scripted instance draws): its instances cast instead of the entity's model.
    const instanced_mesh_source* instances = nullptr;
    /// Set for geometry built for the frame (lines, trails): it casts instead of the entity's model.
    const shadow_geometry_source* geometry = nullptr;
    /// The model's slot in the scene's model_render_records; none for the two sources above.
    uint32_t slot = model_render_records::NO_SLOT;
    /// The views of the light it casts into, a bit each, as the light's caster_test gives them.
    uint8_t view_mask = 0;

    /// Whether the entity's model casts, not one of the two sources above.
    auto is_model() const -> bool
    {
        return instances == nullptr && geometry == nullptr;
    }
};
using shadow_map_models_t = hpp::small_vector<shadow_visibility_data>;

/**
 * @brief Which views of a light's maps a world box casts into: a bit for each, by compute_shadow_view_mask. A box inside
 *        another casts into none that the other does not (spatial::group_test). Points into the generator that made it
 *        (shadowmap_generator::make_caster_test) and the camera it was made for: valid until either changes.
 */
struct caster_test
{
    std::array<shadow_caster_view, ShadowMapRenderTargets::Count> views;
    uint8_t view_count = 0;
    /// The sphere around what a point or spot light lights; null for the sun.
    const math::bsphere* light_bounds = nullptr;

    /// @param candidate_mask The views to consider: those of a box around this one.
    auto operator()(const math::bbox& bounds, uint8_t candidate_mask = ALL_SHADOW_VIEWS) const -> uint8_t
    {
        return compute_shadow_view_mask(views.data(), view_count, bounds, light_bounds, candidate_mask);
    }

    /// Whether every box inside @p bounds casts into the views @p view_mask that it does.
    auto holds(const math::bbox& bounds, uint8_t view_mask) const -> bool
    {
        return holds_shadow_view_mask(views.data(), view_mask, bounds, light_bounds);
    }
};

/**
 * @brief Shadow map caching (graphics.shadow_map_caching): a light's map, or a cascade of the sun, keeps its content
 * across frames while nothing it shows changed, and is not rendered again. Off renders every map every frame.
 * Changing it makes every cached map stale.
 */
void set_map_caching_enabled(bool enabled);
auto is_map_caching_enabled() -> bool;

/**
 * @brief Makes every cached shadow map stale: the key a map is reused by includes this epoch. For changes no key
 * sees: a project opened, play starting or ending, the application returning from the background.
 */
void invalidate_cached_maps();
auto get_cached_maps_epoch() -> uint64_t;

/**
 * @brief Renders the shadow maps of one light and sets what its light is shaded with: a spot light's map, a point
 * light's four tetrahedron faces or a directional light's cascades. A light gets one when it first draws a shadow
 * (light_component::acquire_shadowmap_generator); its programs and uniforms are every light's (shadow_resources).
 */
class shadowmap_generator
{
public:
    /// submit_uniforms: bind no comparison samplers.
    static constexpr uint8_t no_compare_stage = UINT8_MAX;

    explicit shadowmap_generator(std::shared_ptr<shadow_resources> resources);
    /// Gives the light's maps back: its own and its tile in the shadow atlas.
    ~shadowmap_generator();

    /// Its address is the key of its atlas tile.
    shadowmap_generator(const shadowmap_generator&) = delete;
    auto operator=(const shadowmap_generator&) -> shadowmap_generator& = delete;

    /// Sizes and places the maps of @p l, a light that casts shadows, for @p cam: a directional light's cascades
    /// around its view (shadow::place_cascades).
    void update(const camera& cam, const light& l, const math::transform& ltrans);

    /**
     * @brief True when this light's shadow maps already hold their result for the current
     * render frame.
     *
     * Set where the light is FINISHED - generate_shadowmaps, or a caller finding there is
     * nothing to draw - and deliberately NOT by @ref update, which runs before the caller
     * knows whether the light matters to the view being rendered. A frame renders several
     * views (reflection probe faces, then the camera), and the shadow maps of a point / spot
     * light are the same for all of them, so the first view to resolve one wins. Latching on
     * @ref update instead let a probe face that could not see a light latch it out of the
     * main view's shadow generation, leaving that view sampling a stale map.
     */
    auto already_resolved() const -> bool;

    /// Marks the shadow maps as holding this frame's result without generating: nothing is in
    /// range and the maps are already clear.
    void mark_resolved();

    /// True while the shadow maps hold anything but a cleared surface: casters rendered by the
    /// last generate_shadowmaps, or fresh render targets that were never cleared. A light whose
    /// caster list came back empty still has to generate once in that state, or the lighting
    /// pass keeps sampling whatever the maps held last.
    auto needs_clear() const -> bool;

    /// What finds the light's casters as the last @ref update placed its maps for @p cam: one whose shadow that camera
    /// cannot see casts into none of a directional light's.
    auto make_caster_test(const camera& cam) const -> caster_test;

    /**
     * @brief Renders the maps whose casters or settings changed, and keeps the others.
     *
     * @p models are the casters, each with the views @ref make_caster_test gives it. @p cam is the camera the last
     * @ref update placed the maps for: they cast at the level of detail it picks, with materials that read its position.
     */
    void generate_shadowmaps(const shadow_map_models_t& models,
                             model_render_records& records,
                             const camera& cam,
                             ::unravel::rendering::pipeline_stats* stats = nullptr);

    /// How many of @p models, the casters the last generate_shadowmaps was given, are models that reach a view of the light.
    auto count_held_casters(const shadow_map_models_t& models) const -> uint32_t;

    auto get_rt_texture(uint8_t split) const -> bgfx::TextureHandle;
    /// The program that shows a map as an image, built by the first call.
    auto get_depth_render_program() const -> gpu_program::ptr;
    /// Binds the maps from @p stage on and, unless @p compare_stage is no_compare_stage, once more with LEQUAL
    /// comparison samplers from @p compare_stage on, for the one filter that compares by them (PCF). The matrices take
    /// positions as offsets from @p view_origin, the origin of the view that reads them (gfx::set_view_origin; 0 for a
    /// view that works in absolute positions).
    void submit_uniforms(uint8_t stage,
                         uint8_t compare_stage = no_compare_stage,
                         const math::vec3& view_origin = math::vec3(0.0f)) const;

    /// Whether @p l renders its map into the shared shadow atlas (shadow_atlas): spot and point lights whose shadows
    /// compare depth (hard, PCF, PCSS). VSM and ESM lights store moments or blur their maps, and the cascades fit the
    /// view: those keep maps of their own.
    static auto uses_shadow_atlas(const light& l) -> bool;

    /// What @p l asks the atlas for in a view it reaches with @p importance (shadow_atlas_request::importance).
    auto make_atlas_request(const light& l, float importance) const -> shadow_atlas_request;

    /// The share of the light its shadows take away (light::shadowmap_params::strength), as of the last update.
    auto get_strength() const -> float
    {
        return values_.strength;
    }

    /// Whether the light has a map to sample: its own, or its tile in the atlas. None while the frame had no render
    /// passes left for it (is_out_of_passes).
    auto has_shadow_map() const -> bool;

    /// Whether the last generate_shadowmaps left the maps as they were because the frame had too few render passes
    /// left. The light shades unshadowed until a later frame renders its maps.
    auto is_out_of_passes() const -> bool;

    /// Whether no later view of this render frame has to render a spot or point light's maps: they hold its result
    /// (already_resolved), or it had no render passes left for them, of which it gets none back.
    auto is_settled_this_frame() const -> bool;

    /// The light's map inside the texture get_rt_texture(0) returns, in uv (x, y, width, height): its atlas tile, or
    /// the whole texture for a map of its own.
    auto get_map_uv_rect() const -> math::vec4;

    /// The light's tile in the shadow atlas; none while it keeps a map of its own or has no tile.
    auto get_atlas_tile() const -> hpp::optional<shadow_atlas_tile>;

    /// Whether the map stores linear depth (sm_depth::linear): a receiver's stored depth is then z of its map coordinates,
    /// not z / w.
    auto has_linear_depth() const -> bool;

    /// World position -> map coordinates (before the divide by w) of map @p face: a spot light's one map (0), or a
    /// point light's tetrahedron face (0 green, 1 yellow, 2 blue, 3 red), as the lighting pass projects a receiver. It
    /// takes positions as offsets from @p view_origin (0: absolute positions).
    auto get_world_to_map(uint8_t face, const math::vec3& view_origin = math::vec3(0.0f)) const -> math::mat4;

private:
    /// What prepare_shadow_casters worked out for the views of this light (cascades, tetrahedron faces), and what
    /// collect_shadow_casters gathered.
    struct shadow_collection
    {
        bool anything_collected = false;
        bool has_static_batches = false;
        bool has_skinned_batches = false;
        /// Instanced sources added runs of packed instances (gathered_casters::runs).
        bool has_runs = false;
        /// Nothing any view shows changed since every view was last rendered (casters_key_): nothing is collected,
        /// every view keeps its content.
        bool reuse_all = false;
        /// Hash of every caster's facts this time (identity, LOD, change stamp, view mask) and of what decides them.
        uint64_t casters_key = 0;
        /// Some view holds a caster.
        bool has_casters = false;
        /// Of a local light, a hash of what its maps draw (shadow map caching).
        uint64_t content_hash = 0;
        /// Of a local light, a hash of the casters that hold still (caster_facts::is_mover false) and of the views' settings: what
        /// its static copy holds.
        uint64_t static_key = 0;
        /// A caster that moves is in reach of some view.
        bool has_movers = false;
        /// How many casters that hold still are in reach of some view.
        uint32_t static_caster_count = 0;
        /// How many models the last collection took, by the views each casts into (a bit each): how many of them the
        /// maps draw is known once the views that render are.
        std::array<uint32_t, 1u << ShadowMapRenderTargets::Count> models_by_views{};
    };

    /// What prepare_shadow_casters works out per caster before any of them is collected.
    struct caster_facts
    {
        uint8_t view_mask = 0;
        uint32_t lod_index = 0;
        /// What the views holding it must know to keep their content: which model, its LOD and mesh, and when its
        /// shadow last changed (moved, re-posed, a material edited).
        uint64_t content_hash = 0;
        /// Its shadow changed within the last frames, or it is a particle emitter: it stays out of the static copy.
        bool is_mover = false;
        /// Its shadow may lie outside of its bounds (graph_material::has_unbounded_shadow).
        bool is_unbounded = false;
    };

    /// Which casters collect_shadow_casters takes.
    enum class caster_filter : uint8_t
    {
        all,
        /// The ones that hold still: the static copy's content.
        static_only,
        /// The ones that move: drawn over the restored static copy.
        movers_only,
    };

    /// The bgfx views one render of the light's maps takes. Each is used by its own id: a frame that runs out of ids
    /// starts again from the first, so one id says nothing about the next.
    struct map_views
    {
        /// Runs ahead of the maps, for a light that needs it: a point light's clear and stencil mask, the restore from
        /// the static copy.
        hpp::optional<bgfx::ViewId> ahead;
        /// A spot light's map, a point light's tetrahedron faces or the cascades: only those that render are taken.
        std::array<bgfx::ViewId, ShadowMapRenderTargets::Count> maps{};
        /// The cascades that leave out hidden clusters.
        std::array<hpp::optional<shadow_map_occlusion>, ShadowMapRenderTargets::Count> occlusion;
        /// Run ahead of the cascades that are drawn in part (parts_), to clear that.
        std::array<bgfx::ViewId, ShadowMapRenderTargets::Count> part_clears{};
    };

    /// Takes from @p l what its maps are laid out with (settings_) and what they are read with (values_). What depends
    /// on their size and matrices is left to the steps of update after it.
    void read_light(const light& l);

    /// Finds the maps of @p l: its tile in the shadow atlas, or maps of its own, made again when what they are made for
    /// is not what it was under @p last_settings.
    void place_maps(const light& l, const shadow_map_settings& last_settings);
    void create_own_maps(uint16_t size);

    /// Fit the maps to what the light reaches: the views and projections they render with, the frustums their casters
    /// are culled by and the matrices they are read with.
    void fit_spot_map(const light& l);
    void fit_point_map(const light& l);
    void fit_cascades(const light& l, const camera& cam);

    /// Light view @p view for absolute positions, which casters are culled in.
    auto get_absolute_view(uint8_t view) const -> math::mat4;

    /// The projection view @p view of a spot or point light renders with: a stencil-packed light's faces lie across the
    /// map or along it, and each way has its own.
    auto get_projection(uint8_t view) const -> ProjType::Enum;

    /// The matrices view @p view renders with, for offsets from origin_: a cascade has a projection of its own, a face of a spot
    /// or point light a view.
    struct view_transform
    {
        const float* view = nullptr;
        const float* projection = nullptr;
    };
    auto get_view_transform(uint8_t view) const -> view_transform;

    /// The texels of its map that view @p view renders into, from those of the light's place in it on.
    struct view_rect
    {
        uint16_t x = 0;
        uint16_t y = 0;
        uint16_t width = 0;
        uint16_t height = 0;
    };
    auto get_view_rect(uint8_t view) const -> view_rect;

    /// Whether the light is a directional one, whose maps are cascades.
    auto has_cascades() const -> bool;

    /// has_filtered_maps() of the light's.
    auto has_color_maps() const -> bool;

    /// How the light's maps pack their depth.
    auto get_packing() const -> pack_depth;

    /// The one of @p programs that stores depth as this light's maps do.
    auto pick_program(const shadow_programs::caster_programs& programs) const -> gpu_program&;

    /// Sets the shared uniforms to this light's values, its matrices for a view whose origin is @p view_origin: only
    /// the ones the shaders of its kind of light read.
    void submit_values(const math::vec3& view_origin) const;

    /// The filter's or the blur's offsets as u_smSamplingParams takes them.
    auto get_sampling_params() const -> math::vec4;

    /// The views this light renders into: 1 for a spot light, 4 tetrahedron faces, or the cascades.
    auto get_view_count() const -> uint8_t;

    /// The maps of its own this light renders into: its cascades, or one for all the views of another light.
    auto get_map_count() const -> uint8_t;

    using caster_views = std::array<shadow_caster_view, ShadowMapRenderTargets::Count>;
    /// What each view of the light takes, wherever the shadow falls.
    auto make_caster_views() const -> caster_views;

    /// Skinned casters batch when the instanced skinned program of this map's depth and packing exists.
    auto is_skinned_batching_enabled() const -> bool;
    /// What draws the map's casters from clusters; null while the run draws none or the program of its maps is not ready.
    auto get_cluster_draws() const -> shadow_cluster_draws*;

    /// Works out every caster's facts and the keys of what each view would draw, without collecting anything; sets
    /// shadow_collection::reuse_all when every view keeps its content.
    auto prepare_shadow_casters(const shadow_map_models_t& models, model_render_records& records, const camera& cam)
        -> shadow_collection;

    /// Works out every caster's facts into caster_facts_ and the collection's keys: the casters key with the settings
    /// of every view, the views' content hashes and the static copy's key. Marks the models that reach a view as rendered this
    /// frame, whether or not it is drawn again.
    /// @param records The records of the models' scene: all that is read of a model here.
    /// @param batching_bits Which batching paths are on: they change how the casters are drawn.
    void compute_caster_facts(const shadow_map_models_t& models,
                              model_render_records& records,
                              const camera& cam,
                              uint64_t batching_bits,
                              shadow_collection& collection);

    /// Collects the casters of @p filter into the lists every light shares (gathered_casters), each for those of
    /// @p render_views, a bit each, that draw it, without drawing anything.
    void collect_shadow_casters(const shadow_map_models_t& models,
                                model_render_records& records,
                                const camera& cam,
                                caster_filter filter,
                                uint8_t render_views,
                                shadow_collection& collection);

    /// How many models of @p collection the views of @p render_views draw.
    static auto count_drawn_casters(const shadow_collection& collection, uint8_t render_views) -> uint32_t;

    /// Every view keeps its content when caching is on, every view has content and @p casters_key is the one that
    /// content was rendered under.
    auto can_reuse_all_views(uint64_t casters_key) const -> bool;

    /// Notes in asked_clusters_ what the casters that were collected asked for. Those asked for before stay but for the views of
    /// @p whole_views, a bit each, which are drawn from nothing else now.
    void note_asked_clusters(uint8_t whole_views);

    /// Keeps asked_clusters_ from being let go of, and counts those that became ready since.
    void update_asked_clusters();

    /// The views, a bit each, whose maps are not kept as they are because of what they depend on besides their casters, or of
    /// @p content_hash, what those draw. Writes the keys to @p keys.
    auto find_changed_views(uint64_t content_hash, uint64_t keys[ShadowMapRenderTargets::Count]) const -> uint8_t;

    /// What of a directional light's cascades no longer shows what it is to: returns those, a bit each, and of which only the parts
    /// have to be drawn where a caster changed, came or went, parts_. Writes the keys to @p keys and notes the casters in
    /// held_casters_, so what it finds has to be drawn.
    auto find_stale_cascades(const shadow_map_models_t& models, uint64_t keys[ShadowMapRenderTargets::Count]) -> uint8_t;

    /// The maps that the casters of caster_facts_ whose shadow may lie outside of their bounds are in, a bit each.
    auto find_unbounded_views() const -> uint8_t;

    /// Gives held_casters_ what the cascades are to hold, and asks it what changed in those of @p kept_views, a bit each.
    void note_held_casters(const shadow_map_models_t& models, uint8_t kept_views);

    /// Has only @p tiles of cascade @p view drawn: its part with the quads over it, and the frustum its casters are picked with. The
    /// whole cascade is drawn when the frame has no room for the quads.
    void narrow_to_part(uint8_t view, const raster_placement& placement, const raster_tiles& tiles);

    /// The views that are drawn in part, a bit each.
    auto get_part_views() const -> uint8_t;

    /// What a view's content depends on besides its casters: the light's matrices and map settings, the atlas
    /// placement and the cached maps epoch, and for a local light the clusters that arrived.
    auto compute_view_settings_key(uint8_t view) const -> uint64_t;

    /// A local light in the atlas with casters that move in reach renders them over its static copy, when enough
    /// casters hold still to pay for the restore.
    auto can_use_static_copy(const shadow_collection& collection) const -> bool;

    /// Renders the casters that hold still into the light's square of the static copy (shadow_atlas), when what it
    /// holds is not this collection's. Takes views of its own ahead of the map's.
    void refresh_static_copy(const shadow_map_models_t& models,
                             model_render_records& records,
                             const camera& cam,
                             shadow_collection& collection,
                             ::unravel::rendering::pipeline_stats* stats);

    /// Whether the frame has the render passes this light's maps may take. A spot or point light leaves the rest of the
    /// run its own; the sun, whose shadows cover the view, takes from those too.
    auto has_passes_for_maps() const -> bool;

    /// Takes the views of one render of the light's maps: one for each of @p render_views, a bit each, one ahead of that which is
    /// drawn in part, and one ahead of them all (map_views::ahead) for a point light or a map its static copy is restored into
    /// (@p is_restored).
    auto take_map_views(uint8_t render_views, bool is_restored) const -> map_views;

    /// Whether cascade @p view, whose casters are gathered, leaves out hidden clusters: its map still holds what hid them last,
    /// and there were so many that the test costs less than what it leaves out.
    auto tests_occlusion(uint8_t view) const -> bool;

    /// Sets the cascades of @p render_views, a bit each, up to draw their casters and clears them. The others keep
    /// their content.
    void begin_cascades(const map_views& views, uint8_t render_views) const;

    /// Sets view @p view up to draw casters into cascade @p cascade, or its part, after what @p clear_flags names is cleared.
    void begin_cascade_view(bgfx::ViewId view, uint8_t cascade, uint16_t clear_flags) const;

    /// Clears the part of cascade @p cascade in view @p view.
    void submit_part_clear(bgfx::ViewId view, uint8_t cascade) const;

    /// Sets a spot or point light's views up to draw its casters into @p target, clears what @p clear_flags names there
    /// and draws the stencil mask of a light that uses one.
    void begin_local_light_map(const map_views& views, bgfx::FrameBufferHandle target, uint16_t clear_flags) const;

    /// Sets the rect, transform and frame buffer of a spot or point light's views, in the light's tile of @p target or
    /// over all of a map of its own.
    void set_local_light_views(const map_views& views, bgfx::FrameBufferHandle target) const;

    /// Keeps the keys the views of @p render_views rendered under, which their content is reused by.
    void keep_view_keys(uint8_t render_views, const uint64_t keys[ShadowMapRenderTargets::Count]);

    /// Whether the light's maps hold the depth of clip space and nothing else.
    auto holds_clip_depth() const -> bool;

    /// Whether the light's map is split between its faces by a stencil mask.
    auto uses_stencil_mask() const -> bool;

    /// Blurs the maps rendered this time (@p render_views, a bit a view), in two passes each. A point light's faces
    /// share one map.
    void blur_maps(uint8_t render_views) const;

    /// Draws the stencil mask that splits a stencil-packed point light's map between its faces.
    void submit_stencil_mask(bgfx::ViewId view) const;

    /// Writes the light's static copy into its tile.
    void submit_static_copy_restore(bgfx::ViewId view) const;

    /// What a map that is drawn whole starts from.
    auto get_map_clear_flags() const -> uint16_t;

    /// The state a view's casters draw with.
    auto get_caster_state(uint8_t view) const -> caster_render_state;

    /// Draws what collect_shadow_casters gathered into the views of @p view_mask.
    void submit_shadow_casters(uint8_t view_mask,
                               const map_views& views,
                               const shadow_collection& collection,
                               ::unravel::rendering::pipeline_stats* stats);

    /// Draws one gathered individual caster into the views of @p view_mask.
    void submit_individual_caster(const individual_caster& caster,
                                  uint8_t view_mask,
                                  const map_views& views,
                                  ::unravel::rendering::pipeline_stats* stats);

    /// The baked animation program of this map's depth and packing is usable on the device.
    auto is_baked_animation_enabled() const -> bool;

    /// @param skinned The collector holds skinned instances (gathered_casters::skinned_batches): drawn with the
    ///        instanced skinned programs, the bones from the skinning palette buffer.
    void submit_batched_shadow_geometry_cascade(shadow_batch_collector& collector,
                                               bgfx::ViewId view_id,
                                               const caster_render_state& render_state,
                                               bool skinned,
                                               ::unravel::rendering::pipeline_stats* stats);

    /// Draws the casters of view @p view that are drawn from clusters (gathered_casters::cluster_batches), empties their collector
    /// and notes in drawn_cascades_ how they were drawn.
    void submit_clustered_casters(uint8_t view,
                                  const map_views& views,
                                  const caster_render_state& render_state,
                                  ::unravel::rendering::pipeline_stats* stats);

    /// What view @p view sees of its map, or of the part of it that is drawn, and how large an error shows in it: by the size of the
    /// map's texels.
    auto make_cluster_view(uint8_t view) const -> cluster_view;

    /// Draws @p caster into shadow view @p view_id (face @p face; @p drawn_faces, a bit a face, are the faces it draws
    /// into this frame) with the material's own shadow program, or the plain one for a material that needs none. False
    /// when the draw could not be made yet (its shader is not compiled, the frame has no room for its geometry): the
    /// view's cached map must not be kept.
    auto submit_geometry_caster(const geometry_caster& caster,
                                uint8_t drawn_faces,
                                bgfx::ViewId view_id,
                                uint8_t face,
                                const caster_render_state& render_state,
                                ::unravel::rendering::pipeline_stats* stats) -> bool;

    /// The program a source that draws its own shadow draws @p mat with, its vertex shader's @p vertex_variant: the
    /// graph's shadow caster when it clips or moves its shadow, else the pack-depth program of foliage casters. Null
    /// while neither can draw.
    auto begin_own_caster_program(const material& mat, hpp::string_view vertex_variant) -> gpu_program*;

    /// Draws a view's runs of packed instances (gathered_casters::runs) and empties the list: static parts with the
    /// instanced program, baked parts with the baked program when the device draws baked animation.
    void submit_shadow_runs(instanced_run_list& runs,
                            bgfx::ViewId view_id,
                            const caster_render_state& render_state,
                            ::unravel::rendering::pipeline_stats* stats);

    /// Submits one instanced shadow draw whose submesh and instances are bound, with a state that culls @p cull.
    void submit_shadow_instances(gpu_program& prog,
                                 cull_type cull,
                                 bgfx::ViewId view_id,
                                 const caster_render_state& render_state);

    /// The variant of a graph material's shader that casts into this generator's maps: shadow, shadow_linear,
    /// shadow_vsm or shadow_vsm_linear.
    auto get_graph_shadow_variant() const -> std::string;

    /**
     * @brief The program casting @p mat's shadow clipped by its Opacity Mask or moved by its World Position Offset,
     * with @p vertex_variant of vs_deferred_geom.eshader or of its own vertex shader, begun; null for a material that
     * is not a graph drawing its own shadow (graph_material::draws_own_shadow), or one whose shader cannot run yet: it
     * casts as an opaque caster then. Binds the material's values for the draw.
     */
    auto begin_graph_shadow_program(const material* mat, hpp::string_view vertex_variant) -> gpu_program*;

    /// That program, or @p plain begun for a material without one.
    auto begin_caster_program(const material* mat, hpp::string_view vertex_variant, gpu_program& plain) -> gpu_program&;

    /// Fills the geometric bias conversions (depth scale, map axes, perspective texel size)
    /// from the final light view / projection matrices of this update.
    void update_bias_values();

    std::shared_ptr<shadow_resources> resources_;

    /// The way a spot or directional light shines.
    math::vec3 direction_{0.0f, 0.0f, 1.0f};

    /// Every matrix below takes positions as offsets from this world position (the views it renders with get it as their
    /// view origin, gfx::set_view_origin): a spot or point light's position, or for the cascades the camera position
    /// on a coarse grid, so a still map keeps its matrices while the camera moves within a cell.
    math::vec3 origin_{0.0f, 0.0f, 0.0f};

    /// The sphere around what a spot or point light lights.
    math::bsphere light_bounds_;

    float light_mtx_[16]{};
    float shadow_map_mtx_[ShadowMapRenderTargets::Count][16]{};

    shadow_map_settings settings_;
    shadow_uniform_values values_;

    /// Edge of the maps in texels; 0 before the first update.
    uint16_t current_shadow_map_size_{};

    /// The camera position the shadows of graph materials are evaluated for (their mask may read it).
    math::vec3 graph_camera_position_{};

    float light_view_[ShadowMapRenderTargets::Count][16]{};
    float light_proj_[ShadowMapRenderTargets::Count][16]{};

    /// What the casters of each view are taken by: what its map holds, and while a part of a cascade is drawn again, that part.
    math::frustum light_frustums_[ShadowMapRenderTargets::Count];
    /// Of a cascade that is drawn in part, which: what its casters are picked for, and its frustum goes around. None of them from
    /// where the cascades are fit to the camera until it is known what changed.
    std::array<hpp::optional<raster_part>, ShadowMapRenderTargets::Count> parts_;
    /// Of each of those, the quads over it at the depth a map clears to, for the frame that draws it.
    std::array<bgfx::TransientVertexBuffer, ShadowMapRenderTargets::Count> part_quads_{};
    /// What each cascade of a directional light but the first leaves to the one before it (held_cascade::left_out).
    math::frustum left_out_frustums_[ShadowMapRenderTargets::Count];
    /// The pixel each cascade's casters count their dither from (get_cascade_dither_origin), so it stays on the world
    /// while the cascade moves.
    cascade_dither_origin cascade_dither_origins_[ShadowMapRenderTargets::Count]{};

    bgfx::FrameBufferHandle rt_shadow_map_[ShadowMapRenderTargets::Count]{{bgfx::kInvalidHandle},
                                                                          {bgfx::kInvalidHandle},
                                                                          {bgfx::kInvalidHandle},
                                                                          {bgfx::kInvalidHandle}};
    bgfx::FrameBufferHandle rt_blur_{bgfx::kInvalidHandle};
    /// A cascade as it was drawn last.
    struct drawn_cascade
    {
        shadow_map_place place;
        /// How many clusters there were to pick from for the whole map.
        uint32_t listed_clusters = 0;
        /// Its small triangles were drawn without the rasterizer.
        bool is_filled = false;
    };
    /// None whose map was made since, or that drew no clusters.
    std::array<hpp::optional<drawn_cascade>, ShadowMapRenderTargets::Count> drawn_cascades_;

    /// See needs_clear.
    bool needs_clear_{true};
    /// The render frame that had no passes left for the maps, until one resolves them; see is_out_of_passes.
    uint64_t out_of_passes_frame_ = UINT64_MAX;

    /// The light renders into the shadow atlas (uses_shadow_atlas) instead of maps of its own.
    bool uses_atlas_{};
    /// Its tile this frame, when it has one.
    hpp::optional<shadow_atlas_tile> atlas_tile_;
    /// The atlas generation the tile's content was rendered under: under another one it is stale.
    uint64_t atlas_generation_ = UINT64_MAX;
    /// The tile's placement serial (shadow_atlas::find_placement): the map is only in the tile while it is current.
    uint64_t atlas_placement_ = 0;

    /// Per view: the key its content was last rendered under (find_changed_views), valid while view_key_valid_.
    uint64_t view_keys_[ShadowMapRenderTargets::Count] = {};
    bool view_key_valid_[ShadowMapRenderTargets::Count] = {};
    /// The shadow_collection::casters_key every view's content matches, valid while casters_key_valid_.
    uint64_t casters_key_ = 0;
    bool casters_key_valid_ = false;
    /// The shadow_collection::static_key the light's square of the static copy holds, rendered under
    /// static_copy_generation_ (shadow_atlas::get_static_generation); valid while static_copy_valid_.
    uint64_t static_copy_key_ = 0;
    uint64_t static_copy_generation_ = 0;
    bool static_copy_valid_ = false;
    /// The views a geometry caster could not be drawn into by the last submit_shadow_casters: their maps are not
    /// kept as cached.
    uint8_t missed_geometry_views_ = 0;
    /// What the cascades of a directional light are drawn for: a camera that turns or walks a little leaves each as it is.
    held_cascades held_cascades_;
    /// What those take offsets from (origin_): a camera that walks to and fro over a border of the grid leaves it.
    math::vec3 cascade_origin_{0.0f};
    std::vector<caster_facts> caster_facts_;
    /// What a directional light's maps hold of its casters, while maps are kept.
    held_casters held_casters_;
    /// The maps that hold casters whose shadow may lie outside of their bounds, a bit each.
    uint8_t unbounded_views_ = 0;
    /// What the maps and the static copy have of a mesh that they are to be drawn from the clusters of.
    struct asked_clusters
    {
        /// Its levels of detail are drawn until its clusters are ready.
        bool is_waiting = false;
        /// The views that hold it, a bit each.
        uint8_t view_mask = 0;
    };
    std::unordered_map<const mesh*, asked_clusters> asked_clusters_;
    /// How many of those that waited became ready.
    uint64_t arrived_clusters_ = 0;
    /// Forgets every view key (new or lost render targets).
    void invalidate_view_keys();
    /// The tile in atlas uv (shadow_uniforms::u_shadow_atlas_rect).
    float atlas_rect_[4] = {0.0f, 0.0f, 1.0f, 1.0f};

    /// The key of this light's tile in the atlas.
    auto get_atlas_owner() const -> std::uintptr_t
    {
        return reinterpret_cast<std::uintptr_t>(this);
    }
    /// Frees the maps of its own (a light that moved into the atlas).
    void destroy_own_maps();
    /// Picks up its tile for this frame from the atlas (update).
    void update_atlas_tile();

    /// Render frame this light was last resolved in; see already_resolved.
    uint64_t last_resolve_frame_ = -1;
};

} // namespace shadow
} // namespace unravel
