#include "foliage_store.h"

#define XXH_INLINE_ALL
#include <filesystem/xxhash.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

namespace unravel
{

namespace
{
/// A revision no store had before.
auto make_foliage_revision() -> uint64_t
{
    static std::atomic<uint64_t> last{1};
    return last.fetch_add(1, std::memory_order_relaxed) + 1;
}

constexpr float FOLIAGE_UNORM16_MAX = 65535.0f;
/// The smallest height a cell's box takes, so a cell of plants at one height still divides by something.
constexpr float FOLIAGE_MIN_BOX_HEIGHT = 0.01f;
constexpr float FOLIAGE_SNORM8_MAX = 127.0f;

auto foliage_to_unorm16(float value, float min, float size) -> uint16_t
{
    const float t = size > 0.0f ? (value - min) / size : 0.0f;
    return uint16_t(std::lround(std::clamp(t, 0.0f, 1.0f) * FOLIAGE_UNORM16_MAX));
}

auto foliage_from_unorm16(uint16_t value, float min, float size) -> float
{
    return min + float(value) / FOLIAGE_UNORM16_MAX * size;
}

auto foliage_wrap_yaw(float yaw) -> uint16_t
{
    const float turns = yaw / math::two_pi<float>();
    const float fraction = turns - std::floor(turns);
    return uint16_t(uint32_t(std::lround(fraction * 65536.0f)) & 0xFFFFu);
}

/// The largest scale of the plants @p cell holds; 0 for none.
auto get_cell_max_scale(const foliage_cell& cell) -> float
{
    float largest = 0.0f;
    for(const auto& instance : cell.instances)
    {
        largest = std::max(largest, std::abs(foliage_unpack_half(instance.scale)));
    }
    return largest;
}

/// Whether component-space @p position lies on a grid of cells @p cell_size wide whose origins a float holds exactly:
/// about eight million cells either way of the origin.
auto is_on_cell_grid(const math::vec3& position, float cell_size) -> bool
{
    constexpr float FOLIAGE_MAX_CELL_PLACE = 8388608.0f;
    return std::abs(position.x) / cell_size < FOLIAGE_MAX_CELL_PLACE && std::abs(position.z) / cell_size < FOLIAGE_MAX_CELL_PLACE;
}

/// Whether @p placement is a place a plant can be moved to: its position, up axis, turn and scale finite numbers, its
/// scale above 0.
auto is_movable_placement(const foliage_placement& placement) -> bool
{
    const auto is_finite = [](const math::vec3& value)
    {
        return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
    };
    return is_finite(placement.position) && is_finite(placement.up) && std::isfinite(placement.yaw) && std::isfinite(placement.scale) &&
           placement.scale > 0.0f;
}

/// Encodes @p placement into an instance of a cell whose box starts at @p box_min and spans @p box_size.
auto foliage_encode(const foliage_placement& placement, const math::vec3& box_min, const math::vec3& box_size, uint32_t cell)
    -> foliage_instance
{
    foliage_instance instance;
    for(int axis = 0; axis < 3; ++axis)
    {
        instance.position[axis] = foliage_to_unorm16(placement.position[axis], box_min[axis], box_size[axis]);
    }
    instance.yaw = foliage_wrap_yaw(placement.yaw);
    foliage_pack_up(placement.up, instance.up);
    instance.scale = foliage_pack_half(placement.scale);
    instance.id = placement.id;
    instance.cell = cell;
    instance.type = placement.type;
    instance.flags = placement.flags;
    return instance;
}
} // namespace

auto foliage_hash32(uint32_t value) -> uint32_t
{
    value ^= value >> 16u;
    value *= 0x7feb352du;
    value ^= value >> 15u;
    value *= 0x846ca68bu;
    value ^= value >> 16u;
    return value;
}

auto foliage_pack_half(float value) -> uint16_t
{
    return uint16_t(math::packHalf1x16(value));
}

auto foliage_unpack_half(uint16_t bits) -> float
{
    return math::unpackHalf1x16(bits);
}

void foliage_pack_up(const math::vec3& up, int8_t out[2])
{
    math::vec3 n = up;
    n.y = std::max(n.y, 0.0f);
    const float sum = std::abs(n.x) + std::abs(n.y) + std::abs(n.z);
    if(sum <= 0.0f)
    {
        out[0] = 0;
        out[1] = 0;
        return;
    }
    // The octahedron's upper half on the x/z plane, turned 45 degrees to fill the square.
    const float px = n.x / sum;
    const float pz = n.z / sum;
    const float u = px + pz;
    const float v = px - pz;
    out[0] = int8_t(std::lround(std::clamp(u, -1.0f, 1.0f) * FOLIAGE_SNORM8_MAX));
    out[1] = int8_t(std::lround(std::clamp(v, -1.0f, 1.0f) * FOLIAGE_SNORM8_MAX));
}

auto foliage_unpack_up(const int8_t packed[2]) -> math::vec3
{
    const float u = float(packed[0]) / FOLIAGE_SNORM8_MAX;
    const float v = float(packed[1]) / FOLIAGE_SNORM8_MAX;
    const float px = (u + v) * 0.5f;
    const float pz = (u - v) * 0.5f;
    const float py = 1.0f - std::abs(px) - std::abs(pz);
    return math::normalize(math::vec3(px, std::max(py, 0.0f), pz));
}

auto foliage_rotation(const math::vec3& up, float yaw) -> math::mat3
{
    const float c = std::cos(yaw);
    const float s = std::sin(yaw);
    // A turn about +Y, as glm's rotate builds it: columns are where it takes x, y and z.
    const math::mat3 turn(math::vec3(c, 0.0f, -s), math::vec3(0.0f, 1.0f, 0.0f), math::vec3(s, 0.0f, c));
    // +Y to up along the shortest arc: I + K + K^2 / (1 + cos), K the cross product with Y x up = (up.z, 0, -up.x).
    const float cos_angle = up.y;
    const float k = 1.0f / std::max(1.0f + cos_angle, 1e-6f);
    const float x = up.z;
    const float z = -up.x;
    // K = [[0, -z, 0], [z, 0, -x], [0, x, 0]] for the axis (x, 0, z), column by column below.
    const math::mat3 align(math::vec3(1.0f - z * z * k, z, x * z * k),
                           math::vec3(-z, cos_angle, x),
                           math::vec3(x * z * k, -x, 1.0f - x * x * k));
    return align * turn;
}

void foliage_decompose_rotation(const math::quat& rotation, math::vec3& up, float& yaw)
{
    up = rotation * math::vec3(0.0f, 1.0f, 0.0f);
    if(up.y < 0.0f)
    {
        up.y = 0.0f;
    }
    const float length = math::length(up);
    up = length > 1e-6f ? up / length : math::vec3(0.0f, 1.0f, 0.0f);
    // What is left once +Y is carried back: a turn about +Y, read from where it takes +Z.
    const math::mat3 align = foliage_rotation(up, 0.0f);
    const math::vec3 forward = math::transpose(align) * (rotation * math::vec3(0.0f, 0.0f, 1.0f));
    yaw = std::atan2(forward.x, forward.z);
}

auto foliage_mix_key(uint64_t key, const void* data, size_t size) -> uint64_t
{
    return XXH3_64bits_withSeed(data, size, key);
}

auto foliage_thinning_rank(uint32_t id) -> float
{
    return foliage_hash_unit(foliage_hash32(id));
}

auto foliage_resolve_density(float density) -> float
{
    return std::isfinite(density) ? std::clamp(density, 0.0f, 1.0f) : 1.0f;
}

auto foliage_instance_seed(uint32_t id) -> uint32_t
{
    return foliage_hash32(id ^ 0x9e3779b9u);
}

void foliage_store::set_cell_size(float size)
{
    if(get_instance_count() == 0 && std::isfinite(size) && size > 0.0f)
    {
        cell_size_ = size;
        cells_.clear();
        lookup_.clear();
        cell_hashes_.clear();
        update_max_scale();
        revision_ = make_foliage_revision();
    }
}

auto foliage_store::get_instance_count() const -> size_t
{
    size_t count = 0;
    for(const auto& cell : cells_)
    {
        count += cell.instances.size();
    }
    return count;
}

auto foliage_store::count_kept_instances(float density) const -> size_t
{
    density = foliage_resolve_density(density);
    if(density >= thinned_density_)
    {
        return get_instance_count();
    }
    size_t count = 0;
    for(const auto& cell : cells_)
    {
        for(const auto& instance : cell.instances)
        {
            count += foliage_thinning_rank(instance.id) < density ? 1 : 0;
        }
    }
    return count;
}

void foliage_store::forget_hash(size_t index)
{
    if(index < cell_hashes_.size())
    {
        cell_hashes_[index] = 0;
    }
}

auto foliage_store::get_cell_hash(size_t index) const -> uint64_t
{
    if(index >= cells_.size())
    {
        return 0;
    }
    cell_hashes_.resize(cells_.size(), 0);
    if(cell_hashes_[index] != 0)
    {
        return cell_hashes_[index];
    }
    const auto& cell = cells_[index];
    const int32_t place[2] = {cell.x, cell.z};
    const float box[6] = {cell.box_min.x, cell.box_min.y, cell.box_min.z, cell.box_size.x, cell.box_size.y, cell.box_size.z};
    uint64_t hash = XXH3_64bits_withSeed(place, sizeof(place), cell.instances.size());
    hash = XXH3_64bits_withSeed(box, sizeof(box), hash);
    if(!cell.instances.empty())
    {
        hash = XXH3_64bits_withSeed(cell.instances.data(), cell.instances.size() * sizeof(foliage_instance), hash);
    }
    // 0 means "not computed": a hash that comes out 0 is kept as 1.
    cell_hashes_[index] = hash != 0 ? hash : 1;
    return cell_hashes_[index];
}

auto foliage_store::make_key(int32_t x, int32_t z) -> uint64_t
{
    return (uint64_t(uint32_t(x)) << 32u) | uint64_t(uint32_t(z));
}

auto foliage_store::find_cell(int32_t x, int32_t z) const -> int
{
    const auto found = lookup_.find(make_key(x, z));
    return found != lookup_.end() ? int(found->second) : -1;
}

auto foliage_store::get_cell_coords(const math::vec3& position) const -> std::pair<int32_t, int32_t>
{
    return {int32_t(std::floor(position.x / cell_size_)), int32_t(std::floor(position.z / cell_size_))};
}

auto foliage_store::decode(const foliage_cell& cell, const foliage_instance& instance) const -> foliage_placement
{
    foliage_placement placement;
    for(int axis = 0; axis < 3; ++axis)
    {
        placement.position[axis] = foliage_from_unorm16(instance.position[axis], cell.box_min[axis], cell.box_size[axis]);
    }
    placement.yaw = float(instance.yaw) / 65536.0f * math::two_pi<float>();
    placement.up = foliage_unpack_up(instance.up);
    placement.scale = foliage_unpack_half(instance.scale);
    placement.type = instance.type;
    placement.flags = instance.flags;
    placement.id = instance.id;
    return placement;
}

auto foliage_store::decode_cell(size_t index) const -> std::vector<foliage_placement>
{
    std::vector<foliage_placement> placements;
    if(index >= cells_.size())
    {
        return placements;
    }
    const auto& cell = cells_[index];
    placements.reserve(cell.instances.size());
    for(const auto& instance : cell.instances)
    {
        placements.push_back(decode(cell, instance));
    }
    return placements;
}

auto foliage_store::get_or_add_cell(int32_t x, int32_t z) -> size_t
{
    const int found = find_cell(x, z);
    if(found >= 0)
    {
        return size_t(found);
    }
    foliage_cell cell;
    cell.x = x;
    cell.z = z;
    cell.box_min = math::vec3(float(x) * cell_size_, 0.0f, float(z) * cell_size_);
    cell.box_size = math::vec3(cell_size_, FOLIAGE_MIN_BOX_HEIGHT, cell_size_);
    cells_.push_back(std::move(cell));
    lookup_[make_key(x, z)] = uint32_t(cells_.size() - 1);
    return cells_.size() - 1;
}

auto foliage_store::set_cell(int32_t x, int32_t z, const std::vector<foliage_placement>& placements) -> size_t
{
    const size_t index = get_or_add_cell(x, z);
    auto& cell = cells_[index];
    float low = 0.0f;
    float high = 0.0f;
    if(!placements.empty())
    {
        low = placements.front().position.y;
        high = low;
        for(const auto& placement : placements)
        {
            low = std::min(low, placement.position.y);
            high = std::max(high, placement.position.y);
        }
    }
    cell.box_min = math::vec3(float(x) * cell_size_, low, float(z) * cell_size_);
    cell.box_size = math::vec3(cell_size_, std::max(high - low, FOLIAGE_MIN_BOX_HEIGHT), cell_size_);
    if(placements.empty())
    {
        // An emptied cell gives its memory back: a ring empties cells as the camera leaves them.
        std::vector<foliage_instance>().swap(cell.instances);
    }
    forget_hash(index);
    cell.instances.clear();
    cell.instances.reserve(placements.size());
    for(const auto& placement : placements)
    {
        cell.instances.push_back(foliage_encode(placement, cell.box_min, cell.box_size, uint32_t(index)));
        reserve_id(placement.id + 1u);
    }
    set_cell_max_scale(index, get_cell_max_scale(cells_[index]));
    revision_ = make_foliage_revision();
    return index;
}

namespace
{
/// Whether @p cell's box holds the heights of the placements at @p indices of @p placements.
auto foliage_box_holds(const foliage_cell& cell, const std::vector<foliage_placement>& placements, const std::vector<size_t>& indices)
    -> bool
{
    const float low = cell.box_min.y;
    const float high = cell.box_min.y + cell.box_size.y;
    return std::all_of(indices.begin(),
                       indices.end(),
                       [&](size_t i)
                       {
                           return placements[i].position.y >= low && placements[i].position.y <= high;
                       });
}
} // namespace

auto foliage_store::add(std::vector<foliage_placement>& placements) -> std::vector<size_t>
{
    // Placements by the cell they land in. A cell whose box holds its new plants keeps its plants' bytes and takes the
    // new ones after them; one whose box must grow is encoded anew across the grown box, once.
    std::unordered_map<uint64_t, std::vector<size_t>> by_cell;
    for(size_t i = 0; i < placements.size(); ++i)
    {
        auto& placement = placements[i];
        if(placement.id == 0)
        {
            placement.id = next_id_++;
        }
        const auto [x, z] = get_cell_coords(placement.position);
        by_cell[make_key(x, z)].push_back(i);
    }
    std::vector<size_t> touched;
    touched.reserve(by_cell.size());
    for(const auto& [key, indices] : by_cell)
    {
        const auto x = int32_t(uint32_t(key >> 32u));
        const auto z = int32_t(uint32_t(key & 0xFFFFFFFFu));
        const int existing = find_cell(x, z);
        if(existing >= 0 && !cells_[size_t(existing)].instances.empty() && foliage_box_holds(cells_[size_t(existing)], placements, indices))
        {
            auto& cell = cells_[size_t(existing)];
            forget_hash(size_t(existing));
            for(const size_t i : indices)
            {
                cell.instances.push_back(foliage_encode(placements[i], cell.box_min, cell.box_size, uint32_t(existing)));
                reserve_id(placements[i].id + 1u);
                set_cell_max_scale(size_t(existing), std::max(cell.max_scale, std::abs(foliage_unpack_half(cell.instances.back().scale))));
            }
            revision_ = make_foliage_revision();
            touched.push_back(size_t(existing));
            continue;
        }
        auto merged = existing >= 0 ? decode_cell(size_t(existing)) : std::vector<foliage_placement>{};
        for(const size_t i : indices)
        {
            merged.push_back(placements[i]);
        }
        touched.push_back(set_cell(x, z, merged));
    }
    std::sort(touched.begin(), touched.end());
    return touched;
}

auto foliage_store::remove(const math::vec3& centre,
                           float radius,
                           const std::function<bool(const foliage_placement&)>& remove,
                           std::vector<foliage_placement>* removed) -> std::vector<size_t>
{
    std::vector<size_t> touched;
    for(size_t index = 0; index < cells_.size(); ++index)
    {
        const auto& cell = cells_[index];
        const bool meets = foliage_square_meets_circle(math::vec2(cell.box_min.x, cell.box_min.z),
                                                       math::vec2(cell.box_size.x, cell.box_size.z),
                                                       centre,
                                                       radius);
        if(radius >= 0.0f && !meets)
        {
            continue;
        }
        // The kept plants keep their bytes and the cell its box: a removal moves no plant.
        auto& instances = cells_[index].instances;
        size_t kept = 0;
        for(size_t i = 0; i < instances.size(); ++i)
        {
            const auto placement = decode(cell, instances[i]);
            if(remove(placement))
            {
                if(removed != nullptr)
                {
                    removed->push_back(placement);
                }
                continue;
            }
            instances[kept++] = instances[i];
        }
        if(kept == instances.size())
        {
            continue;
        }
        instances.resize(kept);
        set_cell_max_scale(index, get_cell_max_scale(cells_[index]));
        forget_hash(index);
        revision_ = make_foliage_revision();
        touched.push_back(index);
    }
    return touched;
}

void foliage_store::remove_cell_if_empty(int32_t x, int32_t z)
{
    const int found = find_cell(x, z);
    if(found < 0 || !cells_[size_t(found)].instances.empty())
    {
        return;
    }
    const size_t index = size_t(found);
    const size_t last = cells_.size() - 1;
    const bool held_largest = cells_[index].max_scale == max_scale_;
    lookup_.erase(make_key(x, z));
    if(index != last)
    {
        cells_[index] = std::move(cells_[last]);
        for(auto& instance : cells_[index].instances)
        {
            instance.cell = uint32_t(index);
        }
        lookup_[make_key(cells_[index].x, cells_[index].z)] = uint32_t(index);
        forget_hash(index);
    }
    cells_.pop_back();
    if(cell_hashes_.size() > cells_.size())
    {
        cell_hashes_.resize(cells_.size());
    }
    if(held_largest)
    {
        update_max_scale();
    }
    revision_ = make_foliage_revision();
}

void foliage_store::remove_empty_cells()
{
    const auto end = std::remove_if(cells_.begin(), cells_.end(), [](const auto& cell) { return cell.instances.empty(); });
    if(end == cells_.end())
    {
        return;
    }
    cells_.erase(end, cells_.end());
    rebuild_index();
    revision_ = make_foliage_revision();
}

auto foliage_store::remove_thinned_out(float density) -> size_t
{
    // The density as every reader of the store applies it, which keeps a plant while its rank is below it.
    density = foliage_resolve_density(density);
    if(density >= 1.0f)
    {
        return 0;
    }
    size_t removed = 0;
    for(size_t index = 0; index < cells_.size(); ++index)
    {
        auto& instances = cells_[index].instances;
        const auto end = std::remove_if(instances.begin(),
                                        instances.end(),
                                        [density](const foliage_instance& instance)
                                        {
                                            return foliage_thinning_rank(instance.id) >= density;
                                        });
        if(end == instances.end())
        {
            continue;
        }
        removed += size_t(instances.end() - end);
        instances.erase(end, instances.end());
        cells_[index].max_scale = get_cell_max_scale(cells_[index]);
        forget_hash(index);
    }
    // The thinned store keeps the whole store's largest scale; it is saved, as a load works it out from the plants
    // alone.
    thinned_max_scale_ = std::max(thinned_max_scale_, max_scale_);
    update_max_scale();
    thinned_density_ = std::min(thinned_density_, density);
    if(removed != 0)
    {
        revision_ = make_foliage_revision();
        remove_empty_cells();
    }
    return removed;
}

auto foliage_store::is_erased_generated(uint32_t id) const -> bool
{
    return std::binary_search(erased_generated_.begin(), erased_generated_.end(), id);
}

auto foliage_store::add_erased_generated(const std::vector<foliage_placement>& plants) -> bool
{
    const auto old_end = erased_generated_.size();
    for(const auto& plant : plants)
    {
        if((plant.flags & foliage_flag_generated) != 0)
        {
            erased_generated_.push_back(plant.id);
        }
    }
    if(erased_generated_.size() == old_end)
    {
        return false;
    }
    // The new ids sorted and merged in: a stroke adds a few at a time to a record that can be long.
    const auto middle = erased_generated_.begin() + std::ptrdiff_t(old_end);
    std::sort(middle, erased_generated_.end());
    std::inplace_merge(erased_generated_.begin(), middle, erased_generated_.end());
    erased_generated_.erase(std::unique(erased_generated_.begin(), erased_generated_.end()), erased_generated_.end());
    return erased_generated_.size() != old_end;
}

void foliage_store::set_erased_generated(std::vector<uint32_t> ids)
{
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    erased_generated_ = std::move(ids);
}

auto foliage_store::move(size_t cell, size_t index, const foliage_placement& placement, bool* changed)
    -> hpp::optional<std::pair<size_t, size_t>>
{
    if(changed != nullptr)
    {
        *changed = false;
    }
    const bool is_held = cell < cells_.size() && index < cells_[cell].instances.size();
    if(!is_held || !can_move_to(placement))
    {
        return {};
    }
    const auto before = decode(cells_[cell], cells_[cell].instances[index]);
    const auto [land_x, land_z] = get_cell_coords(placement.position);
    if(const auto range = get_cell_height_range(land_x, land_z, before.id))
    {
        // Within reach of the other plants, or, in its own cell, no farther out than it stands already.
        const float reach = FOLIAGE_MOVE_HEIGHT_CELLS * cell_size_;
        const float y = placement.position.y;
        const bool is_near_others = y >= range->first - reach && y <= range->second + reach;
        const bool is_own_cell = land_x == cells_[cell].x && land_z == cells_[cell].z;
        const bool goes_no_farther = is_own_cell && y >= std::min(range->first, before.position.y) && y <= std::max(range->second, before.position.y);
        if(!is_near_others && !goes_no_farther)
        {
            return {};
        }
    }
    auto after = placement;
    after.id = before.id;
    after.type = before.type;
    after.flags = before.flags;
    after.scale = std::clamp(after.scale, FOLIAGE_MIN_SCALE, FOLIAGE_MAX_SCALE);
    // A move the store cannot tell from where the plant is (a turn below its steps) changes nothing, and records nothing.
    if(is_stored_alike(cell, index, after))
    {
        return std::make_pair(cell, index);
    }
    if(changed != nullptr)
    {
        *changed = true;
    }
    add_erased_generated({before});
    // Out of its cell first: the plants that stay keep their bytes and the cell its box.
    auto& instances = cells_[cell].instances;
    instances.erase(instances.begin() + std::ptrdiff_t(index));
    // A plant scaled down, or the largest moved out of its cell, lowers the largest scale.
    set_cell_max_scale(cell, get_cell_max_scale(cells_[cell]));
    forget_hash(cell);
    revision_ = make_foliage_revision();
    std::vector<foliage_placement> moved = {after};
    for(const size_t landing : add(moved))
    {
        const auto& landed = cells_[landing].instances;
        for(size_t i = landed.size(); i-- > 0;)
        {
            if(landed[i].id == after.id)
            {
                return std::make_pair(landing, i);
            }
        }
    }
    return {};
}

auto foliage_store::replace_generated(const std::vector<foliage_placement>& grown) -> size_t
{
    remove(math::vec3(0.0f),
           -1.0f,
           [this](const foliage_placement& plant)
           {
               return is_replaced_generated(plant.flags, plant.id);
           });
    std::vector<foliage_placement> placements;
    placements.reserve(grown.size());
    for(const auto& plant : grown)
    {
        if(!is_erased_generated(plant.id))
        {
            placements.push_back(plant);
        }
    }
    add(placements);
    return placements.size();
}

auto foliage_store::get_replaced_generated_cells(const std::vector<foliage_placement>& grown) const
    -> std::vector<std::pair<int32_t, int32_t>>
{
    std::vector<std::pair<int32_t, int32_t>> places;
    for(const auto& cell : cells_)
    {
        const bool holds = std::any_of(cell.instances.begin(),
                                       cell.instances.end(),
                                       [&](const foliage_instance& instance)
                                       {
                                           return is_replaced_generated(instance.flags, instance.id);
                                       });
        if(holds)
        {
            places.emplace_back(cell.x, cell.z);
        }
    }
    for(const auto& plant : grown)
    {
        if(!is_erased_generated(plant.id))
        {
            places.push_back(get_cell_coords(plant.position));
        }
    }
    std::sort(places.begin(), places.end());
    places.erase(std::unique(places.begin(), places.end()), places.end());
    return places;
}

void foliage_store::set_cell_max_scale(size_t index, float scale)
{
    auto& cell = cells_[index];
    const bool held = cell.max_scale == max_scale_;
    cell.max_scale = scale;
    if(scale > max_scale_)
    {
        max_scale_ = scale;
        max_scale_cells_ = 1;
    }
    else if(scale == max_scale_ && !held)
    {
        ++max_scale_cells_;
    }
    else if(scale < max_scale_ && held && max_scale_cells_ > 0 && --max_scale_cells_ == 0)
    {
        update_max_scale();
    }
}

void foliage_store::update_max_scale()
{
    float largest = thinned_max_scale_;
    for(const auto& cell : cells_)
    {
        largest = std::max(largest, cell.max_scale);
    }
    max_scale_ = largest;
    max_scale_cells_ = size_t(std::count_if(cells_.begin(),
                                            cells_.end(),
                                            [largest](const foliage_cell& cell)
                                            {
                                                return cell.max_scale == largest;
                                            }));
}

auto foliage_store::is_stored_alike(size_t cell, size_t index, const foliage_placement& placement) const -> bool
{
    const auto& source = cells_[cell];
    const auto [x, z] = get_cell_coords(placement.position);
    const bool fits = x == source.x && z == source.z && placement.position.y >= source.box_min.y &&
                      placement.position.y <= source.box_min.y + source.box_size.y;
    if(!fits)
    {
        return false;
    }
    const auto encoded = foliage_encode(placement, source.box_min, source.box_size, uint32_t(cell));
    return std::memcmp(&encoded, &source.instances[index], sizeof(foliage_instance)) == 0;
}

auto foliage_store::get_cell_height_range(int32_t x, int32_t z, uint32_t except) const -> hpp::optional<std::pair<float, float>>
{
    const int index = find_cell(x, z);
    if(index < 0)
    {
        return {};
    }
    hpp::optional<std::pair<float, float>> range;
    const auto& cell = cells_[size_t(index)];
    for(const auto& instance : cell.instances)
    {
        if(instance.id == except)
        {
            continue;
        }
        const float y = decode(cell, instance).position.y;
        range = range ? std::make_pair(std::min(range->first, y), std::max(range->second, y)) : std::make_pair(y, y);
    }
    return range;
}

auto foliage_store::can_move_to(const foliage_placement& placement) const -> bool
{
    return is_movable_placement(placement) && is_on_cell_grid(placement.position, cell_size_);
}

auto foliage_store::is_replaced_generated(uint16_t flags, uint32_t id) const -> bool
{
    return (flags & foliage_flag_generated) != 0 && !is_erased_generated(id);
}

void foliage_store::set_loaded_thinning(float max_scale, float density)
{
    thinned_max_scale_ = std::isfinite(max_scale) ? std::max(max_scale, 0.0f) : 0.0f;
    thinned_density_ = foliage_resolve_density(density);
    update_max_scale();
}

void foliage_store::reserve_id(uint32_t id)
{
    // id is one past a plant's: a generated plant's is past FOLIAGE_GENERATED_ID_BIT (or wraps to 0).
    if(id <= FOLIAGE_GENERATED_ID_BIT)
    {
        next_id_ = std::max(next_id_, id);
    }
}

void foliage_store::rebuild_index()
{
    lookup_.clear();
    cell_hashes_.clear();
    for(size_t index = 0; index < cells_.size(); ++index)
    {
        auto& cell = cells_[index];
        lookup_[make_key(cell.x, cell.z)] = uint32_t(index);
        for(auto& instance : cell.instances)
        {
            instance.cell = uint32_t(index);
            reserve_id(instance.id + 1u);
        }
        cell.max_scale = get_cell_max_scale(cell);
    }
    update_max_scale();
    revision_ = make_foliage_revision();
}

} // namespace unravel
