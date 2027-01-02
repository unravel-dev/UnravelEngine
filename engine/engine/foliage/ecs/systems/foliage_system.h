#pragma once
#include <engine/engine_export.h>

#include <context/context.hpp>
#include <engine/assets/asset_handle.h>
#include <engine/frame_times.h>

#include <entt/entity/fwd.hpp>
#include <hpp/uuid.hpp>
#include <math/math.h>

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <tuple>
#include <vector>

namespace gfx
{
struct texture;
}

namespace unravel
{

class scene;
class mesh;
class material;
class foliage_component;
class terrain_component;
class foliage_scatter_ring;
class foliage_gpu_store;
class foliage_store;
class foliage_colliders;
class foliage_interactors;
struct foliage_interaction;
struct foliage_type;
struct foliage_scatter_source;
struct foliage_select_input;

/// Which plants of a Foliage component a draw holds.
enum class foliage_draw_source : uint8_t
{
    /// The store's: painted, converted and Generated.
    store,
    /// Its Around Camera rules', grown around the view's camera.
    around_camera,
};

/// foliage_type_draw::impostor_lod of a type that draws no impostor: past every level a draw names.
constexpr uint8_t FOLIAGE_NO_IMPOSTOR = 0xFF;

/// What a type of a Foliage component draws this frame, resolved from its asset and mesh.
struct foliage_type_draw
{
    std::shared_ptr<foliage_type> type;
    std::shared_ptr<mesh> mesh_ptr;
    /// Its mesh is still loading (a mesh that failed, or that the type does not name, never loads).
    bool is_mesh_loading = false;
    /// The material of each of the mesh's slots: the type's, else the mesh's imported one; null while loading.
    std::vector<std::shared_ptr<material>> materials;
    /// Each level's submesh node transforms (model root relative), by level and submesh.
    const std::vector<std::vector<math::mat4>>* node_transforms = nullptr;
    /// The impostor's atlases, while the type draws a current impostor and all three are loaded.
    std::shared_ptr<gfx::texture> impostor_color;
    std::shared_ptr<gfx::texture> impostor_normal;
    std::shared_ptr<gfx::texture> impostor_subsurface;
    /// The level that draws the impostor (foliage_lod_table::impostor_lod); FOLIAGE_NO_IMPOSTOR when it draws none.
    uint8_t impostor_lod = FOLIAGE_NO_IMPOSTOR;
    /// The level that draws the impostor's far form (foliage_lod_table::far_impostor_lod); FOLIAGE_NO_IMPOSTOR when it
    /// draws none.
    uint8_t far_impostor_lod = FOLIAGE_NO_IMPOSTOR;
    /// A material of its mesh lights by the Foliage shading model: its impostor's texels with a subsurface colour light so
    /// too (the atlases keep no shading model; bark and the like have no subsurface colour).
    bool is_foliage_shaded = false;
    /// A material of its mesh moves its vertices by a World Position Offset that animates
    /// (graph_material::is_world_position_offset_animated): its plants move without wind, in the velocity pass.
    bool has_animated_offset = false;
    /// A material of its mesh casts a shadow that changes every frame (graph_material::is_shadow_animated: a World
    /// Position Offset or an Opacity Mask that animates): its plants near the camera change in their shadows when small
    /// enough (apply_foliage_wind).
    bool has_animated_shadow = false;
    /// A material of its mesh may cast its shadow from outside the plants' bounds (graph_material::has_unbounded_shadow).
    bool has_unbounded_shadow = false;
    /// How the type answers the wind (get_foliage_type_wind, foliage_wind.sh's u_foliage_wind): its Wind Bend, its Wind
    /// Flutter, its Wind Distance (very far for none), and how it moves in its shadows (apply_foliage_wind:
    /// FOLIAGE_SHADOW_STILL, FOLIAGE_SHADOW_SWAYS or FOLIAGE_SHADOW_MOVES).
    math::vec4 wind{0.0f};
    /// Its mesh as the wind reads it (get_foliage_type_shape, u_foliage_shape): its lowest y, 1 over its height, its
    /// height, and the height of the centre of its bounds.
    math::vec4 shape{0.0f, 1.0f, 1.0f, 0.0f};
    /// How it sways beyond its lean (get_foliage_type_sway, foliage_wind.sh's u_foliage_sway[0]): its Wind Stiffness,
    /// its Branch Sway and its Interaction.
    math::vec4 sway{0.0f};
    /// Where its branches reach out from (get_foliage_type_branches, foliage_wind.sh's u_foliage_sway[1]): the x and z of
    /// its trunk's axis in the mesh's root space (its origin without a trunk), the trunk's radius, and 1 over how far
    /// past it the mesh reaches.
    math::vec4 branches{0.0f};
    /// Its thinning as the view drawing it sees it (get_foliage_type_thinning, u_foliage_thinning); all 0 when it does not thin.
    math::vec4 thinning{0.0f};
    /// Its Base Shade as the shaders read it (get_foliage_type_base_light, u_foliage_params.w): the log2 of the share of
    /// the light its plants' lowest point gets; 0 for all of it.
    float base_light = 0.0f;
    /// Its canopy as the shaders read it (get_foliage_type_canopy, foliage_canopy.sh's u_foliage_canopy); all 0 (all
    /// the ambient light everywhere) without Canopy Occlusion or a canopy.
    std::array<math::vec4, 2> canopy{};

    /// Whether level @p lod draws the impostor, in its full form or its far one.
    auto is_impostor_lod(uint32_t lod) const -> bool
    {
        return lod == impostor_lod || lod == far_impostor_lod;
    }

    /// Whether its plants sway in a wind blowing with @p turbulence (0 to 1): it bends, its branches sway, or it
    /// flutters in a turbulent wind.
    auto sways(float turbulence) const -> bool
    {
        return wind.x > 0.0f || sway.y > 0.0f || wind.y * turbulence > 0.0f;
    }

    /// Whether its plants move from one frame to the next under a wind blowing with @p turbulence (none while
    /// @p is_blowing is false): they sway, or a material's World Position Offset animates them.
    auto moves(bool is_blowing, float turbulence) const -> bool
    {
        return has_animated_offset || (is_blowing && sways(turbulence));
    }
};

/// Whether bodies lay plants of @p component over: its Bodies Bend Plants is on and a loaded type of it, its rules'
/// types included, lays its plants over (get_foliage_type_interaction).
ENGINE_EXPORT auto lays_foliage_plants_over(const foliage_component& component) -> bool;

/**
 * @class foliage_system
 * @brief Keeps the Foliage components' types and stores loading, and their instances on the GPU between frames
 * (foliage_gpu_store, one per store asset, kept by its id so a reload of the same instances uploads nothing). The
 * pipeline asks it for a component's draw input each view.
 */
class ENGINE_EXPORT foliage_system
{
public:
    foliage_system();
    ~foliage_system();

    auto init(rtti::context& ctx) -> bool;
    auto deinit(rtti::context& ctx) -> bool;

    /// Starts the loads of every Foliage component's types and store in @p scn, so they are there when drawn, and while
    /// the simulation runs gives the main scene's plants near moving bodies their colliders (foliage_colliders).
    void on_frame_update(scene& scn, const frame_times& times);

    /// Takes away the colliders of a Foliage component that goes.
    static void on_destroy_component(entt::registry& r, entt::entity e);

    /**
     * @brief The draw input of @p component's plants of @p source for this frame, for the view @p view (one view's
     * draws and its shadows share it) whose camera is at @p eye (world) with a projection of focal scale @p focal: the
     * store loaded and synced to the GPU, or the Around Camera rules' ring of cells brought up to the camera (generated
     * on the thread pool, without the plants thinning leaves out at that focal scale; nothing waits), and the types
     * resolved and prepared for the culling (@p input, @p types). @p world is set to the space the plants stand in.
     * False while there is nothing to draw yet.
     */
    auto prepare(const foliage_component& component,
                 foliage_draw_source source,
                 const void* view,
                 const math::vec3& eye,
                 float focal,
                 math::mat4& world,
                 foliage_select_input& input,
                 std::vector<foliage_type_draw>& types,
                 foliage_gpu_store*& gpu) -> bool;

    /// Sets the project's foliage settings (settings::graphics_settings::foliage_settings): the scales on top of each
    /// component's Density Scale and Distance Scale, the metres within which plants sway in their shadows, and the
    /// seconds bodies' trails take to fade (0 lays no plant over).
    void set_project_settings(float density, float distance, float shadow_wind_distance, float interaction_recovery);

    /// The project's foliage Density Scale, 0 to 1: the share of every component's drawn plants it keeps.
    auto get_project_density() const -> float
    {
        return project_density_;
    }

    /// The share of @p component's plants drawn, 0 to 1: its Density Scale times the project's.
    auto get_drawn_density(const foliage_component& component) const -> float;

    /**
     * @brief The culling's input for @p component's plants as its views draw them, its store and cells aside: its
     * palette's types prepared as for a draw, its world, and its density, distance scale and hidden plants with the
     * project's settings; what view_foliage_plant reads. @p types gets the types as a draw resolves them (their
     * meshes, materials and nodes). False when none of its types is drawn yet.
     */
    auto prepare_select_input(const foliage_component& component, foliage_select_input& input, std::vector<foliage_type_draw>& types)
        -> bool;

    /// Metres from the camera within which swaying plants sway in their shadows (the project's foliage Shadow Wind
    /// Distance); 0 casts every shadow still.
    auto get_shadow_wind_distance() const -> float
    {
        return project_shadow_wind_distance_;
    }

    /// Seconds the plants bodies laid over take to stand up again (the project's foliage Interaction Recovery); 0 lays
    /// no plant over.
    auto get_interaction_recovery() const -> float
    {
        return project_interaction_recovery_;
    }

    /// Every stamp the bodies of the main scene lay this frame while the game runs (foliage_interactors), which each
    /// draw picks from (select_foliage_interaction); none in edit mode.
    auto get_interaction() const -> const foliage_interaction&;

    /// Lets go of the GPU copies of stores, and the rings of Around Camera rules, nothing drew for a while; once a
    /// render frame.
    void release_idle();

    /// The GPU copy of the store with id @p uid, when there is one.
    auto find_gpu_store(const hpp::uuid& uid) const -> const foliage_gpu_store*;

    /**
     * @brief The store @p handle names: loaded, else, while it loads again after its file changed (a stroke's end),
     * the one last drawn, so the plants do not vanish between the write and the reload; null before its first load.
     */
    auto find_store(const asset_handle<foliage_store>& handle) const -> std::shared_ptr<const foliage_store>;

    /**
     * @brief How many plants of the store @p handle names the project's foliage Density Scale keeps, which is all a
     * build of it holds (foliage_store::count_kept_instances); 0 before the store's first load. Counted once a change
     * of the store or of the density and kept while the store is. Main thread.
     */
    auto get_kept_instance_count(const asset_handle<foliage_store>& handle) -> size_t;

private:
    /// The physics world is made or torn down with play: the plants' colliders start over.
    void on_play_begin(rtti::context& ctx);
    void on_play_end(rtti::context& ctx);

    struct mesh_cache_entry
    {
        std::weak_ptr<mesh> mesh_ptr;
        std::vector<std::vector<math::mat4>> node_transforms;
        std::vector<asset_handle<material>> imported_materials;
        uint32_t used_frame = 0;
    };
    auto get_mesh_entry(const std::shared_ptr<mesh>& mesh_ptr) -> mesh_cache_entry&;
    /// Resolves @p palette into @p types and the culling's @p input types; whether any of them is drawn.
    auto prepare_types(const std::vector<asset_handle<foliage_type>>& palette,
                       bool casts_shadows,
                       foliage_select_input& input,
                       std::vector<foliage_type_draw>& types) -> bool;
    /// Fills @p input (and @p types) with @p component's world, density, distance scale, hidden plants and types.
    auto prepare_component_input(const foliage_component& component,
                                 foliage_select_input& input,
                                 std::vector<foliage_type_draw>& types) -> bool;
    /// prepare for the store.
    auto prepare_store(const foliage_component& component,
                       math::mat4& world,
                       foliage_select_input& input,
                       std::vector<foliage_type_draw>& types,
                       foliage_gpu_store*& gpu) -> bool;
    /// prepare for the Around Camera rules.
    auto prepare_around_camera(const foliage_component& component,
                               const void* view,
                               const math::vec3& eye,
                               float focal,
                               math::mat4& world,
                               foliage_select_input& input,
                               std::vector<foliage_type_draw>& types,
                               foliage_gpu_store*& gpu) -> bool;

    /// A Foliage component's Around Camera rules around one view's camera, and its GPU copy.
    struct scatter_entry
    {
        std::unique_ptr<foliage_scatter_ring> ring;
        std::unique_ptr<foliage_gpu_store> gpu;
        /// The rules' types, each once, and the fingerprint of the rules they were taken from.
        std::vector<asset_handle<foliage_type>> palette;
        uint64_t rules_key = 0;
        /// The id of the terrain's entity the ring grows on.
        hpp::uuid terrain_id;
        /// The sources the ring grows, the fingerprint of everything they are made from, and the density they grow at.
        std::shared_ptr<const std::vector<foliage_scatter_source>> sources;
        uint64_t key = 0;
        float density = 1.0f;
        uint32_t used_frame = 0;
        uint32_t updated_frame = 0xffffffffu;
    };
    /// An entry's place: the component's entity (its id, else the component without one) and the view.
    struct scatter_key
    {
        hpp::uuid owner;
        const void* component = nullptr;
        const void* view = nullptr;

        auto operator<(const scatter_key& other) const -> bool
        {
            return std::tie(owner, component, view) < std::tie(other.owner, other.component, other.view);
        }
    };
    /**
     * @brief The entry of @p component for @p view, whose camera is at @p eye (the terrain's space): its own, else one
     * of the same entity that no view drew this frame, the nearest to the camera (a scene reload makes the component and
     * the view anew: their cells are kept), else a new one.
     */
    auto get_scatter_entry(const foliage_component& component, const void* view, const math::vec3& eye) -> scatter_entry&;
    /// Gives @p entry the sources its ring grows @p component's Around Camera rules by on @p terrain, with @p types at
    /// @p density, @p distance and @p focal, when what they are made from changed: none for a type without its mesh.
    void refresh_scatter_sources(scatter_entry& entry,
                                 const foliage_component& component,
                                 const terrain_component& terrain,
                                 const std::vector<foliage_type_draw>& types,
                                 const foliage_select_input& input,
                                 float density,
                                 float distance,
                                 float focal);
    /// Hands @p ring to retired_rings_ until its jobs are done.
    void retire(std::unique_ptr<foliage_scatter_ring> ring);
    /// The jobs the rings may still queue this render frame.
    auto get_scatter_job_budget() -> uint32_t&;

    std::shared_ptr<int> sentinel_ = std::make_shared<int>(0);
    std::unique_ptr<foliage_colliders> colliders_;
    std::unique_ptr<foliage_interactors> interactors_;
    /// Seconds of game time bodies bent plants for since play began: what the bodies' trails age by.
    double interaction_time_ = 0.0;
    /// Where the main scene's cameras are this frame: with more bodies than the interactors take, the nearest bend
    /// plants.
    std::vector<math::vec3> interaction_eyes_;
    std::map<hpp::uuid, std::unique_ptr<foliage_gpu_store>> gpu_stores_;
    /// The last get_kept_instance_count of each store: the store it counted (dropped with it, release_idle), its
    /// revision and the density, and the count.
    struct kept_count
    {
        std::weak_ptr<const foliage_store> store;
        uint64_t revision = 0;
        float density = -1.0f;
        size_t count = 0;
    };
    std::map<hpp::uuid, kept_count> kept_counts_;
    std::map<const mesh*, mesh_cache_entry> meshes_;
    std::map<scatter_key, scatter_entry> scatter_;
    /// Rings let go of whose jobs still run: they go once those are done, on the main thread.
    std::vector<std::unique_ptr<foliage_scatter_ring>> retired_rings_;
    uint32_t scatter_budget_frame_ = 0xffffffffu;
    uint32_t scatter_job_budget_ = 0;
    uint32_t released_frame_ = 0;
    float project_density_ = 1.0f;
    float project_distance_ = 1.0f;
    float project_shadow_wind_distance_ = 15.0f;
    float project_interaction_recovery_ = 1.5f;
};

} // namespace unravel
