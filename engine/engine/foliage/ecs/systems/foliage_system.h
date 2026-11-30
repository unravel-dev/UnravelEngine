#pragma once
#include <engine/engine_export.h>

#include <context/context.hpp>
#include <engine/assets/asset_handle.h>
#include <engine/frame_times.h>

#include <hpp/uuid.hpp>
#include <math/math.h>

#include <cstdint>
#include <map>
#include <memory>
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
class foliage_gpu_store;
class foliage_store;
struct foliage_type;
struct foliage_select_input;

/// foliage_type_draw::impostor_lod of a type that draws no impostor: past every level a draw names.
constexpr uint8_t FOLIAGE_NO_IMPOSTOR = 0xFF;

/// What a type of a Foliage component draws this frame, resolved from its asset and mesh.
struct foliage_type_draw
{
    std::shared_ptr<foliage_type> type;
    std::shared_ptr<mesh> mesh_ptr;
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
};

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

    /// Starts the loads of every Foliage component's types and store in @p scn, so they are there when drawn.
    void on_frame_update(scene& scn, const frame_times& times);

    /**
     * @brief The draw input of @p component for this frame: its loaded store synced to the GPU, its types resolved and
     * prepared for the culling (@p input, @p types). False while its store or every type is still loading.
     * @param world The component's entity to world.
     */
    auto prepare(const foliage_component& component,
                 const math::mat4& world,
                 foliage_select_input& input,
                 std::vector<foliage_type_draw>& types,
                 foliage_gpu_store*& gpu) -> bool;

    /// Lets go of the GPU copies of stores nothing drew for a while; once a render frame.
    void release_idle();

    /// The GPU copy of the store with id @p uid, when there is one.
    auto find_gpu_store(const hpp::uuid& uid) const -> const foliage_gpu_store*;

    /**
     * @brief The store @p handle names: loaded, else, while it loads again after its file changed (a stroke's end),
     * the one last drawn, so the plants do not vanish between the write and the reload; null before its first load.
     */
    auto find_store(const asset_handle<foliage_store>& handle) const -> std::shared_ptr<const foliage_store>;

private:
    struct mesh_cache_entry
    {
        std::weak_ptr<mesh> mesh_ptr;
        std::vector<std::vector<math::mat4>> node_transforms;
        std::vector<asset_handle<material>> imported_materials;
        uint32_t used_frame = 0;
    };
    auto get_mesh_entry(const std::shared_ptr<mesh>& mesh_ptr) -> mesh_cache_entry&;

    std::shared_ptr<int> sentinel_ = std::make_shared<int>(0);
    std::map<hpp::uuid, std::unique_ptr<foliage_gpu_store>> gpu_stores_;
    std::map<const mesh*, mesh_cache_entry> meshes_;
    uint32_t released_frame_ = 0;
};

} // namespace unravel
