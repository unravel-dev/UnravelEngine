#pragma once

#include <engine/assets/asset_handle.h>

#include <base/hash.hpp>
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
class graph_material;

/**
 * @brief A batch_key that holds no reference to its mesh and material: what a batch is looked up by without counting any.
 *
 * The pointers are only compared, never followed. A batch holds references of its own, so the pointer of an asset that
 * is gone matches none.
 */
struct batch_key_view
{
    const mesh* mesh_ptr = nullptr;
    const material* material_ptr = nullptr;
    uint16_t lod_index = 0;
    /// batch_key::is_mirrored, which is_mirrored_batch decides.
    bool is_mirrored = false;
    uint32_t submesh_index = 0;

    auto operator==(const batch_key_view& other) const -> bool = default;

    auto hash() const noexcept -> size_t
    {
        size_t seed = 0;
        utils::hash_combine(seed, mesh_ptr);
        utils::hash_combine(seed, material_ptr);
        utils::hash_combine(seed, lod_index);
        // The mirror takes the index's lowest bit, which costs no combine of its own.
        utils::hash_combine(seed, (submesh_index << 1u) | static_cast<uint32_t>(is_mirrored));
        return seed;
    }
};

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
    
    /// The key without its references: what a batch_collector looks it up and hashes it by.
    auto view() const noexcept -> batch_key_view
    {
        return {mesh_ptr.get(), material_ptr.get(), lod_index, is_mirrored, submesh_index};
    }

    /**
     * @brief Generate hash value for this batch key
     * @return Hash value suitable for use in hash tables
     */
    auto hash() const noexcept -> size_t
    {
        return view().hash();
    }
    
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

/// Whether instances whose world matrices mirror (@p is_mirrored) and that draw with @p mat make a batch of their own
/// (batch_key::is_mirrored).
auto is_mirrored_batch(const material& mat, bool is_mirrored) -> bool;

/// A shadow_batch_key that holds no references, as batch_key_view is one of a batch_key.
struct shadow_batch_key_view
{
    const mesh* mesh_ptr = nullptr;
    uint32_t lod_index = 0;
    uint32_t submesh_index = 0;
    cull_type cull = cull_type::counter_clockwise;
    const material* masked_graph = nullptr;

    auto operator==(const shadow_batch_key_view& other) const -> bool = default;

    [[nodiscard]] auto hash() const noexcept -> size_t
    {
        size_t seed = 0;
        utils::hash_combine(seed, mesh_ptr);
        utils::hash_combine(seed, lod_index);
        utils::hash_combine(seed, submesh_index);
        utils::hash_combine(seed, static_cast<std::uint8_t>(cull));
        utils::hash_combine(seed, masked_graph);
        return seed;
    }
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

    /// The key without its references, as batch_key::view.
    [[nodiscard]] auto view() const noexcept -> shadow_batch_key_view
    {
        return {mesh_ptr.get(), lod_index, submesh_index, cull, masked_graph.get()};
    }
    [[nodiscard]] auto hash() const noexcept -> size_t
    {
        return view().hash();
    }
    [[nodiscard]] auto is_valid() const -> bool;
    /// The caster's graph material draws its shadow with its own shader (masked_graph).
    [[nodiscard]] auto uses_graph_mask() const -> bool;
    [[nodiscard]] auto to_string() const -> std::string;
};

/// What a caster's material decides about the batch of its shadow.
struct shadow_batch_traits
{
    /// The surface casts a shadow at all (graph_material::casts_shadow).
    bool casts_shadow = true;
    /// shadow_batch_key::masked_graph is the material.
    bool draws_own_shadow = false;
    /// shadow_batch_key::cull.
    cull_type cull = cull_type::counter_clockwise;
};

/// The traits of a caster that draws with @p mat, or with no material when it is null, and whose world matrix mirrors it
/// or not.
auto get_shadow_batch_traits(const material* mat, bool is_mirrored) -> shadow_batch_traits;
/// The same when @p graph, what @p mat is as a graph_material, is known; null when it is none.
auto get_shadow_batch_traits(const material* mat, const graph_material* graph, bool is_mirrored) -> shadow_batch_traits;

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
