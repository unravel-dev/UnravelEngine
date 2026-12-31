#include "cluster_draw_list.h"

#include <engine/rendering/model_render_records.h>
#include <engine/rendering/skinning_palette_buffer.h>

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
    return stored != nullptr && !stored->clusters->get_chunks(draw.submesh_index).empty();
}

void cluster_draw_list::clear()
{
    draws_.clear();
    chunks_.clear();
    next_draw_ = 0;
    view_chunk_count_ = 0;
    most_coarsening_ = 1.0f;
    cluster_count_ = 0;
    triangle_count_ = 0;
}

void cluster_draw_list::begin(const cluster_view& view, const cluster_room& room)
{
    clear();
    view_ = view;
    room_ = room;
}

void cluster_draw_list::add(const stored_clusters& mesh,
                            uint32_t submesh,
                            const math::mat4& world,
                            uint32_t first_instance,
                            cull_type cull)
{
    const auto placement = cluster_placement::make(world, view_.origin);
    const uint32_t draw = next_draw_++;
    const auto list_chunk = [&](const cluster_chunk& chunk)
    {
        chunks_.push_back({draw, mesh.first_cluster + chunk.first_cluster, chunk.cluster_count});
    };
    if(most_coarsening_ > 1.0f)
    {
        for(const cluster_chunk& chunk : mesh.clusters->get_chunks(submesh))
        {
            if(may_draw_chunk(view_, placement, chunk, most_coarsening_) && !may_draw_chunk(view_, placement, chunk))
            {
                list_chunk(chunk);
            }
        }
        return;
    }
    cluster_instance& instance = draws_.emplace_back();
    skinning_palette_rows::pack_bone(placement.world, instance.world);
    instance.scale = placement.scale;
    instance.first_instance = first_instance;
    instance.culled_winding = get_culled_winding(cull);
    instance.facing = cluster_facing::make(view_, placement.world, cull);
    instance.clip = view_.raster.get_clip_rows(placement.world);
    for(const cluster_chunk& chunk : mesh.clusters->get_chunks(submesh))
    {
        if(may_draw_chunk(view_, placement, chunk))
        {
            list_chunk(chunk);
            cluster_count_ += chunk.cluster_count;
            triangle_count_ += chunk.triangle_count;
        }
    }
}

} // namespace unravel
