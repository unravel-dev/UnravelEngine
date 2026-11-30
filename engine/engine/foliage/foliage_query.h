#pragma once
#include <engine/engine_export.h>

#include <engine/foliage/foliage_store.h>

#include <math/math.h>

#include <cstdint>
#include <limits>
#include <unordered_set>
#include <vector>

namespace unravel
{

class foliage_component;

/// The space a plant query reaches around its centre.
enum class foliage_query_shape : uint8_t
{
    /// Within the radius of the centre.
    sphere,
    /// Within the radius of the centre across x and z, at any height, as a brush reaches.
    column,
};

/// A plant placed or found, in world space.
struct foliage_world_instance
{
    uint32_t id = 0;
    uint16_t type = 0;
    math::vec3 position{0.0f};
    math::vec3 up{0.0f, 1.0f, 0.0f};
    /// Radians about the up axis.
    float yaw = 0.0f;
    float scale = 1.0f;
    /// The plant's whole turn in world space, from its up axis and its yaw: set by foliage_to_world, and not read by
    /// foliage_to_local.
    math::quat rotation{math::identity<math::quat>()};
};

/// What a plant query looks for.
struct foliage_query_params
{
    /// The world point the query looks around.
    math::vec3 centre{0.0f};
    /// Metres around the centre; below 0, or not finite, every plant is in reach.
    float radius = -1.0f;
    foliage_query_shape shape = foliage_query_shape::sphere;
    /// The most plants found: the nearest to the centre (across x and z for a column).
    size_t limit = std::numeric_limits<size_t>::max();
    /// The palette index of the one type looked for; below 0 for every type.
    int32_t type = -1;
    /// Below 1, leaves out the plants a density this low thins (foliage_thinning_rank), as the draw does.
    float density = 1.0f;
    /// Plant ids left out, as hidden plants are; null for none.
    const std::unordered_set<uint32_t>* hidden = nullptr;
};

/// The world matrix of @p component's entity: the space its store's plants are in.
ENGINE_EXPORT auto get_foliage_component_world(const foliage_component& component) -> math::mat4;

/// The largest scale @p world gives a length: a plant's world scale is its scale times this.
ENGINE_EXPORT auto get_foliage_world_max_scale(const math::mat4& world) -> float;

/// The smallest scale @p world gives a length, above 0: a world radius divided by it reaches every component-space
/// point the world circle holds, however unevenly the axes are scaled.
ENGINE_EXPORT auto get_foliage_world_min_scale(const math::mat4& world) -> float;

/// Whether world @p a and @p b lie within @p radius of each other across x and z.
inline auto is_within_foliage_column(const math::vec3& a, const math::vec3& b, float radius) -> bool
{
    const float dx = a.x - b.x;
    const float dz = a.z - b.z;
    return dx * dx + dz * dz <= radius * radius;
}

/// @p placement, a plant in the space whose world matrix is @p world, in world space. A mirroring world keeps the
/// plant's up axis and turns it as its mirror image would stand.
ENGINE_EXPORT auto foliage_to_world(const math::mat4& world, const foliage_placement& placement) -> foliage_world_instance;

/// @p item, a world-space plant, in the space whose world matrix is @p world: its position, up axis, yaw, scale, type
/// and id (its rotation is not read), marked painted.
ENGINE_EXPORT auto foliage_to_local(const math::mat4& world, const foliage_world_instance& item) -> foliage_placement;

/**
 * @brief The indices of the held cells of @p store that the circle of @p radius around component-space @p centre
 * meets; every cell for a radius below 0 or not finite. A circle wider than the held cells tests each held cell, so
 * the work never grows past the store's.
 */
ENGINE_EXPORT auto foliage_cells_near(const foliage_store& store, const math::vec3& centre, float radius) -> std::vector<size_t>;

/**
 * @brief The plants of @p store, in the space whose world matrix is @p world, that @p params looks for, nearest to
 * its centre first. Only the cells the radius reaches are read.
 */
ENGINE_EXPORT auto query_foliage(const foliage_store& store, const math::mat4& world, const foliage_query_params& params)
    -> std::vector<foliage_world_instance>;

} // namespace unravel
