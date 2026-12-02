#include "foliage_scatter.h"

#include <engine/foliage/foliage_type.h>
#include <engine/terrain/terrain_data.h>

#include <concurrency/concurrentqueue.h>
#include <threadpp/thread_pool.h>

#include <algorithm>
#include <cstring>
#include <atomic>
#include <cmath>
#include <unordered_map>
#include <unordered_set>

namespace unravel
{

namespace
{
/// Cells past the reach by this many cell sides are dropped: a camera moving to and fro over a border keeps them.
constexpr float SCATTER_DROP_MARGIN_CELLS = 1.5f;
/// The most points one source puts into one cell: its densest (FOLIAGE_MAX_RULE_DENSITY) over a rule cell, and some.
constexpr double SCATTER_MAX_CELL_POINTS = 131072.0;
/// The steps of the R2 sequence (the inverse powers of the plastic number): its first n points spread evenly over the
/// unit square for every n.
constexpr double SCATTER_R2_X = 0.75487766624669276;
constexpr double SCATTER_R2_Z = 0.56984029099805327;
/// How far a point is nudged, as a share of the spacing of the points before it: the sequence alone lines up in rows.
constexpr double SCATTER_NUDGE = 0.7;
/// The control samples get_foliage_layer_cover reads along each side.
constexpr uint32_t SCATTER_COVER_SAMPLES = 256;
/// The salts of the hashes a cell's sequence offset and a point's nudge, keeping, scale, turn and id come from.
constexpr uint32_t SALT_OFFSET_X = 0x68e31da4u;
constexpr uint32_t SALT_OFFSET_Z = 0xb5297a4du;
constexpr uint32_t SALT_NUDGE_X = 0x3c6ef372u;
constexpr uint32_t SALT_NUDGE_Z = 0xa54ff53au;
constexpr uint32_t SALT_KEEP = 0x1b56c4e9u;
constexpr uint32_t SALT_SCALE = 0x7f4a7c15u;
constexpr uint32_t SALT_YAW = 0x9e3779b9u;
constexpr uint32_t SALT_ID = 0x2545f491u;
constexpr uint32_t SALT_CLUSTER = 0x51ed2701u;
constexpr uint32_t SALT_ID_AGAIN = 0x6a09e667u;
/// How far two placements may differ and still be the same: metres of place, the share of the distance far from the
/// origin (a few float steps), and the share of a value of turn and scale (at least 1).
constexpr float FOLIAGE_PLACEMENT_METRES = 1e-3f;
constexpr float FOLIAGE_PLACEMENT_FAR_SHARE = 1e-6f;
constexpr float FOLIAGE_PLACEMENT_SHARE = 1e-4f;
constexpr uint32_t SALT_CLUSTER_SEED = 0x510e527fu;

/// The value scatter_noise lies below over a share i / 16 of the ground: its distribution bunches toward 0.5, so a
/// threshold read from here makes a cluster cover the share of the ground asked for.
constexpr float SCATTER_NOISE_QUANTILES[17] = {0.0f,    0.1653f, 0.2348f, 0.2894f, 0.3370f, 0.3806f, 0.4217f, 0.4613f, 0.5003f,
                                               0.5391f, 0.5786f, 0.6197f, 0.6632f, 0.7106f, 0.7652f, 0.8346f, 1.0f};

/// The hash of point @p point of the source salted @p source_salt in cell (@p x, @p z), for @p salt.
auto scatter_point_hash(int32_t x, int32_t z, uint32_t source_salt, uint32_t point, uint32_t salt) -> uint32_t
{
    uint32_t hash = foliage_hash32(uint32_t(x) * 0x8da6b343u ^ salt);
    hash = foliage_hash32(hash ^ (uint32_t(z) * 0xd8163841u));
    hash = foliage_hash32(hash ^ source_salt);
    return foliage_hash32(hash ^ point);
}

/// That hash as a number in [0, 1).
auto scatter_point_unit(int32_t x, int32_t z, uint32_t source_salt, uint32_t point, uint32_t salt) -> float
{
    return foliage_hash_unit(scatter_point_hash(x, z, source_salt, point, salt));
}

/// The fractional part of @p value, in [0, 1).
auto scatter_fraction(double value) -> double
{
    return value - std::floor(value);
}

/// Smooth value noise in [0, 1) at @p point, on a lattice @p size metres apart, varied by @p salt.
auto scatter_noise(const math::vec2& point, float size, uint32_t salt) -> float
{
    const math::vec2 grid = point / size;
    const math::vec2 corner = math::floor(grid);
    const math::vec2 f = grid - corner;
    const math::vec2 smooth = f * f * (math::vec2(3.0f) - 2.0f * f);
    const auto at = [&](float dx, float dz)
    {
        return scatter_point_unit(int32_t(corner.x + dx), int32_t(corner.y + dz), salt, 0u, SALT_CLUSTER);
    };
    return math::mix(math::mix(at(0.0f, 0.0f), at(1.0f, 0.0f), smooth.x), math::mix(at(0.0f, 1.0f), at(1.0f, 1.0f), smooth.x), smooth.y);
}

/// The value scatter_noise lies below over the share @p share (0 to 1) of the ground.
auto get_scatter_noise_quantile(float share) -> float
{
    const float at = std::clamp(share, 0.0f, 1.0f) * 16.0f;
    const auto low = std::min(uint32_t(at), 15u);
    return math::mix(SCATTER_NOISE_QUANTILES[low], SCATTER_NOISE_QUANTILES[low + 1], at - float(low));
}

/// Whether @p source grows at @p local by its clusters: inside one, where the noise rises above the share left bare,
/// or outside them all for a source that grows outside its clusters.
auto is_in_scatter_cluster(const foliage_scatter_source& source, const math::vec2& local) -> bool
{
    if(!(source.cluster_size > 0.0f))
    {
        return true;
    }
    const bool inside =
        scatter_noise(local, source.cluster_size, source.cluster_salt) >= get_scatter_noise_quantile(1.0f - source.cluster_cover);
    return inside != source.outside_clusters;
}

/// The salt of the clusters @p size metres across of the rules seeded @p seed: rules with the same seed and cluster
/// size share them, and another size lays clusters of its own rather than a scaled copy.
auto get_scatter_cluster_salt(uint32_t seed, float size) -> uint32_t
{
    uint32_t size_bits = 0;
    std::memcpy(&size_bits, &size, sizeof(size_bits));
    return foliage_hash32(foliage_hash32(seed ^ SALT_CLUSTER_SEED) ^ size_bits);
}

/// The share of the ground @p source's layer covers at @p local.
auto get_scatter_cover(const terrain_data& terrain, const foliage_scatter_source& source, const math::vec2& local) -> float
{
    return source.layer == FOLIAGE_ANY_LAYER ? 1.0f : terrain.sample_layer_weight(local, source.layer);
}

/// The salt of @p rules[@p index]'s points: its type and seed, and how many rules before it have both alike, so a
/// copied rule grows its own plants.
auto get_scatter_salt(const std::vector<foliage_placement_rule>& rules, size_t index) -> uint32_t
{
    const auto& rule = rules[index];
    uint32_t alike = 0;
    for(size_t i = 0; i < index; ++i)
    {
        alike += rules[i].type.uid() == rule.type.uid() && rules[i].seed == rule.seed ? 1u : 0u;
    }
    const auto uid = rule.type.uid().as_array();
    uint64_t key = foliage_mix_key(0x632be5abu, uid.data(), uid.size());
    const uint32_t words[] = {rule.seed, alike};
    key = foliage_mix_key(key, words, sizeof(words));
    return uint32_t(key ^ (key >> 32u));
}

/// Grows the plants of @p source in cell (@p x, @p z) into @p out, at @p density_scale of its density, those whose
/// thinning rank is below @p thinning_limit (get_foliage_scatter_thinning_limit).
void grow_scatter_source(const terrain_data& terrain,
                         const foliage_scatter_source& source,
                         int32_t x,
                         int32_t z,
                         float cell_size,
                         float density_scale,
                         float thinning_limit,
                         std::vector<foliage_placement>& out)
{
    const double wanted = double(source.density) * double(cell_size) * double(cell_size);
    const float scale = std::min(density_scale, 1.0f);
    if(!(wanted > 0.0) || !(scale > 0.0f))
    {
        return;
    }
    const auto count = uint32_t(std::min(std::ceil(wanted), SCATTER_MAX_CELL_POINTS));
    const uint32_t salt = source.salt;
    const double offset_x = scatter_point_unit(x, z, salt, 0u, SALT_OFFSET_X);
    const double offset_z = scatter_point_unit(x, z, salt, 0u, SALT_OFFSET_Z);
    const math::vec2 corner(float(x) * cell_size, float(z) * cell_size);
    for(uint32_t point = 0; point < count; ++point)
    {
        // Every point counts fully but the last, which makes up the fraction; the cover is at most 1, so a point the
        // share alone drops needs no sample of the terrain.
        const float share = float(std::min(1.0, wanted - double(point))) * scale;
        const float keep = scatter_point_unit(x, z, salt, point, SALT_KEEP);
        if(!(keep < share))
        {
            continue;
        }
        // A plant thinning leaves out of every view this far away is not grown; its id needs no terrain.
        const uint32_t id = scatter_point_hash(x, z, salt, point, SALT_ID) | FOLIAGE_GENERATED_ID_BIT;
        if(!(foliage_thinning_rank(id) < thinning_limit))
        {
            continue;
        }
        // The sequence's point, nudged within the spacing of the points before it: the nudge depends on the point's
        // number alone, so a denser rule keeps a sparser one's points where they were.
        const double spacing = SCATTER_NUDGE / std::sqrt(double(point) + 1.0);
        const double u = scatter_fraction(offset_x + double(point + 1) * SCATTER_R2_X +
                                          (double(scatter_point_unit(x, z, salt, point, SALT_NUDGE_X)) - 0.5) * spacing);
        const double v = scatter_fraction(offset_z + double(point + 1) * SCATTER_R2_Z +
                                          (double(scatter_point_unit(x, z, salt, point, SALT_NUDGE_Z)) - 0.5) * spacing);
        const math::vec2 local = corner + math::vec2(float(u), float(v)) * cell_size;
        if(!(keep < share * get_scatter_cover(terrain, source, local)) || !is_in_scatter_cluster(source, local))
        {
            continue;
        }
        const auto height = terrain.sample_height(local);
        if(!height || *height < source.height.min || *height > source.height.max)
        {
            continue;
        }
        const math::vec3 normal = terrain.sample_normal(local);
        if(normal.y < source.min_up || normal.y > source.max_up)
        {
            continue;
        }
        foliage_placement plant;
        plant.scale = math::mix(source.scale_range.x, source.scale_range.y, scatter_point_unit(x, z, salt, point, SALT_SCALE));
        plant.up = math::normalize(math::mix(math::vec3(0.0f, 1.0f, 0.0f), normal, source.align_to_normal));
        const math::vec3 ground(local.x, *height, local.y);
        const auto depth = get_foliage_sink(source.sink,
                                            source.base_radius,
                                            plant.scale,
                                            ground,
                                            plant.up,
                                            normal,
                                            [&](const math::vec2& at)
                                            {
                                                return terrain.sample_height(at);
                                            });
        if(!depth)
        {
            continue;
        }
        plant.position = ground - plant.up * *depth;
        plant.yaw = source.random_yaw ? scatter_point_unit(x, z, salt, point, SALT_YAW) * math::two_pi<float>() : 0.0f;
        plant.type = source.type;
        plant.flags = source.flags;
        plant.id = id;
        out.push_back(plant);
    }
}

/// The distance from @p focus to the nearest point of the square from @p low to @p low + @p size.
auto get_square_distance(const math::vec2& focus, const math::vec2& low, const math::vec2& size) -> float
{
    const math::vec2 nearest = math::clamp(focus, low, low + size);
    return math::length(focus - nearest);
}

/// The cell holding @p value along one axis, kept inside the integers far away.
auto get_scatter_cell(float value) -> int32_t
{
    return int32_t(std::clamp(std::floor(value / foliage_scatter_ring::CELL_SIZE), -1.0e9f, 1.0e9f));
}
} // namespace

auto make_foliage_scatter_palette(const std::vector<foliage_placement_rule>& rules,
                                  foliage_placement_mode mode,
                                  std::vector<asset_handle<foliage_type>> start) -> std::vector<asset_handle<foliage_type>>
{
    for(const auto& rule : rules)
    {
        const bool is_in = std::any_of(start.begin(),
                                       start.end(),
                                       [&](const asset_handle<foliage_type>& entry)
                                       {
                                           return entry.uid() == rule.type.uid();
                                       });
        if(rule.mode == mode && rule.type && !is_in)
        {
            start.push_back(rule.type);
        }
    }
    return start;
}

auto make_foliage_scatter_sources(const std::vector<foliage_placement_rule>& rules,
                                  foliage_placement_mode mode,
                                  const foliage_type_resolver& resolve,
                                  const std::vector<asset_handle<foliage_type>>& palette,
                                  size_t layer_count) -> std::vector<foliage_scatter_source>
{
    std::vector<foliage_scatter_source> sources;
    for(size_t index = 0; index < rules.size(); ++index)
    {
        const auto rule = sanitize_foliage_placement_rule(rules[index]);
        const auto in_palette = std::find_if(palette.begin(),
                                             palette.end(),
                                             [&](const asset_handle<foliage_type>& entry)
                                             {
                                                 return entry.uid() == rule.type.uid();
                                             });
        const bool has_layer = rule.every_layer || rule.layer < layer_count;
        if(rule.mode != mode || !rule.type || in_palette == palette.end() || !has_layer || !(rule.density > 0.0f))
        {
            continue;
        }
        foliage_scatter_source source;
        source.type = uint16_t(in_palette - palette.begin());
        source.flags = mode == foliage_placement_mode::generated ? uint16_t(foliage_flag_generated) : uint16_t(0);
        source.layer = rule.every_layer ? FOLIAGE_ANY_LAYER : rule.layer;
        source.density = rule.density / 100.0f;
        source.min_up = std::cos(math::radians(rule.slope.max));
        source.max_up = rule.slope.min > 0.0f ? std::cos(math::radians(rule.slope.min)) : 1.0f;
        source.height = rule.height;
        source.cluster_size = rule.cluster_size;
        source.cluster_cover = rule.cluster_cover;
        source.outside_clusters = rule.outside_clusters;
        source.cluster_salt = get_scatter_cluster_salt(rule.seed, rule.cluster_size);
        source.salt = get_scatter_salt(rules, index);
        if(const auto* type = resolve ? resolve(rule.type) : nullptr)
        {
            source.scale_range = type->scale_range;
            source.random_yaw = type->random_yaw;
            source.align_to_normal = std::clamp(type->align_to_normal, 0.0f, 1.0f);
            source.sink = type->sink;
            source.base_radius = type->base_radius;
            source.reach = type->max_distance > 0.0f ? type->max_distance : FOLIAGE_DEFAULT_SCATTER_REACH;
        }
        sources.push_back(source);
    }
    return sources;
}

auto make_foliage_ring_sources(const std::vector<foliage_placement_rule>& rules,
                               const foliage_type_resolver& resolve,
                               const std::vector<asset_handle<foliage_type>>& palette,
                               size_t layer_count,
                               float distance_scale) -> std::vector<foliage_scatter_source>
{
    auto sources = make_foliage_scatter_sources(rules, foliage_placement_mode::around_camera, resolve, palette, layer_count);
    const float scale = std::isfinite(distance_scale) ? std::max(distance_scale, 0.0f) : 1.0f;
    for(auto& source : sources)
    {
        source.reach = std::min(source.reach * scale, FOLIAGE_MAX_SCATTER_REACH);
    }
    std::stable_sort(sources.begin(),
                     sources.end(),
                     [](const foliage_scatter_source& a, const foliage_scatter_source& b)
                     {
                         return a.reach > b.reach;
                     });
    return sources;
}

namespace
{
/// get_foliage_layer_cover of each layer of a terrain, sampled once a layer: sources share layers.
class layer_covers
{
public:
    explicit layer_covers(const terrain_data& terrain) : terrain_(terrain)
    {
    }

    auto get(uint32_t layer) -> double
    {
        const auto found = covers_.find(layer);
        return found != covers_.end() ? found->second : covers_.emplace(layer, get_foliage_layer_cover(terrain_, layer)).first->second;
    }

private:
    const terrain_data& terrain_;
    std::unordered_map<uint32_t, double> covers_;
};
} // namespace

auto get_foliage_layer_cover(const terrain_data& terrain, uint32_t layer) -> double
{
    if(layer == FOLIAGE_ANY_LAYER)
    {
        return 1.0;
    }
    const math::vec2 size = terrain.layout.get_size();
    const uint32_t samples = SCATTER_COVER_SAMPLES;
    double cover = 0.0;
    for(uint32_t z = 0; z < samples; ++z)
    {
        for(uint32_t x = 0; x < samples; ++x)
        {
            const math::vec2 at((float(x) + 0.5f) / float(samples) * size.x, (float(z) + 0.5f) / float(samples) * size.y);
            cover += double(terrain.sample_layer_weight(at, layer));
        }
    }
    return cover / double(samples * samples);
}

auto estimate_foliage_scatter_count(const terrain_data& terrain, const std::vector<foliage_scatter_source>& sources) -> double
{
    const math::vec2 size = terrain.layout.get_size();
    layer_covers covers(terrain);
    double count = 0.0;
    for(const auto& source : sources)
    {
        count += double(source.density) * double(size.x) * double(size.y) * covers.get(source.layer);
    }
    return count;
}

auto estimate_foliage_ring_count(const terrain_data& terrain, const std::vector<foliage_scatter_source>& sources) -> double
{
    layer_covers covers(terrain);
    double count = 0.0;
    for(const auto& source : sources)
    {
        const double reach = double(source.reach);
        count += double(source.density) * math::pi<double>() * reach * reach * covers.get(source.layer);
    }
    return count;
}

auto get_foliage_scatter_thinning_limit(const foliage_scatter_source& source, float distance) -> float
{
    // Every plant: past any rank.
    constexpr float every_plant = 2.0f;
    if(!(source.thinning_scale > 0.0f) || !(distance > 0.0f))
    {
        return every_plant;
    }
    const float progress = std::clamp(distance * source.thinning_scale - source.thinning_offset, 0.0f, 1.0f);
    const float share = 1.0f + (source.thinning_keep - 1.0f) * progress;
    // The plants a view still dithers in above the share (get_foliage_thinning_presence).
    return share * (1.0f + FOLIAGE_THINNING_FADE);
}

auto get_foliage_scatter_thinning_start(const std::vector<foliage_scatter_source>& sources) -> float
{
    float start = std::numeric_limits<float>::max();
    for(const auto& source : sources)
    {
        if(source.thinning_scale > 0.0f)
        {
            start = std::min(start, std::max(source.thinning_offset / source.thinning_scale, 0.0f));
        }
    }
    return start;
}

void apply_foliage_scatter_thinning(std::vector<foliage_scatter_source>& sources,
                                    const std::vector<foliage_select_type>& types,
                                    float focal,
                                    float distance_scale)
{
    for(auto& source : sources)
    {
        if(source.type >= types.size())
        {
            continue;
        }
        const auto& type = types[source.type];
        const auto& lods = type.lods;
        const float largest = std::max(source.scale_range.x, source.scale_range.y);
        const bool thins = lods.thinning_screen_size > 0.0f && type.radius > 0.0f && focal > 0.0f && distance_scale > 0.0f && largest > 0.0f;
        source.thinning_scale = 0.0f;
        source.thinning_offset = 0.0f;
        source.thinning_keep = 1.0f;
        if(!thins)
        {
            continue;
        }
        const float span = 1.0f / lods.cull_screen_size - 1.0f / lods.thinning_screen_size;
        source.thinning_scale = 1.0f / (largest * focal * type.radius * distance_scale * span);
        source.thinning_offset = 1.0f / (lods.thinning_screen_size * span);
        source.thinning_keep = lods.thinning_keep;
    }
}

auto generate_foliage_scatter_cell(const terrain_data& terrain,
                                   const std::vector<foliage_scatter_source>& sources,
                                   size_t source_count,
                                   int32_t x,
                                   int32_t z,
                                   float cell_size,
                                   float density_scale,
                                   float distance) -> std::vector<foliage_placement>
{
    std::vector<foliage_placement> plants;
    const size_t count = std::min(source_count, sources.size());
    for(size_t index = 0; index < count; ++index)
    {
        const float limit = get_foliage_scatter_thinning_limit(sources[index], distance);
        grow_scatter_source(terrain, sources[index], x, z, cell_size, density_scale, limit, plants);
    }
    return plants;
}

void resolve_foliage_generated_ids(std::vector<foliage_placement>& plants)
{
    std::unordered_map<uint32_t, uint32_t> uses;
    uses.reserve(plants.size());
    for(const auto& plant : plants)
    {
        ++uses[plant.id];
    }
    // The ids no other plant has are claimed first: the hashed ones take what is left.
    std::unordered_set<uint32_t> ids;
    ids.reserve(plants.size());
    for(const auto& plant : plants)
    {
        if(uses[plant.id] == 1)
        {
            ids.insert(plant.id);
        }
    }
    for(auto& plant : plants)
    {
        if(uses[plant.id] == 1)
        {
            continue;
        }
        const float place[2] = {plant.position.x, plant.position.z};
        plant.id = uint32_t(foliage_mix_key(plant.id, place, sizeof(place))) | FOLIAGE_GENERATED_ID_BIT;
        for(uint32_t attempt = 1; !ids.insert(plant.id).second; ++attempt)
        {
            plant.id = foliage_hash32(plant.id ^ (attempt * SALT_ID_AGAIN)) | FOLIAGE_GENERATED_ID_BIT;
        }
    }
}

auto is_same_foliage_placement(const math::mat4& a, const math::mat4& b) -> bool
{
    for(int column = 0; column < 4; ++column)
    {
        for(int row = 0; row < 4; ++row)
        {
            const float x = a[column][row];
            const float y = b[column][row];
            // The place in metres, the rest turn and scale.
            const float tolerance = column == 3 ? std::max(FOLIAGE_PLACEMENT_METRES, std::abs(x) * FOLIAGE_PLACEMENT_FAR_SHARE)
                                                : FOLIAGE_PLACEMENT_SHARE * std::max(1.0f, std::abs(x));
            if(!(std::abs(x - y) <= tolerance))
            {
                return false;
            }
        }
    }
    return true;
}

auto get_foliage_generated_key(const std::vector<foliage_scatter_source>& sources,
                               const std::vector<asset_handle<foliage_type>>& palette,
                               uint64_t terrain_key) -> uint64_t
{
    const uint64_t start[] = {FOLIAGE_GENERATOR_VERSION, terrain_key, uint64_t(sources.size())};
    uint64_t key = foliage_mix_key(0x9e3779b97f4a7c15ull, start, sizeof(start));
    for(const auto& source : sources)
    {
        // Every field Generate reads, one by one: the struct's padding holds nothing. The type by its uid alone: a
        // palette edit moves the stored plants' type indices with it.
        const auto type = source.type < palette.size() ? palette[source.type].uid() : hpp::uuid{};
        const auto uid = type.as_array();
        key = foliage_mix_key(key, uid.data(), uid.size());
        const uint32_t words[] = {source.flags,
                                  source.layer,
                                  uint32_t(source.random_yaw),
                                  uint32_t(source.outside_clusters),
                                  source.cluster_salt,
                                  source.salt};
        key = foliage_mix_key(key, words, sizeof(words));
        const float values[] = {source.density,
                                source.scale_range.x,
                                source.scale_range.y,
                                source.align_to_normal,
                                source.sink,
                                source.base_radius,
                                source.min_up,
                                source.max_up,
                                source.height.min,
                                source.height.max,
                                source.cluster_size,
                                source.cluster_cover};
        key = foliage_mix_key(key, values, sizeof(values));
    }
    return key != 0 ? key : 1;
}

auto generate_foliage_scatter(const terrain_data& terrain,
                              const std::vector<foliage_scatter_source>& sources,
                              const std::atomic<bool>* cancel) -> std::vector<foliage_placement>
{
    std::vector<foliage_placement> plants;
    const math::vec2 size = terrain.layout.get_size();
    const auto cells_x = int32_t(std::ceil(size.x / FOLIAGE_RULE_CELL_SIZE));
    const auto cells_z = int32_t(std::ceil(size.y / FOLIAGE_RULE_CELL_SIZE));
    for(int32_t z = 0; z < cells_z; ++z)
    {
        if(cancel != nullptr && cancel->load(std::memory_order_relaxed))
        {
            return {};
        }
        for(int32_t x = 0; x < cells_x; ++x)
        {
            auto cell = generate_foliage_scatter_cell(terrain, sources, sources.size(), x, z, FOLIAGE_RULE_CELL_SIZE);
            plants.insert(plants.end(), cell.begin(), cell.end());
        }
    }
    resolve_foliage_generated_ids(plants);
    return plants;
}

/// The ring's hand-over with its jobs: their results, the key they are current for, and how many run.
struct foliage_scatter_ring::shared_jobs
{
    /// A cell a job made, with the terrain it read: the job hands it back so the last reference goes on the main
    /// thread (a terrain owns GPU resources).
    struct made_cell
    {
        cell_coords coords;
        cell_state state;
        bool is_stale = false;
        std::vector<foliage_placement> plants;
        std::shared_ptr<const terrain_data> terrain;
    };

    /// Counts a job as done when it leaves, whatever way it leaves.
    class running_scope
    {
    public:
        explicit running_scope(shared_jobs& jobs) : jobs_(jobs)
        {
        }
        ~running_scope()
        {
            jobs_.running.fetch_sub(1, std::memory_order_release);
        }
        running_scope(const running_scope&) = delete;
        auto operator=(const running_scope&) -> running_scope& = delete;

    private:
        shared_jobs& jobs_;
    };

    moodycamel::ConcurrentQueue<made_cell> finished;
    std::atomic<uint64_t> key{0};
    std::atomic<uint32_t> running{0};
};

foliage_scatter_ring::foliage_scatter_ring()
    : store_(std::make_shared<foliage_store>())
    , jobs_(std::make_shared<shared_jobs>())
{
    store_->set_cell_size(CELL_SIZE);
}

foliage_scatter_ring::~foliage_scatter_ring()
{
    // The results left hold terrains: they go here, on the thread that owns the ring.
    shared_jobs::made_cell cell;
    while(jobs_->finished.try_dequeue(cell))
    {
    }
}

auto foliage_scatter_ring::is_idle() const -> bool
{
    return jobs_->running.load(std::memory_order_acquire) == 0;
}

void foliage_scatter_ring::update(const std::shared_ptr<const terrain_data>& terrain,
                                  const std::shared_ptr<const std::vector<foliage_scatter_source>>& sources,
                                  uint64_t key,
                                  float density_scale,
                                  const math::vec3& eye,
                                  uint32_t& job_budget,
                                  tpp::thread_pool& pool)
{
    eye_ = eye;
    if(key != key_ || terrain != terrain_)
    {
        // Other settings or another bake: the cells drawn stay until their new contents arrive, and the jobs still
        // running for the old ones skip their work.
        key_ = key;
        terrain_ = terrain;
        sources_ = sources;
        density_scale_ = density_scale;
        jobs_->key.store(key, std::memory_order_relaxed);
        thinning_start_ = sources ? get_foliage_scatter_thinning_start(*sources) : std::numeric_limits<float>::max();
        pending_.clear();
        needs_scan_ = true;
    }
    needs_scan_ = take_made_cells() || needs_scan_;
    if(!terrain_ || !sources_ || sources_->empty())
    {
        drop_far_cells(-1.0f);
        return;
    }
    if(!(math::distance(eye, scanned_eye_) < 0.5f * CELL_SIZE))
    {
        scanned_eye_ = eye;
        needs_scan_ = true;
    }
    if(needs_scan_ && job_budget > 0)
    {
        drop_far_cells(sources_->front().reach + (1.0f + SCATTER_DROP_MARGIN_CELLS) * CELL_SIZE);
        needs_scan_ = queue_near_cells(job_budget, pool);
    }
}

void foliage_scatter_ring::reset()
{
    drop_far_cells(-1.0f);
    pending_.clear();
    store_->remove_empty_cells();
    needs_scan_ = true;
}

auto foliage_scatter_ring::get_cell_distance(int32_t x, int32_t z) const -> float
{
    const float across = get_square_distance(math::vec2(eye_.x, eye_.z), math::vec2(float(x), float(z)) * CELL_SIZE, math::vec2(CELL_SIZE));
    // A camera above the terrain's highest ground or below its lowest is that much farther from every cell.
    const auto& layout = terrain_->layout;
    const float up = std::max({eye_.y - layout.height_max, layout.height_min - eye_.y, 0.0f});
    return std::sqrt(across * across + up * up);
}

auto foliage_scatter_ring::get_band(float distance) const -> uint32_t
{
    // Sorted farthest first: the sources reaching the distance are a prefix.
    uint32_t band = 0;
    while(band < sources_->size() && (*sources_)[band].reach + CELL_SIZE >= distance)
    {
        ++band;
    }
    return band;
}

auto foliage_scatter_ring::get_thinning_step(float distance) const -> uint32_t
{
    const float beyond = distance - CELL_SIZE - thinning_start_;
    if(!(beyond > 0.0f))
    {
        return 0;
    }
    return 1u + uint32_t(std::min(beyond / THINNING_STEP, 1.0e6f));
}

auto foliage_scatter_ring::get_thinning_distance(uint32_t step) const -> float
{
    return step == 0 ? 0.0f : thinning_start_ + float(step - 1u) * THINNING_STEP;
}

auto foliage_scatter_ring::take_made_cells() -> bool
{
    bool any = false;
    shared_jobs::made_cell cell;
    while(jobs_->finished.try_dequeue(cell))
    {
        const auto pending = pending_.find(cell.coords);
        const bool is_current = !cell.is_stale && cell.state.key == key_ && pending != pending_.end() &&
                                pending->second.key == cell.state.key && pending->second.band == cell.state.band &&
                                pending->second.step == cell.state.step;
        if(!is_current)
        {
            continue;
        }
        pending_.erase(pending);
        store_->set_cell(cell.coords.first, cell.coords.second, cell.plants);
        made_[cell.coords] = cell.state;
        any = true;
    }
    return any;
}

void foliage_scatter_ring::drop_far_cells(float reach)
{
    const auto is_far = [&](const cell_coords& coords)
    {
        return reach < 0.0f || !terrain_ || get_cell_distance(coords.first, coords.second) > reach;
    };
    for(auto it = made_.begin(); it != made_.end();)
    {
        if(!is_far(it->first))
        {
            ++it;
            continue;
        }
        if(store_->find_cell(it->first.first, it->first.second) >= 0)
        {
            store_->set_cell(it->first.first, it->first.second, {});
        }
        it = made_.erase(it);
    }
    for(auto it = pending_.begin(); it != pending_.end();)
    {
        it = is_far(it->first) ? pending_.erase(it) : std::next(it);
    }
    // The store keeps the cells within reach and as many empty ones at most, so it does not grow with the distance
    // travelled; dropping the empty ones lays its GPU copy out again.
    if(store_->get_cells().size() > 2 * made_.size() + 64)
    {
        store_->remove_empty_cells();
    }
}

auto foliage_scatter_ring::queue_near_cells(uint32_t& job_budget, tpp::thread_pool& pool) -> bool
{
    // The cells on the terrain within reach of the camera.
    const float reach = sources_->front().reach + CELL_SIZE;
    const math::vec2 size = terrain_->layout.get_size();
    const int32_t last_x = std::max(int32_t(std::ceil(size.x / CELL_SIZE)) - 1, 0);
    const int32_t last_z = std::max(int32_t(std::ceil(size.y / CELL_SIZE)) - 1, 0);
    const int32_t low_x = std::max(get_scatter_cell(eye_.x - reach), 0);
    const int32_t high_x = std::min(get_scatter_cell(eye_.x + reach), last_x);
    const int32_t low_z = std::max(get_scatter_cell(eye_.z - reach), 0);
    const int32_t high_z = std::min(get_scatter_cell(eye_.z + reach), last_z);
    // Those that lack plants of the current sources, of a source that reaches them now, or of the plants a nearer
    // thinning step keeps, nearest first. A cell keeps the sources and plants it was made with while the camera moves
    // away (the draw stops at each type's reach and thins its plants), so one is made again only as it comes within
    // reach of another source or a step closer.
    wanted_.clear();
    for(int32_t z = low_z; z <= high_z; ++z)
    {
        for(int32_t x = low_x; x <= high_x; ++x)
        {
            const float distance = get_cell_distance(x, z);
            const uint32_t needed = get_band(distance);
            if(needed == 0)
            {
                continue;
            }
            const uint32_t step = get_thinning_step(distance);
            const cell_coords coords(x, z);
            const auto holds = [&](const std::map<cell_coords, cell_state>& cells)
            {
                const auto found = cells.find(coords);
                return found != cells.end() && found->second.key == key_ && found->second.band >= needed && found->second.step <= step;
            };
            if(!holds(made_) && !holds(pending_))
            {
                wanted_.push_back({distance, coords, needed, step});
            }
        }
    }
    const size_t count = std::min<size_t>({wanted_.size(), size_t(MAX_JOBS_PER_UPDATE), size_t(job_budget)});
    std::partial_sort(wanted_.begin(),
                      wanted_.begin() + std::ptrdiff_t(count),
                      wanted_.end(),
                      [](const wanted_cell& a, const wanted_cell& b)
                      {
                          return a.distance < b.distance;
                      });
    for(size_t i = 0; i < count; ++i)
    {
        const cell_state state{key_, wanted_[i].band, wanted_[i].step};
        const float thinning_distance = get_thinning_distance(state.step);
        pending_[wanted_[i].coords] = state;
        jobs_->running.fetch_add(1, std::memory_order_relaxed);
        pool.schedule(tpp::job_desc{"Foliage Scatter Cell"},
                      [jobs = jobs_, terrain = terrain_, sources = sources_, coords = wanted_[i].coords, state, density = density_scale_, thinning_distance]() mutable
                      {
                          const shared_jobs::running_scope running(*jobs);
                          shared_jobs::made_cell cell;
                          cell.coords = coords;
                          cell.state = state;
                          cell.is_stale = jobs->key.load(std::memory_order_relaxed) != state.key;
                          try
                          {
                              if(!cell.is_stale)
                              {
                                  cell.plants = generate_foliage_scatter_cell(*terrain,
                                                                              *sources,
                                                                              state.band,
                                                                              coords.first,
                                                                              coords.second,
                                                                              CELL_SIZE,
                                                                              density,
                                                                              thinning_distance);
                              }
                          }
                          catch(...)
                          {
                              // Out of memory: the cell stays as it was and is asked for again.
                              cell.plants.clear();
                              cell.is_stale = true;
                          }
                          cell.terrain = std::move(terrain);
                          sources.reset();
                          jobs->finished.enqueue(std::move(cell));
                      });
    }
    job_budget -= uint32_t(count);
    return wanted_.size() > count;
}

auto sanitize_foliage_placement_rule(foliage_placement_rule rule) -> foliage_placement_rule
{
    const auto finite_or = [](float value, float fallback)
    {
        return std::isfinite(value) ? value : fallback;
    };
    const auto ordered = [](frange_t range, float low, float high)
    {
        range.min = std::clamp(range.min, low, high);
        range.max = std::clamp(range.max, low, high);
        if(range.min > range.max)
        {
            std::swap(range.min, range.max);
        }
        return range;
    };
    rule.density = std::clamp(finite_or(rule.density, 0.0f), 0.0f, FOLIAGE_MAX_RULE_DENSITY);
    rule.cluster_size = std::max(finite_or(rule.cluster_size, 0.0f), 0.0f);
    rule.cluster_cover = std::clamp(finite_or(rule.cluster_cover, 0.5f), 0.0f, 1.0f);
    rule.slope = ordered({finite_or(rule.slope.min, 0.0f), finite_or(rule.slope.max, 90.0f)}, 0.0f, 90.0f);
    rule.height = ordered({finite_or(rule.height.min, -FOLIAGE_RULE_HEIGHT_LIMIT), finite_or(rule.height.max, FOLIAGE_RULE_HEIGHT_LIMIT)},
                          -FOLIAGE_RULE_HEIGHT_LIMIT,
                          FOLIAGE_RULE_HEIGHT_LIMIT);
    return rule;
}

} // namespace unravel
