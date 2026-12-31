#pragma once
#include <engine/engine_export.h>

#include <engine/rendering/model.h>

#include <math/math.h>

#include <cstdint>
#include <vector>

namespace unravel
{

/// One submesh of a model in one place.
struct model_draw_part
{
    /// Its world box; unpopulated when nothing tells it.
    math::bbox bounds;
    /// Its world matrix. The model's for a skinned submesh, whose palette places it.
    const math::mat4* world{};
    /// Its matrix of the last frame; null when that is not asked for, or the model does not move.
    const math::mat4* prev_world{};
    uint32_t submesh_index{0};
    uint32_t data_group{0};
    bool is_skinned{false};
    /// What places it mirrors it (math::is_mirrored, is_palette_mirrored).
    bool is_mirrored{false};
    /// The node that places it lets it cast a shadow.
    bool casts_shadow{true};
    /// mesh::submesh::dense_lods.
    uint8_t dense_lods{0};
};

/// What places the submeshes of a model.
struct model_draw_pose
{
    /// The model's own matrices, for the submeshes no node places.
    const math::mat4& world;
    const math::mat4* prev_world{};
    const submesh_pose_mat4& submeshes;
    /// Last frame's submesh_pose_mat4::transforms (submesh_pose_mat4::get_previous_transform).
    const std::vector<math::mat4>* prev_transforms{};
    /// The palette of each submesh; empty for a model that is not skinned.
    const std::vector<pose_mat4>& skinning;
    /// The boxes of the pose; null when they are not current (model_component::find_current_proxies).
    const submesh_render_proxies* proxies{};
};

/// Where a node, or the model itself, places a submesh.
struct model_draw_place
{
    const math::mat4* world{};
    const math::mat4* prev_world{};
    /// Its place among those of the submesh: submesh_render_proxies::get_instance_bounds.
    size_t index{0};
    bool is_mirrored{false};
    bool casts_shadow{true};
};

/// Calls @p visit with each model_draw_place the rigid submesh @p submesh_index is drawn at: that of each active node
/// that places it, or the model's own when none does.
template<typename Visitor>
void for_each_draw_place(const model_draw_pose& posed, uint32_t submesh_index, Visitor&& visit)
{
    const auto& pose = posed.submeshes;
    if(!pose.has_transforms(submesh_index))
    {
        visit(model_draw_place{&posed.world, posed.prev_world, 0, pose.is_owner_mirrored, true});
        return;
    }
    const size_t place_count = pose.get_transform_count(submesh_index);
    for(size_t place = 0; place < place_count; ++place)
    {
        const auto* placed = pose.find_active_instance(submesh_index, place);
        if(placed == nullptr)
        {
            continue;
        }
        const auto* prev_world =
            posed.prev_transforms != nullptr ? &pose.get_previous_transform(*posed.prev_transforms, *placed) : nullptr;
        visit(model_draw_place{&pose.transforms[placed->index], prev_world, place, placed->mirrored, placed->casts_shadow});
    }
}

/**
 * @brief Adds to @p parts all a model placed by @p posed draws of level @p mesh_lod of @p shape, seen or not: the rigid
 * submeshes, then the skinned ones, each by data group. The one place that says what a model consists of: every draw of
 * models, batched or not, goes through it.
 */
void collect_draw_parts(const mesh& shape,
                        uint32_t mesh_lod,
                        const model_draw_pose& posed,
                        std::vector<model_draw_part>& parts);

/// Which parts of a model a view draws, and at which level of detail.
class model_part_view
{
public:
    /**
     * @param frustum What the view sees; null draws every part, as where their boxes are not current.
     * @param cam The camera that picks a coarser level for a part that is small in it; null draws every part at the
     *        model's.
     * @param lods The switches of the parts (model::get_part_lod_switches).
     * @param mesh_lod The level of the mesh the model is at.
     * @param is_split The mesh has several submeshes. The only one of a mesh is what the model was culled and given its
     *        level by.
     */
    model_part_view(const math::frustum* frustum, const camera* cam, const lod_switches& lods, uint32_t mesh_lod, bool is_split)
        : frustum_(is_split ? frustum : nullptr)
        , cam_(is_split && mesh_lod + 1u < lods.level_count ? cam : nullptr)
        , lods_(lods)
        , mesh_lod_(mesh_lod)
    {
    }
    /// The parts of level @p mesh_lod of @p shape, the mesh @p drawn draws.
    model_part_view(const math::frustum* frustum, const camera* cam, const model& drawn, const mesh& shape, uint32_t mesh_lod);

    /// Whether the view draws a part with the world box @p bounds; one whose box nothing tells is drawn.
    auto sees(const math::bbox& bounds) const -> bool
    {
        return frustum_ == nullptr || !bounds.is_populated() || frustum_->test_aabb(bounds);
    }

    /// The level of the mesh it draws the part at.
    auto pick_lod(const math::bbox& bounds) const -> uint32_t
    {
        return cam_ == nullptr || !bounds.is_populated() ? mesh_lod_ : pick_own_lod(bounds);
    }

private:
    auto pick_own_lod(const math::bbox& bounds) const -> uint32_t;

    const math::frustum* frustum_{};
    const camera* cam_{};
    lod_switches lods_;
    uint32_t mesh_lod_{0};
};

} // namespace unravel
