#pragma once

#include <engine/assets/asset_handle.h>

#include <graphics/texture.h>
#include <math/math.h>

#include <cstdint>
#include <memory>
#include <hpp/optional.hpp>
#include <string>

#include "material.h"

namespace unravel
{
class mesh;
class material;

/**
 * @brief Batch key structure for grouping compatible draw calls.
 * 
 * Objects with identical batch keys can be rendered together in a single
 * instanced draw call, significantly reducing CPU overhead.
 * Uses shared_ptr to support both asset handles and material/mesh instances.
 */
struct batch_key
{
    /// Shared pointer to the mesh geometry
    std::shared_ptr<mesh> mesh_ptr;
    
    /// Shared pointer to the material
    std::shared_ptr<material> material_ptr;
    
    /// Level of detail index. Of 16 bits, so that the mirror fits beside it: a key is copied and compared per instance.
    uint16_t lod_index = 0;

    /// The instances' world matrices mirror the submesh (math::is_mirrored) and its material hides one of its sides. One
    /// draw culls one side, so such instances never share a batch with plain ones; a two-sided surface's all do.
    bool is_mirrored = false;
    
    /// Submesh index within the mesh
    uint32_t submesh_index = 0;
    
    /**
     * @brief Default constructor
     */
    batch_key() = default;
    
    /**
     * @brief Constructor with shared pointers
     * @param mesh_ptr Shared pointer to mesh geometry
     * @param material_ptr Shared pointer to material
     * @param lod_index Level of detail index (0 = highest detail)
     * @param submesh_index Submesh index within the mesh (0-based)
     * @param is_mirrored Whether the instances' world matrices mirror the submesh
     */
    batch_key(std::shared_ptr<mesh> mesh_ptr,
              std::shared_ptr<material> material_ptr,
              uint32_t lod_index,
              uint32_t submesh_index,
              bool is_mirrored);
    
    /**
     * @brief Three-way comparison operator for sorting and equality
     * @param other Other batch key to compare with
     * @return Comparison result
     */
    auto operator<=>(const batch_key& other) const = default;
    
    /**
     * @brief Equality comparison operator
     * @param other Other batch key to compare with
     * @return True if keys are equal
     */
    auto operator==(const batch_key& other) const -> bool = default;
    
    /**
     * @brief Generate hash value for this batch key
     * @return Hash value suitable for use in hash tables
     */
    auto hash() const noexcept -> size_t;
    
    /**
     * @brief Check if this batch key is valid
     * @return True if both mesh and material pointers are valid
     */
    auto is_valid() const -> bool;
    
    /**
     * @brief Convert batch key to string for debugging
     * @return String representation of the batch key
     */
    auto to_string() const -> std::string;
};

/**
 * @brief Batch key for shadow depth passes, geometry first.
 *
 * Shadows batch on (mesh, lod, submesh, cull); a graph material that draws its own shadow splits on the material
 * itself: its own shader clips the shadow by its Opacity Mask or moves it by its World Position Offset.
 */
struct shadow_batch_key
{
    std::shared_ptr<mesh> mesh_ptr;
    uint32_t lod_index = 0;
    uint32_t submesh_index = 0;
    /// The faces its draw culls (get_drawn_cull): mirrored casters cull the other ones and make a batch of their own.
    cull_type cull = cull_type::counter_clockwise;
    /// A graph material (graph_material) that draws its own shadow (graph_material::draws_own_shadow); null for every
    /// other caster.
    std::shared_ptr<material> masked_graph;

    shadow_batch_key() = default;

    shadow_batch_key(std::shared_ptr<mesh> mesh, uint32_t lod, uint32_t submesh, cull_type cull_type);

    auto operator<=>(const shadow_batch_key& other) const -> std::strong_ordering;
    auto operator==(const shadow_batch_key& other) const -> bool;

    [[nodiscard]] auto hash() const noexcept -> size_t;
    [[nodiscard]] auto is_valid() const -> bool;
    /// The caster's graph material draws its shadow with its own shader (masked_graph).
    [[nodiscard]] auto uses_graph_mask() const -> bool;
    [[nodiscard]] auto to_string() const -> std::string;
};

/// Build a shadow batch key from mesh geometry, the caster's material and whether its world matrix mirrors it.
auto make_shadow_batch_key(const std::shared_ptr<mesh>& mesh_ptr,
                           uint32_t lod_index,
                           uint32_t submesh_index,
                           const std::shared_ptr<material>& material_ptr,
                           bool is_mirrored) -> shadow_batch_key;

} // namespace unravel

/**
 * @brief Hash specialization for batch_key to enable use in std::unordered_map
 */
namespace std
{
template<>
struct hash<unravel::batch_key>
{
    auto operator()(const unravel::batch_key& key) const noexcept -> size_t
    {
        return key.hash();
    }
};

template<>
struct hash<unravel::shadow_batch_key>
{
    auto operator()(const unravel::shadow_batch_key& key) const noexcept -> size_t
    {
        return key.hash();
    }
};
}
