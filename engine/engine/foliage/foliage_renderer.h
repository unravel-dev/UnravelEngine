#pragma once
#include <engine/engine_export.h>

#include <engine/foliage/ecs/systems/foliage_system.h>
#include <engine/foliage/foliage_culling.h>
#include <engine/foliage/foliage_gpu_cull.h>
#include <engine/foliage/foliage_interaction.h>
#include <engine/rendering/gpu_program.h>

#include <graphics/index_buffer.h>
#include <graphics/vertex_buffer.h>

#include <bgfx/bgfx.h>
#include <entt/entity/fwd.hpp>
#include <math/math.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace unravel
{

class foliage_component;
class foliage_gpu_store;
class material;
class mesh;

/// The coarsest level of detail whose motion (sway, an animated World Position Offset) the velocity buffer gets: the
/// coarser levels are far and small on screen, and the camera's motion stands for theirs.
constexpr uint8_t FOLIAGE_VELOCITY_MAX_LOD = 1;
/// The farthest a plant reaches from its base, metres, its World Position Offset included, and still moves in its
/// shadow (sways, or its material animates it): a tree's crown would carry its moving shadow into the far cascades,
/// which would then be drawn again every frame. Grass, ferns and shrubs move in their shadows; trees cast still ones.
constexpr float FOLIAGE_SHADOW_SWAY_MAX_REACH = 4.0f;
/// How far a branch swings at a Branch Sway and a wind strength of 1, as a share of its length out from the trunk
/// (foliage_wind.sh's FOLIAGE_BRANCH_SWING): its push is at most this much along the wind and half of it along the
/// plant's up axis.
constexpr float FOLIAGE_BRANCH_SWING = 0.12f;
/// How a type moves in its shadows (foliage_type_draw::wind.w, foliage_wind.sh's u_foliage_wind.w): it casts a still
/// shadow; it sways in its shadows while the wind blows; or its material animates its shadow (a World Position Offset
/// or an Opacity Mask), wind or none.
constexpr float FOLIAGE_SHADOW_STILL = 0.0f;
constexpr float FOLIAGE_SHADOW_SWAYS = 1.0f;
constexpr float FOLIAGE_SHADOW_MOVES = 2.0f;

/**
 * @brief Which plants a shadow draw of a Foliage component casts (u_foliage_params.y of the FOLIAGE variants): when
 * nothing moves them, every plant as it stands; while the wind blows or a material animates a type's shadow, the
 * moving ones near the camera in a caster of their own, so they change only the nearest cascades, and the rest still.
 */
enum class foliage_shadow_band : uint8_t
{
    /// Every plant, pushed by the wind (the G-buffer, the velocity buffer, the shadows when nothing moves them).
    all,
    /// The plants of types that move in their shadows within the project's Shadow Wind Distance: animated by their
    /// material (FOLIAGE_SHADOW_MOVES), or swaying (FOLIAGE_SHADOW_SWAYS) within their type's Wind Distance too;
    /// pushed.
    swaying,
    /// The others, still.
    still,
};

/**
 * @brief The wind foliage draws with in one view (foliage/foliage_wind.sh's u_wind_field): the scene's wind
 * (scene_wind) at this frame's clock and the frame before's, seen from the view's camera.
 */
struct foliage_wind_field
{
    /// [0] = (direction x, direction z, strength: speed / 10 m/s, clock), [1] = (gust strength, 1 / gust size,
    /// turbulence, the frame before's clock), [2] = (the gusts' travel in gust sizes, the frame before's), [3] = (the
    /// camera's world position, 0).
    math::vec4 values[4]{math::vec4(1.0f, 0.0f, 0.0f, 0.0f), math::vec4(0.0f, 0.04f, 0.0f, 0.0f), math::vec4(0.0f), math::vec4(0.0f)};
    /// Whether the wind blows: a Wind with a speed above 0.
    bool is_blowing = false;
    /// Metres from the camera within which swaying plants sway in their shadows (the project's foliage Shadow Wind
    /// Distance); 0 casts every shadow still.
    float shadow_distance = 0.0f;
};

/**
 * @brief How a plant of @p type answers the wind (foliage_type_draw::wind): its Wind Bend (0 to 2), its Wind Flutter
 * (0 to 1), its Wind Distance (very far for 0), and FOLIAGE_SHADOW_STILL for how it moves in its shadows
 * (apply_foliage_wind sets it).
 */
ENGINE_EXPORT auto get_foliage_type_wind(const foliage_type& type) -> math::vec4;

/// How a plant of @p type whose branches reach out as @p branches says (get_foliage_type_branches) sways beyond its
/// lean (foliage_type_draw::sway): its Wind Stiffness (0 to 0.95), its Branch Sway (0 to 1; 0 when the branches reach
/// no farther than the trunk, where it would move nothing), how far bodies lay it over (0 to 1,
/// get_foliage_type_interaction, by its mesh @p mesh_ptr) and 0.
ENGINE_EXPORT auto get_foliage_type_sway(const foliage_type& type, const math::vec4& branches, const mesh* mesh_ptr)
    -> math::vec4;

/// Where the branches of a plant drawn with @p mesh_ref reach out from (foliage_type_draw::branches): the x and z of its
/// trunk's axis in the mesh's root space (get_foliage_impostor_trunk: a trunk taller than it is wide under leaf cards;
/// the mesh's origin, where the plant stands, without one), the trunk's radius (0 without one), and 1 over how far past
/// it the full-detail box reaches across (0 when it reaches no farther).
ENGINE_EXPORT auto get_foliage_type_branches(const mesh& mesh_ref) -> math::vec4;

/// Metres per unit of a plant's scale that a plant of @p type reaching @p reach from its base (its sphere's radius plus
/// its centre's distance) can swing in wind @p field: its bend and flutter times the strongest gust, at most twice its
/// reach, its branches' sway over the span they reach out (foliage_type_draw::branches), and while bodies bend its
/// plants (@p is_bent), the chord of the turn they lay it over by (FOLIAGE_INTERACTION_TURN) over its reach and,
/// while the wind blows, its branches' sway.
ENGINE_EXPORT auto get_foliage_sway_margin(const foliage_type_draw& type,
                                           const foliage_wind_field& field,
                                           float reach,
                                           bool is_bent) -> float;

/// The mesh of a type within @p bounds as the wind reads it (foliage_type_draw::shape): its lowest y, 1 over its
/// height and its height; and the height of its bounds' centre, which the plant's sphere rises to.
ENGINE_EXPORT auto get_foliage_type_shape(const math::bbox& bounds) -> math::vec4;

/// The Base Shade of a plant of @p type as the shaders read it (foliage_type_draw::base_light): the log2 of the share of
/// the light that reaches the plant's lowest point, 1 - its Base Shade held to 0..FOLIAGE_MAX_BASE_SHADE; 0 (all of
/// it) for a type that draws an impostor, which is baked unshaded.
ENGINE_EXPORT auto get_foliage_type_base_light(const foliage_type& type) -> float;

/**
 * @brief The canopy of a plant of @p type whose mesh's canopy fills @p canopy (mesh::get_canopy_bounds) as the
 * shaders read it (foliage_type_draw::canopy, foliage/foliage_canopy.sh's u_foliage_canopy): [0] the canopy's centre in
 * the mesh's root space and, in w, the log2 of the share of the ambient light its middle gets, 1 - the type's Canopy
 * Occlusion held to 0..FOLIAGE_MAX_CANOPY_OCCLUSION; [1] one over its radii (mesh::get_canopy_inverse_radii). All 0,
 * which leaves every point all the light, without Canopy Occlusion or a canopy.
 */
ENGINE_EXPORT auto get_foliage_type_canopy(const foliage_type& type, const math::bbox& canopy) -> std::array<math::vec4, 2>;

/**
 * @brief The thinning of type @p type (its asset @p asset) as a view of focal scale @p focal sees it
 * (foliage_type_draw::thinning, foliage/foliage_instance.sh's u_foliage_thinning): x and y such that a plant of scale s at
 * distance d from the camera is saturate(x * d / s - y) through it, as foliage_lod_table::get_thinning_progress
 * measures it in a component of world scale @p world_scale drawn at @p distance_scale; z the share of the plants left
 * at its end; w its Ground Blend. All 0 when the type does not thin.
 */
ENGINE_EXPORT auto get_foliage_type_thinning(const foliage_select_type& type,
                                        const foliage_type& asset,
                                        float focal,
                                        float world_scale,
                                        float distance_scale) -> math::vec4;

/// Sets each type of @p draw's thinning as a view of focal scale @p focal sees it (get_foliage_type_thinning).
ENGINE_EXPORT void apply_foliage_thinning(foliage_view_draw& draw, float focal);

/**
 * @brief The ground far plants take on in one view (foliage/foliage_ground.sh): the scene's terrains drawn from above
 * around the camera into one texture, base colour and occlusion in its left half, normal, roughness and coverage in its
 * right half (deferred::render_foliage_ground).
 */
struct foliage_ground_map
{
    std::shared_ptr<gfx::texture> texture;
    /// u_foliage_ground: where an offset from the view origin lies on the map, u from [0] and v from [1] (each
    /// dot(xy, offset.xz) + z), and half a texel of u and of v in their w.
    math::vec4 rows[2]{math::vec4(0.0f), math::vec4(0.0f)};
    /// The map holds this frame's ground for the view drawing now.
    bool is_ready = false;
};

/**
 * @brief Readies @p draw for the wind @p field it sways in and the bodies that bend its plants (draw.interaction,
 * apply_foliage_interaction): each type's cull sphere grows by how far the wind and the bodies can swing its plants
 * (foliage_select_type::sway_margin), its cull works out their bends while bodies bend them
 * (foliage_select_type::interaction), and the types that cast and reach little enough move in their shadows
 * (FOLIAGE_SHADOW_SWAY_MAX_REACH, u_foliage_wind.w): swaying in the wind, animated by their material, or bent by
 * bodies. Sets draw.wind.
 */
ENGINE_EXPORT void apply_foliage_wind(foliage_view_draw& draw, const foliage_wind_field& field);

/// Picks the stamps of @p all (null: none) that bend @p draw's plants (draw.interaction, select_foliage_interaction):
/// the ones within the box of its plants (get_foliage_world_bounds), nearest @p eye first, for its cull
/// (foliage_select_input::interaction). Without stamps it works nothing out.
ENGINE_EXPORT void apply_foliage_interaction(foliage_view_draw& draw,
                                             const foliage_interaction* all,
                                             const math::vec3& eye);

/// As apply_foliage_interaction for @p draw's shadows seen from @p eye (get_foliage_shadow_eye): only the stamps that
/// bend plants within @p shadow_distance metres of it, the ones that move in their shadows; none for 0.
ENGINE_EXPORT void apply_foliage_shadow_interaction(foliage_view_draw& draw,
                                                    const foliage_interaction* all,
                                                    const math::vec3& eye,
                                                    float shadow_distance);

/// Leaves the shadows of the types of @p draw that do not move in theirs (FOLIAGE_SHADOW_MOVES) unbent, after
/// apply_foliage_wind: their cull works out no bend, so their still shadows match the cached ones.
ENGINE_EXPORT void unbend_foliage_still_shadows(foliage_view_draw& draw);

/**
 * @brief The wind of the scene whose entities @p registry holds (find_scene_wind), seen from @p eye; plants sway in
 * their shadows within @p shadow_distance metres of it.
 */
ENGINE_EXPORT auto get_foliage_wind_field(entt::registry& registry, const math::vec3& eye, float shadow_distance) -> foliage_wind_field;

/**
 * @brief The uniforms of the FOLIAGE variants (foliage/foliage_instance.sh). The GL renderer wires a program's uniforms
 * when it links it: create them before the programs that draw foliage.
 */
struct ENGINE_EXPORT foliage_draw_uniforms
{
    void create();
    /// Sets them for the next draw: the store's instance base, the component's world matrix, the submesh's node, how
    /// @p type answers the wind (none, an impostor, holds still), the view's wind and the shadow band.
    void submit(uint32_t instance_base,
                const math::mat4& world,
                const math::mat4& node,
                const foliage_type_draw* type,
                const foliage_wind_field& field,
                foliage_shadow_band band = foliage_shadow_band::all) const;

    /// Binds @p map for the next draw of a "foliage" G-buffer variant, whose shader reads it at @p stage
    /// (graph_material::get_foliage_ground_stage).
    void bind_ground(const foliage_ground_map& map, uint8_t stage) const;

    gfx::program::uniform_ptr u_foliage_params;
    gfx::program::uniform_ptr u_foliage_world;
    gfx::program::uniform_ptr u_foliage_node;
    gfx::program::uniform_ptr u_foliage_wind;
    gfx::program::uniform_ptr u_foliage_shape;
    gfx::program::uniform_ptr u_foliage_sway;
    gfx::program::uniform_ptr u_wind_field;
    gfx::program::uniform_ptr u_foliage_thinning;
    gfx::program::uniform_ptr u_foliage_canopy;
    gfx::program::uniform_ptr u_foliage_ground;
    gfx::program::uniform_ptr s_foliage_instances;
    gfx::program::uniform_ptr s_foliage_ground;
};

/// The indices of an impostor's quad, and of its quad and its trunk's (vs_foliage_impostor.eshader): two triangles each.
constexpr uint32_t FOLIAGE_IMPOSTOR_QUAD_INDICES = 6;
constexpr uint32_t FOLIAGE_IMPOSTOR_INDICES = 12;

/// The trunk an impostor draws under its crown (foliage/foliage_impostor.sh's u_impostor_trunk): its axis in mesh space
/// (x, z), its radius and its foot, and the height it is drawn up to.
struct foliage_impostor_trunk
{
    math::vec4 axis{0.0f};
    float top = 0.0f;
};

/**
 * @brief The trunk @p mesh_ref's impostor draws: the mesh's trunk (mesh::get_trunk_bounds), from its foot up to half
 * the plant's height or a higher crown's start. None (a radius of 0) for a mesh without separate leaf cards, or a trunk
 * shorter than it is wide.
 */
ENGINE_EXPORT auto get_foliage_impostor_trunk(const mesh& mesh_ref) -> foliage_impostor_trunk;

/**
 * @brief The indices an impostor draw of @p type takes: its quad's and its trunk's, or its quad's alone in a shadow map
 * (@p is_shadow), whose depth a trunk inside the crown's shadow would not change, and for a type whose impostor draws
 * no trunk.
 */
ENGINE_EXPORT auto get_foliage_impostor_indices(const foliage_type_draw& type, bool is_shadow) -> uint32_t;

/**
 * @brief What an impostor draw binds beside the plant (foliage/foliage_impostor.sh): the quads, the impostor's uniforms
 * and its atlases' samplers. Made with the other foliage uniforms, before the programs that draw impostors.
 */
struct ENGINE_EXPORT foliage_impostor_resources
{
    void create();
    /// Binds the quads (the first alone where get_foliage_impostor_indices says so, @p is_shadow for a shadow map), and
    /// @p type's atlases and uniforms (its canopy among them: an impostor stands still, so the plant's own uniforms are
    /// submitted without its type), for the next draw.
    void bind(const foliage_type_draw& type, bool is_shadow) const;

    /// The impostor's quad, then its trunk's: corners in [-1, 1] in xy, 0 or 1 in z.
    gfx::vertex_buffer::ptr quad_vertices;
    gfx::index_buffer::ptr quad_indices;
    gfx::program::uniform_ptr u_impostor_params;
    gfx::program::uniform_ptr u_impostor_center;
    gfx::program::uniform_ptr u_impostor_trunk;
    gfx::program::uniform_ptr u_foliage_canopy;
    gfx::program::uniform_ptr s_impostor_color;
    gfx::program::uniform_ptr s_impostor_normal;
    gfx::program::uniform_ptr s_impostor_subsurface;
};

/// One indirect draw of a GPU-culled view: a run of records drawn with one submesh of a type's level, or with the
/// type's impostor.
struct foliage_gpu_draw
{
    uint16_t type = 0;
    uint8_t lod = 0;
    uint8_t face = 0;
    /// The run it draws: the instance data it binds.
    foliage_cull_run run;
    /// The submesh (mesh::submesh) and its material and node; a null submesh draws the impostor.
    const void* submesh = nullptr;
    const material* mat = nullptr;
    math::mat4 node{1.0f};
};

/// A view's GPU cull (foliage_gpu_cull.h), when it runs there: its plan, its draws and the buffers dispatched for them.
struct foliage_gpu_cull_state
{
    /// Whether the view is culled on the GPU this frame.
    bool is_used = false;
    foliage_gpu_cull_plan plan;
    /// The draws, and what cs_foliage_draw_args.eshader reads of them, in the same order.
    std::vector<foliage_gpu_draw> draws;
    std::vector<foliage_cull_draw> table;
    /// Set by the dispatch; null until then, or when it dispatched nothing.
    const foliage_gpu_culler::buffers* buffers = nullptr;
};

/// The run a GPU-culled draw reads its instances from, and its draw argument, for the submit callbacks.
struct foliage_indirect_call
{
    bgfx::DynamicVertexBufferHandle records = BGFX_INVALID_HANDLE;
    bgfx::IndirectBufferHandle args = BGFX_INVALID_HANDLE;
    foliage_cull_run run;
    /// The draw's index among the view's arguments.
    uint32_t draw = 0;
    /// The view of its twin, the same draw of the second pass of an occlusion test (foliage_gpu_cull_layout), or
    /// UINT16_MAX for none: submit_foliage_draw submits the twin there with every binding of this one but its
    /// instances, which start at record @ref revealed_first, and its argument, @ref revealed_draw.
    bgfx::ViewId revealed_view = UINT16_MAX;
    uint32_t revealed_first = 0;
    uint32_t revealed_draw = 0;
};

/// One component's plants as one view draws them: its draw input, and the selection made for the view on the CPU or
/// the plan of its cull on the GPU.
struct foliage_view_draw
{
    math::mat4 world{1.0f};
    foliage_select_input input;
    std::vector<foliage_type_draw> types;
    foliage_gpu_store* gpu = nullptr;
    foliage_selection selection;
    foliage_gpu_cull_state gpu_cull;
    /// The wind the view's plants sway in.
    foliage_wind_field wind;
    /// The stamps that bend the view's plants (apply_foliage_interaction).
    foliage_interaction interaction;
    /// Whether bodies bend plants in the draw's scene, near its plants or not: a type they lay over moves in its
    /// shadows while they do, so its shadows keep their caches as bodies come and go near the camera.
    bool is_bending = false;
    /// The G-buffer's instances of a CPU selection this render frame, which the velocity pass draws again.
    mutable bgfx::InstanceDataBuffer instances{};
    mutable uint32_t instances_frame = 0xffffffffu;
};

/**
 * @brief Calls @p draw(material, submesh, node matrix) for each submesh of level @p lod of @p type that has its
 * material loaded: the submeshes of each material slot, as a model draws them.
 */
ENGINE_EXPORT void for_each_foliage_submesh(const foliage_type_draw& type,
                                            uint32_t lod,
                                            const std::function<void(const material&, const void* submesh, uint32_t submesh_index, const math::mat4& node)>& draw);

/// How submit_foliage_buckets and submit_foliage_gpu_draws draw: a submesh through @p submit(material, call), which
/// begins the program, sets its state and submits with submit_foliage_draw (false skips it), and an impostor through
/// @p submit_impostor(type, is_far, call) after @p impostor binds it, is_far for its far form; without them impostors are
/// skipped. @p call is null for a direct draw, else the indirect draw to submit.
struct foliage_bucket_submit
{
    /// The types drawn: all without it. A type is asked before submit is called for its materials.
    std::function<bool(const foliage_type_draw&)> accepts;
    /// The plants a shadow draw casts.
    foliage_shadow_band band = foliage_shadow_band::all;
    /// Whether the draws go into a shadow map, where impostors draw their quad alone (get_foliage_impostor_indices).
    bool is_shadow = false;
    /// The coarsest level drawn; impostors are past every level.
    uint8_t max_lod = 0xff;
    std::function<bool(const material&, const foliage_indirect_call*)> submit;
    const foliage_impostor_resources* impostor = nullptr;
    std::function<bool(const foliage_type_draw&, bool, const foliage_indirect_call*)> submit_impostor;
};

/**
 * @brief The draws of @p draw's GPU cull (draw.gpu_cull.plan) into draw.gpu_cull.draws and .table: for each run with
 * room, one a submesh of its type's level whose material the G-buffer draws (not one of the translucency pass), or one
 * for an impostor level, with the impostor's indices for a shadow map's cull (@p is_shadow) or a camera's
 * (get_foliage_impostor_indices).
 */
ENGINE_EXPORT void make_foliage_gpu_draws(foliage_view_draw& draw, bool is_shadow);

/// Submits the draw set up so far into view @p view with @p program: directly when @p call is null, else as @p call's
/// indirect draw, and its twin when it has one.
ENGINE_EXPORT void submit_foliage_draw(bgfx::ViewId view, bgfx::ProgramHandle program, const foliage_indirect_call* call);

/**
 * @brief Draws a GPU-culled view (draw.gpu_cull, after its dispatch), @p face's draws alone when @p face is not
 * negative: for each draw, binds the mesh or the impostor quad, the store and the run's records as instance data, sets
 * the foliage uniforms and calls @p how's submit with the draw's indirect call. When the cull tested occlusion, each
 * draw's twin of the second pass goes into view @p revealed_view (UINT16_MAX: the cull did not test it).
 * @return How many draws it submitted, the twins included.
 */
ENGINE_EXPORT auto submit_foliage_gpu_draws(const foliage_view_draw& draw,
                                            const foliage_draw_uniforms& uniforms,
                                            int face,
                                            const foliage_bucket_submit& how,
                                            bgfx::ViewId revealed_view = UINT16_MAX) -> uint32_t;

/**
 * @brief Draws the records of @p selection's buckets into @p view, @p face's alone when @p face is not negative: for
 * each bucket and submesh, binds the mesh, the store and the bucket's records out of @p instances, sets the foliage
 * uniforms and calls @p how.submit(material); a bucket of a type's impostor level binds the impostor quad and calls
 * @p how.submit_impostor(type, is_far, nullptr), its far form's level too. Buckets past the records @p instances holds
 * (alloc_foliage_instances) are cut to them.
 * @return How many plants it drew, counted once per submesh drawn.
 */
ENGINE_EXPORT auto submit_foliage_buckets(const foliage_view_draw& draw,
                                          const foliage_draw_uniforms& uniforms,
                                          const bgfx::InstanceDataBuffer& instances,
                                          int face,
                                          const foliage_bucket_submit& how,
                                          uint32_t* draw_count = nullptr) -> uint32_t;

/**
 * @brief Copies @p selection's records into a transient instance buffer of the frame: all of them, or as many as the
 * frame still has room for (said once in the log), so a full frame draws part of the plants rather than none.
 * @return How many records it copied; 0 when there are none or the frame has no room left.
 */
ENGINE_EXPORT auto alloc_foliage_instances(const foliage_selection& selection, bgfx::InstanceDataBuffer& instances) -> uint32_t;

/// The world box of every plant of @p input as it stands, with their reach (not their swing: a still caster's box
/// does not follow the wind); an empty box for none.
ENGINE_EXPORT auto get_foliage_world_bounds(const foliage_select_input& input) -> math::bbox;

/// Appends to @p boxes the world box of each cell of @p input that holds plants and is not outside @p frustum (none:
/// every such cell), as get_foliage_world_bounds takes them.
ENGINE_EXPORT void append_foliage_cell_world_bounds(const foliage_select_input& input,
                                                    const math::frustum* frustum,
                                                    std::vector<math::bbox>& boxes);

} // namespace unravel
