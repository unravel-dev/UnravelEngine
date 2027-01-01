#include "cluster_draw_list.h"

#include <engine/rendering/material.h>
#include <engine/rendering/material_graph/graph_material.h>
#include <engine/rendering/model_render_records.h>
#include <engine/rendering/skinning_palette_buffer.h>

#include <algorithm>

namespace unravel
{
namespace
{

/// The flags that all instances of a draw have alike.
auto get_shared_flags(const cluster_draw_traits& traits) -> uint32_t
{
    const float winding = get_culled_winding(traits.cull);
    uint32_t flags = traits.vertex_stride / uint32_t(sizeof(uint32_t)) << cluster_vertex_words_shift;
    flags |= winding > 0.0f ? cluster_flag_culls_counter_clockwise : 0;
    flags |= winding < 0.0f ? cluster_flag_culls_clockwise : 0;
    flags |= traits.may_fill ? cluster_flag_may_fill : 0;
    return flags;
}

/// Adds @p range to @p ranges: to the last of them where its chunks go on, as the levels of detail of a submesh lie one after
/// another and a thread group tests the chunks of a whole one.
void add_range(const cluster_range_draw& range, std::vector<cluster_range_draw>& ranges)
{
    if(!ranges.empty())
    {
        cluster_range_draw& last = ranges.back();
        if(last.instance == range.instance && last.first_chunk + last.chunk_count == range.first_chunk &&
           last.chunk_count + range.chunk_count <= cluster_range_size)
        {
            last.chunk_count += range.chunk_count;
            return;
        }
    }
    ranges.push_back(range);
}

} // namespace

auto can_draw_clusters(const material& mat) -> bool
{
    const auto* graph = mat.safe_cast<graph_material>();
    if(graph == nullptr)
    {
        return true;
    }
    return !graph->uses_world_position_offset() && !graph->uses_terrain_blend() &&
           graph->get_texture_stage_end() <= cluster_vertex_first_stage;
}

auto draws_from_clusters(cluster_store& store, const drawn_model& drawn, const model_draw& draw) -> bool
{
    if(!draw.takes_clusters())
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
    instances_.clear();
    extra_rows_.clear();
    first_with_extras_ = UINT32_MAX;
    draw_count_ = 0;
    lone_ranges_.clear();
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
    chunk_count_ = uint32_t(lone_ranges_.size());
    for(const cluster_range_draw& range : ranges_)
    {
        chunk_count_ += range.chunk_count;
    }
    const auto first_row = uint32_t(instances_.size()) * cluster_instance_rows;
    for(size_t i = first_with_extras_; i < instances_.size(); ++i)
    {
        instances_[i].extra_row += first_row;
    }
}

auto cluster_draw_list::begin_draw(const cluster_draw_traits& traits) -> uint32_t
{
    shared_flags_ = get_shared_flags(traits);
    return draw_count_++;
}

void cluster_draw_list::add(const stored_clusters& mesh, uint32_t submesh, const math::mat4& world, const cluster_instance_extras& extras)
{
    const auto placement = cluster_placement::make(world, view_.origin);
    const auto place = uint32_t(instances_.size());
    cluster_instance& instance = instances_.emplace_back();
    skinning_palette_rows::pack_bone(placement.world, instance.world);
    instance.scale = placement.scale;
    instance.draw = draw_count_ - 1;
    instance.flags = shared_flags_ | extras.model_slot << cluster_model_slot_shift;
    if(extras.prev_world != nullptr || extras.values != nullptr)
    {
        first_with_extras_ = std::min(first_with_extras_, place);
        instance.extra_row = add_extra_rows(extras);
    }
    uint64_t triangles = 0;
    const auto ranges = mesh.clusters->get_ranges(submesh);
    // A lone one holds every level of detail, so each view draws of it, and its bounds are the submesh's, which was seen.
    const bool is_lone = ranges.size() == 1;
    for(const cluster_range& range : ranges)
    {
        const cluster_range_draw drawn{place, mesh.first_chunk + range.first_chunk, range.chunk_count};
        const float least_coarsening = is_lone ? 1.0f : get_least_coarsening(view_, placement, range.extent);
        if(least_coarsening > 1.0f)
        {
            // Most lists need none of these, so whether the view sees them is left to the graphics card.
            if(least_coarsening <= cluster_most_coarsening)
            {
                add_range(drawn, coarser_ranges_);
            }
            continue;
        }
        if(is_lone || view_.sees(placement.place(range.extent.bounds)))
        {
            add_range(drawn, is_lone && range.chunk_count == 1 ? lone_ranges_ : ranges_);
            cluster_count_ += range.cluster_count;
            triangles += range.triangle_count;
        }
    }
    // The ranges of several levels of detail hold the same part of the mesh.
    triangles = std::min<uint64_t>(triangles, mesh.clusters->submeshes[submesh].triangle_count);
    triangle_count_ += triangles;
    fillable_triangle_count_ += (shared_flags_ & cluster_flag_may_fill) != 0 ? triangles : 0;
}

auto cluster_draw_list::add_extra_rows(const cluster_instance_extras& extras) -> uint32_t
{
    if(extras.prev_world != nullptr)
    {
        math::mat4 prev_world = *extras.prev_world;
        glm::set_position_relative(prev_world, view_.origin);
        const size_t first = extra_rows_.size();
        extra_rows_.resize(first + 3);
        skinning_palette_rows::pack_bone(prev_world, &extra_rows_[first]);
    }
    const auto first_value = uint32_t(extra_rows_.size());
    if(extras.values != nullptr)
    {
        extra_rows_.resize(first_value + material::MAX_INSTANCE_CONSTANTS);
        extras.values->write_instance_constants(&extra_rows_[first_value]);
    }
    return first_value;
}

} // namespace unravel
