#include "cluster_draw_list.h"

#include <engine/rendering/model_render_records.h>
#include <engine/rendering/skinning_palette_buffer.h>

#include <algorithm>

namespace unravel
{

auto takes_clusters(const drawn_model& drawn, const model_draw& draw, uint32_t finest_lod) -> bool
{
    // A vertex that a material moves may leave the bounds its cluster is culled by.
    return finest_lod < draw.dense_lods && !draw.is_skinned && !draw.material->moves_vertices && !drawn.has_levels() &&
           !drawn.has_set_level();
}

auto draws_from_clusters(cluster_store& store, const drawn_model& drawn, const model_draw& draw, uint32_t finest_lod) -> bool
{
    if(!takes_clusters(drawn, draw, finest_lod))
    {
        return false;
    }
    const stored_clusters* stored = store.find_or_open(*draw.shape,
                                                       [&]() -> const asset_handle<mesh>&
                                                       {
                                                           return drawn.get_mesh(draw);
                                                       });
    return stored != nullptr && !stored->clusters->get_ranges(draw.submesh_index).empty();
}

void cluster_draw_list::clear()
{
    draws_.clear();
    ranges_.clear();
    coarser_ranges_.clear();
    view_range_count_ = 0;
    chunk_count_ = 0;
    most_coarsening_ = 1.0f;
    cluster_count_ = 0;
    triangle_count_ = 0;
    fillable_triangle_count_ = 0;
}

void cluster_draw_list::begin(const cluster_view& view, const cluster_room& room)
{
    clear();
    view_ = view;
    room_ = room;
}

void cluster_draw_list::end()
{
    view_range_count_ = uint32_t(ranges_.size());
    if(cluster_count_ > room_.clusters || triangle_count_ > room_.triangles)
    {
        most_coarsening_ = cluster_most_coarsening;
        ranges_.insert(ranges_.end(), coarser_ranges_.begin(), coarser_ranges_.end());
    }
    for(const cluster_range_draw& range : ranges_)
    {
        chunk_count_ += range.chunk_count;
    }
}

void cluster_draw_list::add(const stored_clusters& mesh,
                            uint32_t submesh,
                            const math::mat4& world,
                            uint32_t first_instance,
                            cull_type cull,
                            bool may_fill)
{
    const auto placement = cluster_placement::make(world, view_.origin);
    const auto draw = uint32_t(draws_.size());
    cluster_instance& instance = draws_.emplace_back();
    skinning_palette_rows::pack_bone(placement.world, instance.world);
    instance.scale = placement.scale;
    instance.first_instance = first_instance;
    instance.culled_winding = get_culled_winding(cull);
    instance.may_fill = may_fill ? 1u : 0u;
    instance.facing = cluster_facing::make(view_, placement.world, cull);
    instance.clip = view_.raster.get_clip_rows(placement.world);
    uint64_t triangles = 0;
    for(const cluster_range& range : mesh.clusters->get_ranges(submesh))
    {
        const cluster_range_draw drawn{draw, mesh.first_chunk + range.first_chunk, range.chunk_count};
        const float least_coarsening = get_least_coarsening(view_, placement, range.extent);
        if(least_coarsening > cluster_most_coarsening || !view_.sees(placement.place(range.extent.bounds)))
        {
            continue;
        }
        if(least_coarsening <= 1.0f)
        {
            ranges_.push_back(drawn);
            cluster_count_ += range.cluster_count;
            triangles += range.triangle_count;
        }
        else
        {
            coarser_ranges_.push_back(drawn);
        }
    }
    // The ranges of several levels of detail hold the same part of the mesh.
    triangles = std::min<uint64_t>(triangles, mesh.clusters->submeshes[submesh].triangle_count);
    triangle_count_ += triangles;
    fillable_triangle_count_ += may_fill ? triangles : 0;
}

} // namespace unravel
