#include "model_draw_parts.h"

#include <engine/rendering/mesh.h>

#include <algorithm>

namespace unravel
{
namespace
{
/// The world box of @p submesh where @p place puts it: the pose's own, or while that is not current the one its matrix
/// gives now.
auto find_place_bounds(const mesh::submesh& submesh,
                       uint32_t submesh_index,
                       const model_draw_pose& posed,
                       const model_draw_place& place) -> math::bbox
{
    if(posed.proxies != nullptr)
    {
        const auto* bounds = posed.proxies->get_instance_bounds(submesh_index, place.index);
        return bounds != nullptr ? *bounds : math::bbox{};
    }
    return submesh.bbox.is_populated() ? math::bbox::mul(submesh.bbox, *place.world) : math::bbox{};
}

void add_rigid_parts(const mesh::submesh& submesh,
                     uint32_t submesh_index,
                     uint32_t data_group,
                     const model_draw_pose& posed,
                     std::vector<model_draw_part>& parts)
{
    for_each_draw_place(posed,
                        submesh_index,
                        [&](const model_draw_place& place)
                        {
                            parts.push_back({find_place_bounds(submesh, submesh_index, posed, place),
                                             place.world,
                                             place.prev_world,
                                             submesh_index,
                                             data_group,
                                             false,
                                             place.is_mirrored,
                                             place.casts_shadow,
                                             submesh.dense_lods});
                        });
}

void add_skinned_part(uint32_t submesh_index, uint32_t data_group, const model_draw_pose& posed, std::vector<model_draw_part>& parts)
{
    if(submesh_index >= posed.skinning.size() || posed.skinning[submesh_index].transforms.empty())
    {
        return;
    }
    // The node of a skinned submesh does not place it, but hides it and says whether it casts a shadow.
    const auto* node = posed.submeshes.find_active_instance(submesh_index, 0);
    if(node == nullptr && posed.submeshes.has_transforms(submesh_index))
    {
        return;
    }
    const auto* bounds = posed.proxies != nullptr ? posed.proxies->get_skinned_bounds(submesh_index) : nullptr;
    parts.push_back({bounds != nullptr ? *bounds : math::bbox{},
                     &posed.world,
                     nullptr,
                     submesh_index,
                     data_group,
                     true,
                     posed.skinning[submesh_index].is_mirrored,
                     node == nullptr || node->casts_shadow});
}
} // namespace

void collect_draw_parts(const mesh& shape,
                        uint32_t mesh_lod,
                        const model_draw_pose& posed,
                        std::vector<model_draw_part>& parts)
{
    const auto group_count = uint32_t(shape.get_data_groups_count());
    const auto& submeshes = shape.get_submeshes(mesh_lod);
    for(uint32_t group = 0; group < group_count; ++group)
    {
        for(const size_t submesh_index : shape.get_non_skinned_submeshes_indices(group, mesh_lod))
        {
            add_rigid_parts(*submeshes[submesh_index], uint32_t(submesh_index), group, posed, parts);
        }
    }
    if(posed.skinning.empty())
    {
        return;
    }
    for(uint32_t group = 0; group < group_count; ++group)
    {
        for(const size_t submesh_index : shape.get_skinned_submeshes_indices(group, mesh_lod))
        {
            add_skinned_part(uint32_t(submesh_index), group, posed, parts);
        }
    }
}

model_part_view::model_part_view(const math::frustum* frustum,
                                 const camera* cam,
                                 const model& drawn,
                                 const mesh& shape,
                                 uint32_t mesh_lod)
    : model_part_view(frustum, cam, drawn.get_part_lod_switches(shape), mesh_lod, shape.get_submeshes_count(mesh_lod) > 1)
{
}

auto model_part_view::pick_own_lod(const math::bbox& bounds) const -> uint32_t
{
    return std::max(lods_.select(compute_bounds_screen_radius_squared(bounds, *cam_)), mesh_lod_);
}

} // namespace unravel
