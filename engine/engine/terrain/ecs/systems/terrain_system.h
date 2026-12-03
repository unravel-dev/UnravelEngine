#pragma once
#include <engine/engine_export.h>

#include <context/context.hpp>
#include <engine/frame_times.h>
#include <engine/terrain/terrain_data.h>

#include <entt/entity/fwd.hpp>

#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace unravel
{

class scene;
class terrain_component;
class terrain_layer_arrays;
class terrain_sun_shadow;
struct terrain_layer;

/**
 * @class terrain_system
 * @brief Gives each terrain the baked data its bake key names, and its collision while playing.
 *
 * Baked terrains are found by key: in a cache the editor publishes its bakes to (so a play start's reload finds them at
 * once), else in the file the bake was written to (get_bake_path). A scene without a terrain costs one empty-storage
 * test a frame.
 */
class terrain_system
{
public:
    terrain_system();
    ~terrain_system();

    auto init(rtti::context& ctx) -> bool;
    auto deinit(rtti::context& ctx) -> bool;

    /// Gives every terrain of @p scn the data its key names, and while playing, collision that matches it.
    void on_frame_update(scene& scn, const frame_times& times);

    /// Removes the colliders of the terrain whose component goes.
    static void on_destroy_component(entt::registry& r, entt::entity e);

    /**
     * @brief Makes @p data the terrain of its key: terrains whose bake key it is take it at their next update. The
     * system keeps the most recent publishes alive, so a terrain reloaded with its scene finds its data again.
     */
    void publish(std::shared_ptr<const terrain_data> data);

    /// The data of @p key: published or loaded before, else read from its file; null when there is none. A key whose
    /// file could not be read is not read again until a bake of it is published.
    auto find(uint64_t key) -> std::shared_ptr<const terrain_data>;

    /// The file the bake of @p key is kept in: app:/compiled/.terrain/<key>.tdata, a folder no data folder of the
    /// project compiles into.
    static auto get_bake_path(uint64_t key) -> fs::path;

    /**
     * @brief The terrain a mesh at @p at blends into (Terrain Surface, Height Above Terrain): the active, baked terrain
     * under it, else the one nearest to it across the ground; null when @p registry has none.
     */
    static auto find_terrain_near(entt::registry& registry, const math::vec3& at) -> const terrain_component*;

    /**
     * @brief The arrays of @p layers' textures, one for each set of textures and shared by every view, the GI's card
     * captures and the editor: their reads start at the first ask, and arrays nothing asked for in a while are let go.
     * Call from the main thread.
     */
    auto get_layer_arrays(const std::vector<terrain_layer>& layers) -> std::shared_ptr<terrain_layer_arrays>;

    /**
     * @brief The terrain sun shadow map of the scene of @p registry, shared by every view of it: made at the first ask,
     * and let go with its textures once nothing has updated it in a while. Call from the main thread.
     */
    auto get_sun_shadow(const entt::registry& registry) -> terrain_sun_shadow&;

private:
    void on_play_begin(rtti::context& ctx);
    void on_play_end(rtti::context& ctx);
    /// Gives @p terrain colliders for its data where it stands, or removes them when it has none, does not collide or
    /// is inactive.
    void sync_colliders(rtti::context& ctx, terrain_component& terrain);
    /// Lets go of the layer arrays nothing asked for in a while, once a render frame.
    void release_idle_layer_arrays();
    /// Lets go of the sun shadow maps nothing updated in a while, once a render frame, and of every one at once when
    /// the project's graphics settings turn them off.
    void release_idle_sun_shadows();

    std::shared_ptr<int> sentinel_ = std::make_shared<int>(0);
    std::mutex mutex_;
    /// Every terrain_data the system handed out, by key, while anything holds it.
    std::unordered_map<uint64_t, std::weak_ptr<const terrain_data>> known_;
    /// The most recent publishes, kept alive.
    std::deque<std::shared_ptr<const terrain_data>> recent_;
    /// Keys whose file was missing or held another bake.
    std::unordered_set<uint64_t> unreadable_;
    /// A hash of what each terrain entity's colliders were made from (data, place, material, layers), while playing.
    std::unordered_map<entt::entity, uint64_t> collider_signatures_;
    /// The layer arrays by terrain_layer_arrays::get_key, with the render frame they were last asked for.
    struct layer_arrays_entry
    {
        std::shared_ptr<terrain_layer_arrays> arrays;
        uint32_t used_frame = 0;
        /// The render frame the arrays last looked for the compiled files of textures still being compiled.
        uint32_t awaited_check_frame = 0;
        /// Arrays being made again now a texture compiled: they replace arrays once made, so nothing draws flat between.
        std::shared_ptr<terrain_layer_arrays> next;
    };
    std::unordered_map<uint64_t, layer_arrays_entry> layer_arrays_;
    /// The render frame the idle arrays were last let go in.
    uint32_t layer_arrays_swept_frame_ = 0;
    /// The sun shadow map of each scene that asked for one, by its registry. A scene made where a closed one's registry
    /// was takes its entry over, which builds its own map at once.
    std::unordered_map<const entt::registry*, std::unique_ptr<terrain_sun_shadow>> sun_shadows_;
    /// The render frame the idle maps were last let go in.
    uint32_t sun_shadows_swept_frame_ = 0;
};

} // namespace unravel
