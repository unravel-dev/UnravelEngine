#include "foliage_culling.h"

#include <engine/foliage/foliage_interaction.h>
#include <engine/foliage/foliage_query.h>
#include <concurrency/parallel.h>

#include <base/hash.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace unravel
{

namespace
{
/// Fewer visible cells than this are walked on the calling thread: a job each costs more than it saves.
constexpr size_t FOLIAGE_MIN_PARALLEL_CELLS = 4;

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
    /// World half width and half height a body reaches into, per unit of the plant's scale
    /// (foliage_select_type::get_interaction_half_size).
    math::vec2 interaction_half_size{0.0f};
    /// The plant's sphere for the frustum, per unit of its scale: its radius and its centre's offset off the up axis.
    float cull_radius = 0.0f;
    /// Metres the sphere grows by whatever the plant's scale (foliage_select_type::offset_margin).
    float offset_margin = 0.0f;
    /// How far bodies lay the type's plants over (foliage_select_type::interaction).
    float interaction = 0.0f;
    /// The centre's height along the plant's up axis, per unit of its scale (component space).
    float centre_height = 0.0f;
    float max_distance_squared = std::numeric_limits<float>::max();
    float shadow_distance_squared = std::numeric_limits<float>::max();
};

/// What the per-plant loop reads of @p type, in a world whose largest scale is @p world_scale, for an input drawing at
/// @p distance_scale.
auto foliage_make_type_frame(const foliage_select_type& type, float world_scale, float distance_scale) -> foliage_type_frame
{
    foliage_type_frame frame;
    frame.is_drawn = type.is_drawn && type.radius > 0.0f;
    frame.casts_shadows = type.casts_shadows;
    frame.radius = type.radius * world_scale;
    frame.interaction_half_size = type.get_interaction_half_size() * world_scale;
    const float off_axis = std::sqrt(type.center.x * type.center.x + type.center.z * type.center.z);
    frame.cull_radius = (type.get_cull_radius() + off_axis + std::max(type.sway_margin, 0.0f)) * world_scale;
    frame.offset_margin = std::max(type.offset_margin, 0.0f);
    frame.interaction = std::isfinite(type.interaction) ? std::clamp(type.interaction, 0.0f, 1.0f) : 0.0f;
    frame.centre_height = type.center.y;
    if(type.max_distance > 0.0f)
    {
        frame.max_distance_squared = math::square(type.max_distance * distance_scale);
    }
    if(type.shadow_distance > 0.0f)
    {
        frame.shadow_distance_squared = math::square(type.shadow_distance);
    }
    return frame;
}

auto foliage_make_type_frames(const foliage_select_input& input, float world_scale) -> std::vector<foliage_type_frame>
{
    std::vector<foliage_type_frame> frames;
    frames.reserve(input.types.size());
    for(const auto& type : input.types)
    {
        frames.push_back(foliage_make_type_frame(type, world_scale, input.distance_scale));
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
    float offset = 0.0f;
    float farthest = -1.0f;
    for(const auto& entry : info.types)
    {
        const auto type = entry.type;
        const float scale = entry.max_scale;
        if(type >= frames.size() || !frames[type].is_drawn || (for_shadows && !frames[type].casts_shadows))
        {
            continue;
        }
        const auto& frame = frames[type];
        const auto& lods = input.types[type].lods;
        const auto& source = input.types[type];
        // As wide as thinning draws the plants it keeps.
        reach = std::max(reach, source.get_swaying_reach() * scale * lods.get_max_thinning_widening());
        offset = std::max(offset, frame.offset_margin);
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
    // A World Position Offset moves the vertices in metres, in the world.
    box.min -= math::vec3(offset);
    box.max += math::vec3(offset);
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
    /// The height of its up axis in the component's space: 1 upright.
    float upright = 1.0f;
    uint32_t id = 0;
    uint16_t type = 0;
};

/// How its type's thinning treats a plant: the share of the plants kept at its size, and the share of its pixels it
/// keeps (1 and 1 for a type that does not thin).
struct foliage_plant_thinning
{
    float share = 1.0f;
    float presence = 1.0f;
};

/// How the thinning of a type with levels @p lods treats plant @p id, covering @p size of the view's height: its
/// thinning rank over the @p density drawn, against the share kept at its size.
auto get_foliage_plant_thinning(const foliage_lod_table& lods, uint32_t id, float density, float size) -> foliage_plant_thinning
{
    foliage_plant_thinning thinning;
    thinning.share = lods.get_thinning_share(size);
    if(thinning.share < 1.0f)
    {
        thinning.presence = get_foliage_thinning_presence(foliage_thinning_rank(id) / density, thinning.share);
    }
    return thinning;
}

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
        plant.upright = up.y;
        plant.id = instance.id;
        plant.type = instance.type;
        visit(plant, i);
    }
}

/// A cell that passed the cell tests: its index, the faces it reaches (a bit a face; 0 for a camera's view), and the
/// distances from the eye to the nearest point of its box, its plants' reach included, and to its farthest corner.
struct foliage_visible_cell
{
    uint32_t cell = 0;
    uint8_t face_mask = 0;
    float nearest = 0.0f;
    float farthest = 0.0f;
    /// The world box of the cell's plants with their reach.
    math::bbox box;
};

/// For each of @p cells, the stamps of @p interaction that reach its plants, into @p masks; none without an
/// interaction.
void foliage_mask_interaction(const foliage_interaction* interaction,
                              const std::vector<foliage_visible_cell>& cells,
                              std::vector<uint32_t>& masks)
{
    masks.clear();
    if(interaction == nullptr)
    {
        return;
    }
    for(const auto& cell : cells)
    {
        masks.push_back(get_foliage_interaction_mask(*interaction, cell.box));
    }
}

/// The cells of @p input a camera at @p view draws plants of: their box with its plants' reach against the frustum,
/// and its distance against the farthest any of its plants is drawn.
auto foliage_find_view_cells(const foliage_select_input& input, const std::vector<foliage_type_frame>& frames, const foliage_select_view& view)
    -> std::vector<foliage_visible_cell>
{
    std::vector<foliage_visible_cell> visible;
    const auto& cells = input.store->get_cells();
    for(size_t c = 0; c < cells.size(); ++c)
    {
        if(cells[c].instances.empty())
        {
            continue;
        }
        math::bbox box;
        const float farthest = foliage_cell_bounds(input, frames, c, view.focal, false, box);
        const float nearest = foliage_distance_to_box(view.eye, box);
        if(farthest < 0.0f || nearest > farthest)
        {
            continue;
        }
        if(view.frustum != nullptr && !view.frustum->test_aabb(box))
        {
            continue;
        }
        visible.push_back({uint32_t(c), 0, nearest, get_foliage_farthest_from_box(view.eye, box), box});
    }
    return visible;
}

/// The cells of @p input that cast a shadow into @p faces, with the mask of the faces each reaches: a nested light's
/// farther faces leave out a cell wholly inside a nearer one.
auto foliage_find_shadow_cells(const foliage_select_input& input,
                               const std::vector<foliage_type_frame>& frames,
                               const foliage_select_view& view,
                               const foliage_shadow_faces& faces) -> std::vector<foliage_visible_cell>
{
    std::vector<foliage_visible_cell> visible;
    // The faces past the last drawn one decide nothing: a nearer face that holds a cell whole still takes it.
    uint8_t face_end = 0;
    for(uint8_t f = 0; f < faces.count; ++f)
    {
        face_end = (faces.drawn & (1u << f)) != 0 ? uint8_t(f + 1) : face_end;
    }
    // The drawn faces' corners in the component's space, widened by the farthest a plant reaches past its cell: a cell
    // whose square misses them is left before its bounds are made.
    math::bbox drawn;
    for(uint8_t f = 0; f < face_end; ++f)
    {
        if((faces.drawn & (1u << f)) == 0)
        {
            continue;
        }
        auto face = faces.frustums[f];
        face.recompute_points();
        for(const auto& point : face.points)
        {
            drawn.add_point(point);
        }
    }
    float reach = 0.0f;
    float offset = 0.0f;
    for(const auto& type : input.types)
    {
        // As wide as thinning draws the plants it keeps, and as far as an offset moves them in the world.
        reach = std::max(reach, type.get_swaying_reach() * type.lods.get_max_thinning_widening());
        offset = std::max(offset, type.offset_margin);
    }
    reach *= std::max(input.store->get_max_scale(), 1.0f);
    const math::bbox local =
        foliage_transform_box(glm::inverse(input.world), drawn.min - math::vec3(offset), drawn.max + math::vec3(offset));
    const float cell_size = input.store->get_cell_size();
    const auto misses = [&](const foliage_cell& cell)
    {
        const float low_x = float(cell.x) * cell_size - reach;
        const float low_z = float(cell.z) * cell_size - reach;
        const float high_x = float(cell.x + 1) * cell_size + reach;
        const float high_z = float(cell.z + 1) * cell_size + reach;
        return high_x < local.min.x || low_x > local.max.x || high_z < local.min.z || low_z > local.max.z;
    };
    const auto& cells = input.store->get_cells();
    for(size_t c = 0; c < cells.size() && face_end > 0; ++c)
    {
        if(cells[c].instances.empty() || misses(cells[c]))
        {
            continue;
        }
        math::bbox box;
        // A plant too small in the camera's view, or past its shadow distance, casts no shadow.
        const float farthest = foliage_cell_bounds(input, frames, c, view.focal, true, box);
        const float nearest = foliage_distance_to_box(view.eye, box);
        if(farthest < 0.0f || nearest > farthest)
        {
            continue;
        }
        uint8_t mask = 0;
        for(uint8_t f = 0; f < face_end; ++f)
        {
            const auto query = faces.frustums[f].classify_aabb(box);
            if(query == math::volume_query::outside)
            {
                continue;
            }
            mask |= uint8_t(1u << f);
            if(faces.nesting != nullptr && query == math::volume_query::inside &&
               faces.nesting[f].classify_aabb(box) == math::volume_query::inside)
            {
                break;
            }
        }
        mask &= faces.drawn;
        if(mask != 0)
        {
            visible.push_back({uint32_t(c), mask, nearest, get_foliage_farthest_from_box(view.eye, box), box});
        }
    }
    return visible;
}

/// Whether @p input holds what a selection or plan reads: a store, its cell infos and a palette, at a density above 0.
auto is_foliage_input_complete(const foliage_select_input& input) -> bool
{
    return input.store != nullptr && input.cells != nullptr && !input.types.empty() && input.density > 0.0f &&
           input.cells->size() == input.store->get_cells().size();
}

/// Groups the scratch lists of the visible cells into @p out's records and buckets; @p key_count keys
/// (make_foliage_run_key).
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
        const auto parts = split_foliage_run_key(uint32_t(key), uint32_t(type_count));
        foliage_bucket bucket;
        bucket.lod = uint8_t(parts.lod);
        bucket.type = uint16_t(parts.type);
        bucket.face = uint8_t(parts.face);
        bucket.first = first;
        bucket.count = count;
        out.buckets.push_back(bucket);
        first += count;
    }
    for(size_t v = 0; v < out.visible.size(); ++v)
    {
        for(const auto& record : out.cell_records[v])
        {
            out.records[out.key_counts[record.key]++] =
                make_foliage_gpu_record(record.index, record.param, record.bend);
        }
    }
}

/// The packed bend (foliage_gpu_record::bend) of @p plant, of a type @p frame describes, under the stamps of
/// @p interaction whose bits @p stamps holds (its cell's, foliage_mask_interaction): 0 without stamps, for a type bodies
/// do not bend, and outside the stamps' box.
auto get_foliage_plant_bend(const foliage_interaction* interaction,
                            const foliage_type_frame& frame,
                            const foliage_plant& plant,
                            uint32_t stamps) -> float
{
    if(interaction == nullptr || stamps == 0u || !(frame.interaction > 0.0f))
    {
        return 0.0f;
    }
    const math::vec2 half_size =
        get_foliage_interaction_half_size(frame.interaction_half_size * plant.scale, plant.upright);
    const math::vec3 half_box(half_size.x, half_size.y, half_size.x);
    if(!interaction->box.intersect(math::bbox(plant.centre - half_box, plant.centre + half_box)))
    {
        return 0.0f;
    }
    return pack_foliage_interaction_bend(get_foliage_interaction_bend(*interaction, plant.centre, half_size, stamps));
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
        auto found = std::find_if(info.types.begin(),
                                  info.types.end(),
                                  [&](const foliage_cell_type& entry)
                                  {
                                      return entry.type == instance.type;
                                  });
        if(found == info.types.end())
        {
            info.types.push_back({instance.type, scale, scale, 1u});
        }
        else
        {
            found->max_scale = std::max(found->max_scale, scale);
            found->min_scale = std::min(found->min_scale, scale);
            ++found->count;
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
    interaction_masks.clear();
    visible_cells = 0;
    tested_instances = 0;
}

auto view_foliage_plant(const foliage_select_input& input, const foliage_placement& plant, const math::vec3& eye, float focal)
    -> foliage_plant_view
{
    foliage_plant_view view;
    if(plant.type >= input.types.size())
    {
        return view;
    }
    const auto frame = foliage_make_type_frame(input.types[plant.type], get_foliage_world_max_scale(input.world), input.distance_scale);
    if(!frame.is_drawn || !is_foliage_plant_kept(plant.id, input.density, input.hidden))
    {
        return view;
    }
    // Measured from its sphere's centre, which rises along its up axis, as foliage_for_each_plant measures it; then
    // as select_foliage's per-plant loop decides it.
    const math::vec3 centre = math::vec3(input.world * math::vec4(plant.position + plant.up * (frame.centre_height * plant.scale), 1.0f));
    const float distance_squared = math::length2(centre - eye);
    if(distance_squared > frame.max_distance_squared)
    {
        return view;
    }
    const float size = get_foliage_screen_size(frame.radius * plant.scale, distance_squared, focal) * input.distance_scale;
    const auto& lods = input.types[plant.type].lods;
    const auto thinning = get_foliage_plant_thinning(lods, plant.id, input.density, size);
    view.is_drawn = lods.choose(size, thinning.presence).count > 0;
    view.widening = foliage_lod_table::get_thinning_widening(thinning.share);
    return view;
}

auto get_foliage_widened_matrix(const foliage_placement& plant, float widening) -> math::mat4
{
    return get_foliage_placement_matrix(plant) * math::scale(math::mat4(1.0f), math::vec3(widening, 1.0f, widening));
}

auto get_foliage_draw_reach(const foliage_select_input& input, float max_scale, float focal) -> float
{
    const float world_scale = get_foliage_world_max_scale(input.world);
    float reach = 0.0f;
    for(const auto& type : input.types)
    {
        const auto frame = foliage_make_type_frame(type, world_scale, input.distance_scale);
        if(!frame.is_drawn)
        {
            continue;
        }
        // As foliage_cell_bounds measures how far a cell's plants are drawn.
        const float cull_size = type.lods.cull_screen_size;
        float distance = cull_size > 0.0f ? focal * frame.radius * max_scale * input.distance_scale / cull_size : std::numeric_limits<float>::infinity();
        if(type.max_distance > 0.0f)
        {
            distance = std::min(distance, type.max_distance * input.distance_scale);
        }
        reach = std::max(reach, distance);
    }
    return reach;
}

void select_foliage(const foliage_select_input& input, const foliage_select_view& view, foliage_selection& out, bool parallel)
{
    out.clear();
    if(!is_foliage_input_complete(input))
    {
        return;
    }
    const float world_scale = get_foliage_world_max_scale(input.world);
    const auto frames = foliage_make_type_frames(input, world_scale);
    std::vector<uint32_t> first_storage;
    const auto& firsts = foliage_cell_firsts(input, first_storage);

    const auto cells = foliage_find_view_cells(input, frames, view);
    for(const auto& cell : cells)
    {
        out.visible.push_back(cell.cell);
    }
    out.visible_cells = uint32_t(out.visible.size());
    foliage_mask_interaction(input.interaction, cells, out.interaction_masks);
    foliage_prepare_scratch(out);

    std::atomic<uint32_t> tested{0};
    const auto run_cell = [&](size_t v)
    {
        const size_t c = out.visible[v];
        const uint32_t stamps = out.interaction_masks.empty() ? 0u : out.interaction_masks[v];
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
                                   // As view_foliage_plant decides it, the frustum aside.
                                   const auto& frame = frames[plant.type];
                                   if(plant.distance_squared > frame.max_distance_squared)
                                   {
                                       return;
                                   }
                                   const float size =
                                       get_foliage_screen_size(frame.radius * plant.scale, plant.distance_squared, view.focal) * input.distance_scale;
                                   const auto& lods = input.types[plant.type].lods;
                                   const auto thinning = get_foliage_plant_thinning(lods, plant.id, input.density, size);
                                   const auto choice = lods.choose(size, thinning.presence);
                                   if(choice.count == 0)
                                   {
                                       return;
                                   }
                                   // A plant thinning keeps is drawn wider (foliage_instance.sh).
                                   const float radius =
                                       frame.cull_radius * plant.scale * foliage_lod_table::get_thinning_widening(thinning.share) +
                                       frame.offset_margin;
                                   if(view.frustum != nullptr && !view.frustum->test_sphere(math::bsphere(plant.centre, radius)))
                                   {
                                       return;
                                   }
                                   const float bend =
                                       get_foliage_plant_bend(input.interaction, frame, plant, stamps);
                                   for(uint8_t d = 0; d < choice.count; ++d)
                                   {
                                       const auto& draw = choice.draws[d];
                                       const uint32_t lod = std::min<uint32_t>(draw.lod, FOLIAGE_MAX_LODS - 1);
                                       const uint32_t key = make_foliage_run_key(0, plant.type, lod, uint32_t(input.types.size()));
                                       records.push_back({key, first + uint32_t(i), draw.param, bend});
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
    if(!is_foliage_input_complete(input) || faces.count == 0 || faces.frustums == nullptr)
    {
        return;
    }
    const float world_scale = get_foliage_world_max_scale(input.world);
    const auto frames = foliage_make_type_frames(input, world_scale);
    std::vector<uint32_t> first_storage;
    const auto& firsts = foliage_cell_firsts(input, first_storage);

    const auto cells = foliage_find_shadow_cells(input, frames, view, faces);
    for(const auto& cell : cells)
    {
        out.visible.push_back(cell.cell);
        out.face_masks.push_back(cell.face_mask);
    }
    out.visible_cells = uint32_t(out.visible.size());
    foliage_mask_interaction(input.interaction, cells, out.interaction_masks);
    foliage_prepare_scratch(out);

    const size_t type_count = input.types.size();
    std::atomic<uint32_t> tested{0};
    const auto run_cell = [&](size_t v)
    {
        const size_t c = out.visible[v];
        const uint8_t cell_mask = out.face_masks[v];
        const uint32_t stamps = out.interaction_masks.empty() ? 0u : out.interaction_masks[v];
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
                                   // A plant thinning leaves mostly out casts none, as a fading one casts none.
                                   const auto thinning = get_foliage_plant_thinning(lods, plant.id, input.density, size);
                                   if(lod < 0 || thinning.presence < FOLIAGE_SHADOW_MIN_PRESENCE)
                                   {
                                       return;
                                   }
                                   lod = std::min(lod + int(faces.lod_bias), int(lods.lod_count) - 1);
                                   const math::bsphere sphere(plant.centre,
                                                              frame.cull_radius * plant.scale * foliage_lod_table::get_thinning_widening(thinning.share) +
                                                                  frame.offset_margin);
                                   const float bend =
                                       get_foliage_plant_bend(input.interaction, frame, plant, stamps);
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
                                       const uint32_t key = make_foliage_run_key(f,
                                                                                 plant.type,
                                                                                 std::min<uint32_t>(uint32_t(lod), FOLIAGE_MAX_LODS - 1),
                                                                                 uint32_t(type_count));
                                       records.push_back({key, first + uint32_t(i), 0.0f, bend});
                                       if(faces.nesting != nullptr && query == math::volume_query::inside &&
                                          faces.nesting[f].classify_sphere(sphere) == math::volume_query::inside)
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

namespace
{
/// The cull's row of type @p type: @p frame's world lengths and the type's level table.
auto make_foliage_cull_type_row(const foliage_type_frame& frame, const foliage_lod_table& lods) -> foliage_cull_type_row
{
    foliage_cull_type_row row;
    row.radius = frame.radius;
    row.cull_radius = frame.cull_radius;
    row.offset_margin = frame.offset_margin;
    row.interaction = frame.interaction;
    row.interaction_half_width = frame.interaction_half_size.x;
    row.interaction_half_height = frame.interaction_half_size.y;
    row.centre_height = frame.centre_height;
    row.max_distance_squared = frame.max_distance_squared;
    row.shadow_distance_squared = frame.shadow_distance_squared;
    row.cull_screen_size = lods.cull_screen_size;
    row.fade_width = lods.fade_width;
    const uint32_t levels = std::min<uint32_t>(lods.lod_count, FOLIAGE_MAX_LODS);
    const uint32_t flags =
        (frame.is_drawn ? FOLIAGE_CULL_TYPE_DRAWN : 0u) | (frame.casts_shadows ? FOLIAGE_CULL_TYPE_CASTS_SHADOWS : 0u);
    row.flags_and_levels = flags | (levels << 8u);
    for(uint32_t lod = 0; lod < levels && lod < lods.screen_sizes.size(); ++lod)
    {
        row.screen_sizes[lod] = lods.screen_sizes[lod];
    }
    row.thinning_screen_size = lods.thinning_screen_size;
    row.thinning_keep = lods.thinning_keep;
    return row;
}

/// The levels the plants of a type in a cell can pick by their size (foliage_lod_table::find_base_lod): the finest at
/// their largest size, the coarsest at their smallest. A transition reaches one level past either.
struct foliage_base_range
{
    uint32_t finest = 0;
    uint32_t coarsest = 0;
};

/// The base levels @p entry's plants pick in cell @p cell: the largest scale at the nearest distance, the smallest at the
/// farthest.
auto foliage_find_base_range(const foliage_select_input& input,
                             const foliage_type_frame& frame,
                             const foliage_cell_type& entry,
                             const foliage_visible_cell& cell,
                             float focal) -> foliage_base_range
{
    const auto& lods = input.types[entry.type].lods;
    const float largest = get_foliage_screen_size(frame.radius * entry.max_scale, cell.nearest * cell.nearest, focal) * input.distance_scale;
    const float smallest = get_foliage_screen_size(frame.radius * entry.min_scale, cell.farthest * cell.farthest, focal) * input.distance_scale;
    return {uint32_t(std::max(lods.find_base_lod(largest), 0)), uint32_t(std::max(lods.find_base_lod(smallest), 0))};
}

/**
 * @brief What both plans do: the type table, the chunks of every visible cell, then for each type standing in a
 * visible cell @p add_room(cell, entry, frame, base levels) adds the room its plants take to @p capacities, and the
 * runs are laid out back to back from them.
 */
template<typename AddRoom>
void foliage_plan_cells(const foliage_select_input& input,
                        const std::vector<foliage_type_frame>& frames,
                        const std::vector<foliage_visible_cell>& visible,
                        float focal,
                        std::vector<uint32_t>& capacities,
                        foliage_gpu_cull_plan& out,
                        AddRoom&& add_room)
{
    out.visible_cells = uint32_t(visible.size());
    out.types.clear();
    for(size_t t = 0; t < frames.size(); ++t)
    {
        out.types.push_back(make_foliage_cull_type_row(frames[t], input.types[t].lods));
    }
    std::vector<uint32_t> first_storage;
    const auto& firsts = foliage_cell_firsts(input, first_storage);
    const auto& cells = input.store->get_cells();
    for(const auto& cell : visible)
    {
        const uint32_t first = cell.cell < firsts.size() ? firsts[cell.cell] : 0u;
        const auto plants = uint32_t(cells[cell.cell].instances.size());
        for(uint32_t offset = 0; offset < plants; offset += FOLIAGE_CULL_GROUP)
        {
            out.chunks.push_back({first + offset, std::min(FOLIAGE_CULL_GROUP, plants - offset), cell.face_mask, 0u});
        }
        out.tested_instances += plants;
        for(const auto& entry : (*input.cells)[cell.cell].types)
        {
            if(entry.type >= frames.size() || !frames[entry.type].is_drawn)
            {
                continue;
            }
            add_room(cell, entry, frames[entry.type], foliage_find_base_range(input, frames[entry.type], entry, cell, focal));
        }
    }
    out.runs.assign(capacities.size(), foliage_cull_run{});
    uint32_t first = 0;
    for(size_t key = 0; key < capacities.size(); ++key)
    {
        out.runs[key] = {first, capacities[key]};
        first += capacities[key];
    }
    out.record_count = first;
}

/// The levels type @p type draws, held to FOLIAGE_MAX_LODS: as its row says (make_foliage_cull_type_row).
auto get_foliage_cull_levels(const foliage_select_input& input, uint16_t type) -> uint32_t
{
    return std::min<uint32_t>(input.types[type].lods.lod_count, FOLIAGE_MAX_LODS);
}
} // namespace

void foliage_gpu_cull_plan::clear()
{
    chunks.clear();
    types.clear();
    runs.clear();
    record_count = 0;
    face_count = 1;
    visible_cells = 0;
    tested_instances = 0;
}

auto can_cull_foliage_on_gpu(const foliage_select_input& input) -> bool
{
    return input.hidden == nullptr || input.hidden->empty();
}

void plan_foliage_gpu_cull(const foliage_select_input& input, const foliage_select_view& view, foliage_gpu_cull_plan& out)
{
    out.clear();
    if(!is_foliage_input_complete(input))
    {
        return;
    }
    const auto frames = foliage_make_type_frames(input, get_foliage_world_max_scale(input.world));
    const auto type_count = uint32_t(input.types.size());
    std::vector<uint32_t> capacities(size_t(type_count) * FOLIAGE_MAX_LODS, 0u);
    foliage_plan_cells(input,
                       frames,
                       foliage_find_view_cells(input, frames, view),
                       view.focal,
                       capacities,
                       out,
                       [&](const foliage_visible_cell& /*cell*/,
                           const foliage_cell_type& entry,
                           const foliage_type_frame& /*frame*/,
                           const foliage_base_range& bases)
                       {
                           const uint32_t levels = get_foliage_cull_levels(input, entry.type);
                           // A transition draws the level before the one a size picks, or the one after it.
                           const uint32_t finest = bases.finest > 0 ? bases.finest - 1 : 0;
                           const uint32_t coarsest = std::min(bases.coarsest + 1, levels > 0 ? levels - 1 : 0u);
                           for(uint32_t lod = finest; lod <= coarsest && lod < levels; ++lod)
                           {
                               capacities[make_foliage_run_key(0, entry.type, lod, type_count)] += entry.count;
                           }
                       });
}

auto plan_foliage_reaching_box(const foliage_store& store,
                               const std::vector<foliage_cell_info>& infos,
                               const std::vector<uint32_t>* cell_first,
                               const math::mat4& world,
                               const math::bbox& box,
                               const std::vector<float>& reaches,
                               std::vector<foliage_cull_chunk>& out) -> foliage_reaching_cells
{
    out.clear();
    foliage_reaching_cells planned;
    const auto& cells = store.get_cells();
    if(infos.size() != cells.size())
    {
        return planned;
    }
    std::size_t hash = 0;
    foliage_select_input input;
    input.store = &store;
    input.cell_first = cell_first;
    std::vector<uint32_t> first_storage;
    const auto& firsts = foliage_cell_firsts(input, first_storage);
    for(size_t c = 0; c < cells.size(); ++c)
    {
        // The farthest a canopy standing in the cell reaches from where its plant stands.
        float reach = 0.0f;
        for(const auto& entry : infos[c].types)
        {
            if(entry.type < reaches.size())
            {
                reach = std::max(reach, reaches[entry.type] * entry.max_scale);
            }
        }
        const auto& cell = cells[c];
        if(!(reach > 0.0f) || cell.instances.empty())
        {
            continue;
        }
        const auto cell_box = foliage_transform_box(world, cell.box_min - math::vec3(reach), cell.box_min + cell.box_size + math::vec3(reach));
        const bool overlaps = math::all(math::lessThanEqual(cell_box.min, box.max)) && math::all(math::lessThanEqual(box.min, cell_box.max));
        if(!overlaps)
        {
            continue;
        }
        planned.filled.add_point(cell_box.min);
        planned.filled.add_point(cell_box.max);
        const uint32_t first = c < firsts.size() ? firsts[c] : 0u;
        utils::hash_combine(hash, infos[c].hash);
        utils::hash_combine(hash, first);
        const auto plants = uint32_t(cell.instances.size());
        for(uint32_t offset = 0; offset < plants; offset += FOLIAGE_CULL_GROUP)
        {
            out.push_back({first + offset, std::min(FOLIAGE_CULL_GROUP, plants - offset), 0u, 0u});
        }
    }
    planned.hash = out.empty() ? 0u : (hash != 0 ? uint64_t(hash) : 1u);
    return planned;
}

void plan_foliage_gpu_shadow_cull(const foliage_select_input& input,
                                  const foliage_select_view& view,
                                  const foliage_shadow_faces& faces,
                                  foliage_gpu_cull_plan& out)
{
    out.clear();
    if(!is_foliage_input_complete(input) || faces.count == 0 || faces.count > FOLIAGE_CULL_MAX_FACES || faces.frustums == nullptr)
    {
        return;
    }
    out.face_count = faces.count;
    const auto frames = foliage_make_type_frames(input, get_foliage_world_max_scale(input.world));
    const auto type_count = uint32_t(input.types.size());
    std::vector<uint32_t> capacities(size_t(faces.count) * type_count * FOLIAGE_MAX_LODS, 0u);
    foliage_plan_cells(input,
                       frames,
                       foliage_find_shadow_cells(input, frames, view, faces),
                       view.focal,
                       capacities,
                       out,
                       [&](const foliage_visible_cell& cell,
                           const foliage_cell_type& entry,
                           const foliage_type_frame& frame,
                           const foliage_base_range& bases)
                       {
                           const uint32_t levels = get_foliage_cull_levels(input, entry.type);
                           if(!frame.casts_shadows || levels == 0)
                           {
                               return;
                           }
                           // One level a plant: the camera's plus the bias, held at the coarsest.
                           const uint32_t finest = std::min(bases.finest + faces.lod_bias, levels - 1u);
                           const uint32_t coarsest = std::min(bases.coarsest + faces.lod_bias, levels - 1u);
                           for(uint32_t f = 0; f < faces.count; ++f)
                           {
                               if((cell.face_mask & (1u << f)) == 0u)
                               {
                                   continue;
                               }
                               for(uint32_t lod = finest; lod <= coarsest; ++lod)
                               {
                                   capacities[make_foliage_run_key(f, entry.type, lod, type_count)] += entry.count;
                               }
                           }
                       });
}

} // namespace unravel
