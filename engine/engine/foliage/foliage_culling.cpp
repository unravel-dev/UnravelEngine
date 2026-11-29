#include "foliage_culling.h"

#include <concurrency/parallel.h>

#include <algorithm>
#include <cmath>
#include <limits>

namespace unravel
{

namespace
{
/// Fewer visible cells than this are walked on the calling thread: a job each costs more than it saves.
constexpr size_t FOLIAGE_MIN_PARALLEL_CELLS = 4;

/// The largest scale the component's world matrix gives a length.
auto foliage_world_scale(const math::mat4& world) -> float
{
    return std::max({math::length(math::vec3(world[0])), math::length(math::vec3(world[1])), math::length(math::vec3(world[2]))});
}

/// The world box of the component-space box @p low .. @p high.
auto foliage_transform_box(const math::mat4& world, const math::vec3& low, const math::vec3& high) -> math::bbox
{
    const math::vec3 centre = (low + high) * 0.5f;
    const math::vec3 half = (high - low) * 0.5f;
    const math::vec3 world_centre = math::vec3(world * math::vec4(centre, 1.0f));
    math::vec3 world_half{0.0f};
    for(int column = 0; column < 3; ++column)
    {
        world_half += math::abs(math::vec3(world[column])) * half[column];
    }
    math::bbox box;
    box.min = world_centre - world_half;
    box.max = world_centre + world_half;
    return box;
}

auto foliage_distance_to_box(const math::vec3& point, const math::bbox& box) -> float
{
    const math::vec3 nearest = math::clamp(point, box.min, box.max);
    return math::length(point - nearest);
}

/// What the per-plant loop reads of a type, with the world scale folded in.
struct foliage_type_frame
{
    bool is_drawn = false;
    bool casts_shadows = false;
    /// World radius per unit of the plant's scale.
    float radius = 0.0f;
    /// The plant's sphere for the frustum, per unit of its scale: its radius and its centre's offset off the up axis.
    float cull_radius = 0.0f;
    /// The centre's height along the plant's up axis, per unit of its scale (component space).
    float centre_height = 0.0f;
    float max_distance_squared = std::numeric_limits<float>::max();
    float shadow_distance_squared = std::numeric_limits<float>::max();
};

auto foliage_make_type_frames(const foliage_select_input& input, float world_scale) -> std::vector<foliage_type_frame>
{
    std::vector<foliage_type_frame> frames(input.types.size());
    for(size_t t = 0; t < input.types.size(); ++t)
    {
        const auto& type = input.types[t];
        auto& frame = frames[t];
        frame.is_drawn = type.is_drawn && type.radius > 0.0f;
        frame.casts_shadows = type.casts_shadows;
        frame.radius = type.radius * world_scale;
        const float off_axis = std::sqrt(type.center.x * type.center.x + type.center.z * type.center.z);
        frame.cull_radius = (type.radius + off_axis) * world_scale;
        frame.centre_height = type.center.y;
        if(type.max_distance > 0.0f)
        {
            frame.max_distance_squared = math::square(type.max_distance * input.distance_scale);
        }
        if(type.shadow_distance > 0.0f)
        {
            frame.shadow_distance_squared = math::square(type.shadow_distance);
        }
    }
    return frames;
}

/// The world box of cell @p index with its plants' reach, and the farthest from the eye any of them is drawn (for a
/// shadow, within its shadow distance too); a distance below 0 when none of them is.
auto foliage_cell_bounds(const foliage_select_input& input,
                         const std::vector<foliage_type_frame>& frames,
                         size_t index,
                         float focal,
                         bool for_shadows,
                         math::bbox& box) -> float
{
    const auto& cell = input.store->get_cells()[index];
    const auto& info = (*input.cells)[index];
    float reach = 0.0f;
    float farthest = -1.0f;
    for(const auto& [type, scale] : info.max_scales)
    {
        if(type >= frames.size() || !frames[type].is_drawn || (for_shadows && !frames[type].casts_shadows))
        {
            continue;
        }
        const auto& frame = frames[type];
        const auto& lods = input.types[type].lods;
        const auto& source = input.types[type];
        reach = std::max(reach, (source.radius + math::length(source.center)) * scale);
        float distance = lods.cull_screen_size > 0.0f ? focal * frame.radius * scale * input.distance_scale / lods.cull_screen_size
                                                      : std::numeric_limits<float>::max();
        distance = std::min(distance, std::sqrt(frame.max_distance_squared));
        if(for_shadows)
        {
            distance = std::min(distance, std::sqrt(frame.shadow_distance_squared));
        }
        farthest = std::max(farthest, distance);
    }
    box = foliage_transform_box(input.world, cell.box_min - math::vec3(reach), cell.box_min + cell.box_size + math::vec3(reach));
    return farthest;
}

/// The GPU index of each cell's first instance when the input brings none: the cells' instances counted in order.
auto foliage_cell_firsts(const foliage_select_input& input, std::vector<uint32_t>& storage) -> const std::vector<uint32_t>&
{
    if(input.cell_first != nullptr)
    {
        return *input.cell_first;
    }
    storage.clear();
    uint32_t first = 0;
    for(const auto& cell : input.store->get_cells())
    {
        storage.push_back(first);
        first += uint32_t(cell.instances.size());
    }
    return storage;
}

/// A plant decoded for the tests: where its sphere is, how large it looks, and its id.
struct foliage_plant
{
    math::vec3 centre;
    float distance_squared = 0.0f;
    float scale = 1.0f;
    uint16_t type = 0;
};

/// Decodes the plants of cell @p cell_index that pass thinning, the overlay and their type, and calls @p visit with
/// each and its index in the cell.
template<typename Visit>
void foliage_for_each_plant(const foliage_select_input& input,
                            const std::vector<foliage_type_frame>& frames,
                            size_t cell_index,
                            const math::vec3& eye,
                            Visit&& visit)
{
    const auto& store = *input.store;
    const auto& cell = store.get_cells()[cell_index];
    const bool thins = input.density < 1.0f;
    const bool has_hidden = input.hidden != nullptr && !input.hidden->empty();
    const math::mat4& world = input.world;
    const math::vec3 step = cell.box_size / 65535.0f;
    for(size_t i = 0; i < cell.instances.size(); ++i)
    {
        const auto& instance = cell.instances[i];
        if(instance.type >= frames.size() || !frames[instance.type].is_drawn)
        {
            continue;
        }
        if(thins && foliage_thinning_rank(instance.id) >= input.density)
        {
            continue;
        }
        if(has_hidden && input.hidden->count(instance.id) != 0)
        {
            continue;
        }
        const auto& frame = frames[instance.type];
        const math::vec3 local(cell.box_min.x + float(instance.position[0]) * step.x,
                               cell.box_min.y + float(instance.position[1]) * step.y,
                               cell.box_min.z + float(instance.position[2]) * step.z);
        const float scale = foliage_unpack_half(instance.scale);
        // The sphere's centre rises along the plant's up axis; its offset off that axis widens its radius instead.
        const math::vec3 up = (instance.up[0] == 0 && instance.up[1] == 0) ? math::vec3(0.0f, 1.0f, 0.0f) : foliage_unpack_up(instance.up);
        const math::vec3 centre_local = local + up * (frame.centre_height * scale);
        const math::vec3 centre = math::vec3(world * math::vec4(centre_local, 1.0f));
        foliage_plant plant;
        plant.centre = centre;
        plant.distance_squared = math::length2(centre - eye);
        plant.scale = scale;
        plant.type = instance.type;
        visit(plant, i);
    }
}

/// Groups the scratch lists of the visible cells into @p out's records and buckets; @p key_count keys, each made of
/// (face * type count + type) * FOLIAGE_MAX_LODS + level.
void foliage_group(foliage_selection& out, size_t type_count, size_t key_count)
{
    out.key_counts.assign(key_count, 0u);
    size_t total = 0;
    for(size_t v = 0; v < out.visible.size(); ++v)
    {
        for(const auto& record : out.cell_records[v])
        {
            ++out.key_counts[record.key];
        }
        total += out.cell_records[v].size();
    }
    out.records.resize(total);
    out.buckets.clear();
    uint32_t first = 0;
    for(size_t key = 0; key < key_count; ++key)
    {
        const uint32_t count = out.key_counts[key];
        out.key_counts[key] = first;
        if(count == 0)
        {
            continue;
        }
        foliage_bucket bucket;
        bucket.lod = uint8_t(key % FOLIAGE_MAX_LODS);
        const size_t face_type = key / FOLIAGE_MAX_LODS;
        bucket.type = uint16_t(face_type % type_count);
        bucket.face = uint8_t(face_type / type_count);
        bucket.first = first;
        bucket.count = count;
        out.buckets.push_back(bucket);
        first += count;
    }
    for(size_t v = 0; v < out.visible.size(); ++v)
    {
        for(const auto& record : out.cell_records[v])
        {
            out.records[out.key_counts[record.key]++] = make_foliage_gpu_record(record.index, record.param);
        }
    }
}

/// Sizes the per-cell scratch lists for the visible cells and empties them.
void foliage_prepare_scratch(foliage_selection& out)
{
    if(out.cell_records.size() < out.visible.size())
    {
        out.cell_records.resize(out.visible.size());
    }
    for(size_t v = 0; v < out.visible.size(); ++v)
    {
        out.cell_records[v].clear();
    }
}
} // namespace

auto make_foliage_cell_info(const foliage_store& store, size_t cell) -> foliage_cell_info
{
    foliage_cell_info info;
    info.hash = store.get_cell_hash(cell);
    if(cell >= store.get_cells().size())
    {
        return info;
    }
    for(const auto& instance : store.get_cells()[cell].instances)
    {
        const float scale = std::abs(foliage_unpack_half(instance.scale));
        auto found = std::find_if(info.max_scales.begin(), info.max_scales.end(), [&](const auto& entry) { return entry.first == instance.type; });
        if(found == info.max_scales.end())
        {
            info.max_scales.emplace_back(instance.type, scale);
        }
        else
        {
            found->second = std::max(found->second, scale);
        }
    }
    return info;
}

void foliage_selection::clear()
{
    records.clear();
    buckets.clear();
    visible.clear();
    face_masks.clear();
    visible_cells = 0;
    tested_instances = 0;
}

void select_foliage(const foliage_select_input& input, const foliage_select_view& view, foliage_selection& out, bool parallel)
{
    out.clear();
    if(input.store == nullptr || input.cells == nullptr || input.types.empty() || input.density <= 0.0f)
    {
        return;
    }
    const auto& cells = input.store->get_cells();
    if(input.cells->size() != cells.size())
    {
        return;
    }
    const float world_scale = foliage_world_scale(input.world);
    const auto frames = foliage_make_type_frames(input, world_scale);
    std::vector<uint32_t> first_storage;
    const auto& firsts = foliage_cell_firsts(input, first_storage);

    for(size_t c = 0; c < cells.size(); ++c)
    {
        if(cells[c].instances.empty())
        {
            continue;
        }
        math::bbox box;
        const float farthest = foliage_cell_bounds(input, frames, c, view.focal, false, box);
        if(farthest < 0.0f || foliage_distance_to_box(view.eye, box) > farthest)
        {
            continue;
        }
        if(view.frustum != nullptr && !view.frustum->test_aabb(box))
        {
            continue;
        }
        out.visible.push_back(uint32_t(c));
    }
    out.visible_cells = uint32_t(out.visible.size());
    foliage_prepare_scratch(out);

    std::atomic<uint32_t> tested{0};
    const auto run_cell = [&](size_t v)
    {
        const size_t c = out.visible[v];
        auto& records = out.cell_records[v];
        const uint32_t first = c < firsts.size() ? firsts[c] : 0u;
        uint32_t count = 0;
        foliage_for_each_plant(input,
                               frames,
                               c,
                               view.eye,
                               [&](const foliage_plant& plant, size_t i)
                               {
                                   ++count;
                                   const auto& frame = frames[plant.type];
                                   if(plant.distance_squared > frame.max_distance_squared)
                                   {
                                       return;
                                   }
                                   const float size =
                                       get_foliage_screen_size(frame.radius * plant.scale, plant.distance_squared, view.focal) * input.distance_scale;
                                   const auto choice = input.types[plant.type].lods.choose(size);
                                   if(choice.count == 0)
                                   {
                                       return;
                                   }
                                   if(view.frustum != nullptr &&
                                      !view.frustum->test_sphere(math::bsphere(plant.centre, frame.cull_radius * plant.scale)))
                                   {
                                       return;
                                   }
                                   for(uint8_t d = 0; d < choice.count; ++d)
                                   {
                                       const auto& draw = choice.draws[d];
                                       const uint32_t lod = std::min<uint32_t>(draw.lod, FOLIAGE_MAX_LODS - 1);
                                       records.push_back({uint32_t(plant.type) * FOLIAGE_MAX_LODS + lod, first + uint32_t(i), draw.param});
                                   }
                               });
        tested.fetch_add(count, std::memory_order_relaxed);
    };
    poolstl::for_each_par_if(parallel && out.visible.size() >= FOLIAGE_MIN_PARALLEL_CELLS,
                             poolstl::iota_iter<size_t>(0),
                             poolstl::iota_iter<size_t>(out.visible.size()),
                             run_cell);
    out.tested_instances = tested.load();
    foliage_group(out, input.types.size(), input.types.size() * FOLIAGE_MAX_LODS);
}

void select_foliage_shadows(const foliage_select_input& input,
                            const foliage_select_view& view,
                            const foliage_shadow_faces& faces,
                            foliage_selection& out,
                            bool parallel)
{
    out.clear();
    if(input.store == nullptr || input.cells == nullptr || input.types.empty() || input.density <= 0.0f || faces.count == 0 ||
       faces.frustums == nullptr)
    {
        return;
    }
    const auto& cells = input.store->get_cells();
    if(input.cells->size() != cells.size())
    {
        return;
    }
    const float world_scale = foliage_world_scale(input.world);
    const auto frames = foliage_make_type_frames(input, world_scale);
    std::vector<uint32_t> first_storage;
    const auto& firsts = foliage_cell_firsts(input, first_storage);

    for(size_t c = 0; c < cells.size(); ++c)
    {
        if(cells[c].instances.empty())
        {
            continue;
        }
        math::bbox box;
        // A plant too small in the camera's view, or past its shadow distance, casts no shadow.
        const float farthest = foliage_cell_bounds(input, frames, c, view.focal, true, box);
        if(farthest < 0.0f || foliage_distance_to_box(view.eye, box) > farthest)
        {
            continue;
        }
        uint8_t mask = 0;
        for(uint8_t f = 0; f < faces.count; ++f)
        {
            const auto query = faces.frustums[f].classify_aabb(box);
            if(query == math::volume_query::outside)
            {
                continue;
            }
            mask |= uint8_t(1u << f);
            if(faces.nested && query == math::volume_query::inside)
            {
                break;
            }
        }
        if(mask == 0)
        {
            continue;
        }
        out.visible.push_back(uint32_t(c));
        out.face_masks.push_back(mask);
    }
    out.visible_cells = uint32_t(out.visible.size());
    foliage_prepare_scratch(out);

    const size_t type_count = input.types.size();
    std::atomic<uint32_t> tested{0};
    const auto run_cell = [&](size_t v)
    {
        const size_t c = out.visible[v];
        const uint8_t cell_mask = out.face_masks[v];
        auto& records = out.cell_records[v];
        const uint32_t first = c < firsts.size() ? firsts[c] : 0u;
        uint32_t count = 0;
        foliage_for_each_plant(input,
                               frames,
                               c,
                               view.eye,
                               [&](const foliage_plant& plant, size_t i)
                               {
                                   ++count;
                                   const auto& frame = frames[plant.type];
                                   if(!frame.casts_shadows || plant.distance_squared > frame.max_distance_squared ||
                                      plant.distance_squared > frame.shadow_distance_squared)
                                   {
                                       return;
                                   }
                                   const float size =
                                       get_foliage_screen_size(frame.radius * plant.scale, plant.distance_squared, view.focal) * input.distance_scale;
                                   const auto& lods = input.types[plant.type].lods;
                                   int lod = lods.choose_single(size);
                                   if(lod < 0)
                                   {
                                       return;
                                   }
                                   lod = std::min(lod + int(faces.lod_bias), int(lods.lod_count) - 1);
                                   const math::bsphere sphere(plant.centre, frame.cull_radius * plant.scale);
                                   for(uint8_t f = 0; f < faces.count; ++f)
                                   {
                                       if((cell_mask & (1u << f)) == 0u)
                                       {
                                           continue;
                                       }
                                       const auto query = faces.frustums[f].classify_sphere(sphere);
                                       if(query == math::volume_query::outside)
                                       {
                                           continue;
                                       }
                                       const uint32_t key = (uint32_t(f) * uint32_t(type_count) + plant.type) * FOLIAGE_MAX_LODS +
                                                            std::min<uint32_t>(uint32_t(lod), FOLIAGE_MAX_LODS - 1);
                                       records.push_back({key, first + uint32_t(i), 0.0f});
                                       if(faces.nested && query == math::volume_query::inside)
                                       {
                                           break;
                                       }
                                   }
                               });
        tested.fetch_add(count, std::memory_order_relaxed);
    };
    poolstl::for_each_par_if(parallel && out.visible.size() >= FOLIAGE_MIN_PARALLEL_CELLS,
                             poolstl::iota_iter<size_t>(0),
                             poolstl::iota_iter<size_t>(out.visible.size()),
                             run_cell);
    out.tested_instances = tested.load();
    foliage_group(out, type_count, size_t(faces.count) * type_count * FOLIAGE_MAX_LODS);
}

} // namespace unravel
