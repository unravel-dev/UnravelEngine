#pragma once
#include <engine/engine_export.h>

#include <engine/foliage/foliage_store.h>

#include <math/math.h>

#include <cstdint>
#include <functional>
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

/// The length of @p world's longest axis: a plant's world scale is its scale times this.
ENGINE_EXPORT auto get_foliage_world_max_scale(const math::mat4& world) -> float;

/// The smallest scale @p world gives a length in any direction, above 0: a world radius divided by it reaches every
/// component-space point the world circle holds, however unevenly the axes are scaled and whether or not they are at
/// right angles.
ENGINE_EXPORT auto get_foliage_world_min_scale(const math::mat4& world) -> float;

/// Whether the plant with id @p id is drawn at all: not thinned at @p density (foliage_thinning_rank), and not among
/// the @p hidden ids (null for none).
inline auto is_foliage_plant_kept(uint32_t id, float density, const std::unordered_set<uint32_t>* hidden) -> bool
{
    return (density >= 1.0f || foliage_thinning_rank(id) < density) && (hidden == nullptr || hidden->count(id) == 0);
}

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

/// The world matrix of @p plant: its place, its turn (rotation) and its uniform scale.
ENGINE_EXPORT auto get_foliage_plant_matrix(const foliage_world_instance& plant) -> math::mat4;

/// The matrix that places @p plant in its component's space: its place, its turn (up axis and yaw) and its uniform
/// scale. The component's world matrix times it is the matrix the plant is drawn with.
ENGINE_EXPORT auto get_foliage_placement_matrix(const foliage_placement& plant) -> math::mat4;

/// The plant of type @p type that world @p matrix places: its place, its up axis and turn about it, and its scale (the
/// mean of the matrix's axes): get_foliage_plant_matrix's inverse for a matrix it made.
ENGINE_EXPORT auto make_foliage_world_instance(const math::mat4& matrix, uint16_t type) -> foliage_world_instance;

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

/// The sphere around a type's mesh in a plant's own space, before the plant's scale.
struct foliage_type_sphere
{
    math::vec3 center{0.0f};
    /// Below 0 for a type a ray query leaves out, as one whose mesh has not loaded.
    float radius = -1.0f;
};

/// What a ray query of plants looks for.
struct foliage_ray_params
{
    /// The world point the ray starts at.
    math::vec3 origin{0.0f};
    /// The ray's world direction, of unit length.
    math::vec3 direction{0.0f, 0.0f, 1.0f};
    /// The world distance along the ray it reaches.
    float max_distance = std::numeric_limits<float>::max();
    /// Each type's sphere, by palette index; a plant of a type past their end is left out.
    std::vector<foliage_type_sphere> spheres;
    /// Below 1, leaves out the plants a density this low thins (foliage_thinning_rank), as the draw does.
    float density = 1.0f;
    /// Plant ids left out, as hidden plants are; null for none.
    const std::unordered_set<uint32_t>* hidden = nullptr;
};

/// A plant whose sphere a ray meets.
struct foliage_ray_candidate
{
    /// The plant, in the space of its store.
    foliage_placement plant;
    /// The plant's world matrix as it is drawn: the component's world matrix times its place, turn and scale.
    math::mat4 matrix{1.0f};
    /// The world distance along the ray at which it enters the plant's sphere; 0 for a ray that starts inside it.
    float distance = 0.0f;
};

/**
 * @brief Calls @p visit with each plant of @p store, in the space whose world matrix is @p world, whose sphere the ray
 * of @p params meets within its reach, the nearest entry first, until @p visit returns false: a pick tests the ray
 * against each in turn and stops once an entry lies past its nearest hit. The cells whose boxes, grown by the farthest
 * a sphere reaches at the store's largest scale, the ray crosses are read in the order it enters them, each only once a
 * plant nearer than its entry is left to visit.
 */
ENGINE_EXPORT void visit_foliage_ray(const foliage_store& store,
                                     const math::mat4& world,
                                     const foliage_ray_params& params,
                                     const std::function<bool(const foliage_ray_candidate&)>& visit);

/// Every plant visit_foliage_ray visits, nearest entry first.
ENGINE_EXPORT auto query_foliage_ray(const foliage_store& store, const math::mat4& world, const foliage_ray_params& params)
    -> std::vector<foliage_ray_candidate>;

} // namespace unravel
