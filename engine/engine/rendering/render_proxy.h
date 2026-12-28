#pragma once
#include <engine/engine_export.h>
#include <engine/rendering/submesh_lists.h>

#include <math/math.h>

#include <atomic>
#include <cstdint>
#include <vector>

namespace unravel
{

/**
 * @brief Retained per-model render proxy data used by the culling/LOD code.
 *
 * Stores cached world-space bounds for every renderable surface of a model:
 *  - one AABB per (submesh, transform instance) pair for non-skinned submeshes,
 *    mirroring the layout of @ref submesh_pose_mat4 (outer index = submesh index,
 *    inner index = transform instance),
 *  - one animated AABB per submesh index for skinned submeshes, derived from the
 *    per-bone bind-space bounds transformed by the current bone world transforms.
 *
 * The data is refreshed by @ref model_component whenever poses/transforms are
 * updated (dirty tracking via @ref version), and consumed by the @ref model
 * submit paths so per-submesh visibility tests become cheap AABB-vs-frustum
 * checks instead of per-draw OBB classification. Unpopulated bounds mean "no
 * cached data" and consumers must fall back to conservative behavior (draw).
 */
struct submesh_render_proxies
{
    /// Cached world-space bounds per (submesh, transform instance). Mirrors
    /// submesh_pose_mat4::submesh_to_transform_indices layout.
    submesh_lists<math::bbox> instance_bounds;

    /// Cached world-space animated bounds per skinned submesh index.
    std::vector<math::bbox> skinned_bounds;

    /// Union of all skinned submesh bounds (world space). Unpopulated when the
    /// model has no skinned submeshes or bone bounds are unavailable.
    math::bbox animated_bounds;

    /// Union of all populated per-instance bounds (world space), accumulated during
    /// refresh so whole-model bounds don't need to walk the per-instance lists.
    math::bbox instance_bounds_union;

    /// Taken anew on every refresh, and by no other model's: two equal ones are of the same pose. A copy keeps its
    /// source's until its own refresh.
    uint64_t version{0};

    void clear()
    {
        instance_bounds.clear();
        skinned_bounds.clear();
        animated_bounds = {};
        instance_bounds_union = {};
    }

    void begin_refresh(size_t submesh_count)
    {
        // The lists are emptied in place, so that a model that moves allocates none.
        instance_bounds.resize(submesh_count);
        for(auto& bounds : instance_bounds)
        {
            bounds.clear();
        }
        skinned_bounds.clear();
        animated_bounds = {};
        instance_bounds_union = {};
        static std::atomic<uint64_t> last_version{0};
        version = last_version.fetch_add(1, std::memory_order_relaxed) + 1;
    }

    void add_instance_bounds(uint32_t submesh_index, const math::bbox& world_bounds)
    {
        if(submesh_index >= instance_bounds.size())
        {
            instance_bounds.resize(submesh_index + 1);
        }
        instance_bounds[submesh_index].emplace_back(world_bounds);
        if(world_bounds.is_populated())
        {
            instance_bounds_union.add_point(world_bounds.min);
            instance_bounds_union.add_point(world_bounds.max);
        }
    }

    /**
     * @brief Gets the cached world bounds for a (submesh, instance) pair.
     * @return Pointer to populated bounds, or nullptr when no cached data exists.
     */
    auto get_instance_bounds(uint32_t submesh_index, size_t instance_index) const -> const math::bbox*
    {
        if(submesh_index >= instance_bounds.size())
        {
            return nullptr;
        }
        const auto& bounds_list = instance_bounds[submesh_index];
        if(instance_index >= bounds_list.size())
        {
            return nullptr;
        }
        const auto& bounds = bounds_list[instance_index];
        return bounds.is_populated() ? &bounds : nullptr;
    }

    /**
     * @brief Gets the cached animated world bounds for a skinned submesh.
     * @return Pointer to populated bounds, or nullptr when no cached data exists.
     */
    auto get_skinned_bounds(uint32_t submesh_index) const -> const math::bbox*
    {
        if(submesh_index >= skinned_bounds.size())
        {
            return nullptr;
        }
        const auto& bounds = skinned_bounds[submesh_index];
        return bounds.is_populated() ? &bounds : nullptr;
    }

    auto has_animated_bounds() const -> bool
    {
        return animated_bounds.is_populated();
    }

    auto has_instance_bounds() const -> bool
    {
        return instance_bounds_union.is_populated();
    }
};

} // namespace unravel
