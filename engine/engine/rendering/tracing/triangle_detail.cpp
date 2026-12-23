#include "triangle_detail.h"

#include <math/matrix_scale.hpp>

#include <algorithm>
#include <cstddef>
#include <numeric>
#include <queue>
#include <utility>

namespace unravel
{
namespace
{

/// The nearest a view counts as, in metres: from inside a submesh's bounds its errors would show infinitely large.
constexpr float nearest_view_distance = 0.1f;
/// The share the largest error of what changes falls to when another choice shows better (shows_better).
constexpr float better_error_share = 0.75f;

/// How large the submesh of @p demand shows.
auto get_shown_size(const detail_demand& demand) -> float
{
    return demand.shown_unit * math::length(demand.submesh->bounds.get_extents());
}

/// The full detail of every submesh that rays meet.
auto take_full_detail(hpp::span<const detail_demand> demands) -> std::vector<uint32_t>
{
    std::vector<uint32_t> lods;
    lods.reserve(demands.size());
    for(const detail_demand& demand : demands)
    {
        lods.push_back(demand.submesh->lods.empty() ? triangle_lod_left_out : 0u);
    }
    return lods;
}

auto get_full_bytes(hpp::span<const detail_demand> demands) -> triangle_bytes
{
    triangle_bytes full;
    for(const detail_demand& demand : demands)
    {
        full += get_resident_bytes(*demand.submesh, 0);
    }
    return full;
}

/// What a choice has taken of its room so far.
struct detail_usage
{
    const triangle_bytes& room;
    triangle_bytes used;

    /// Takes @p more in place of @p less when that fits.
    auto try_swap(const triangle_bytes& less, const triangle_bytes& more) -> bool
    {
        triangle_bytes sum = used;
        sum -= less;
        sum += more;
        const bool fits = room.holds(sum);
        used = fits ? sum : used;
        return fits;
    }
};

/// Every demand at its coarsest LOD, the ones that show largest first; one that finds no room is left out.
auto take_coarsest_lods(hpp::span<const detail_demand> demands, detail_usage& usage) -> std::vector<uint32_t>
{
    std::vector<size_t> largest_first(demands.size());
    std::iota(largest_first.begin(), largest_first.end(), size_t(0));
    std::stable_sort(largest_first.begin(),
                     largest_first.end(),
                     [&](size_t a, size_t b)
                     {
                         return get_shown_size(demands[a]) > get_shown_size(demands[b]);
                     });
    std::vector<uint32_t> lods(demands.size(), triangle_lod_left_out);
    for(const size_t index : largest_first)
    {
        const auto& sizes = demands[index].submesh->lods;
        if(!sizes.empty() && usage.try_swap({}, sizes.back().extent.get_bytes()))
        {
            lods[index] = uint32_t(sizes.size() - 1);
        }
    }
    return lods;
}

} // namespace

auto get_shown_unit(const math::bbox& bounds, const math::mat4& world, const math::vec3& view_position) -> float
{
    const float distance = math::length(math::bbox::mul(bounds, world).closest_point(view_position) - view_position);
    return math::get_largest_stretch(world) / std::max(distance, nearest_view_distance);
}

auto get_resident_lods(const traced_submesh& submesh, uint32_t lod) -> resident_lods
{
    const auto lod_count = uint32_t(submesh.lods.size());
    if(lod >= lod_count)
    {
        return {};
    }
    return {lod_count - 1, lod + 1 < lod_count ? lod : triangle_lod_left_out};
}

auto get_resident_bytes(const traced_submesh& submesh, uint32_t lod) -> triangle_bytes
{
    const resident_lods held = get_resident_lods(submesh, lod);
    triangle_bytes bytes;
    for(const uint32_t level : {held.coarsest, held.finer})
    {
        bytes += level != triangle_lod_left_out ? submesh.lods[level].extent.get_bytes() : triangle_bytes{};
    }
    return bytes;
}

auto get_shown_error(const detail_demand& demand, uint32_t lod) -> float
{
    if(demand.submesh->lods.empty())
    {
        return 0.0f;
    }
    return lod == triangle_lod_left_out ? std::numeric_limits<float>::infinity() : demand.submesh->lods[lod].error * demand.shown_unit;
}

auto shows_better(hpp::span<const detail_demand> demands, hpp::span<const uint32_t> last, hpp::span<const uint32_t> next) -> bool
{
    float last_error = 0.0f;
    float next_error = 0.0f;
    for(size_t index = 0; index < demands.size(); ++index)
    {
        if(last[index] != next[index])
        {
            last_error = std::max(last_error, get_shown_error(demands[index], last[index]));
            next_error = std::max(next_error, get_shown_error(demands[index], next[index]));
        }
    }
    return last_error > 0.0f && next_error <= last_error * better_error_share;
}

auto choose_triangle_detail(hpp::span<const detail_demand> demands, const triangle_bytes& room, float wanted_error)
    -> std::vector<uint32_t>
{
    if(wanted_error <= 0.0f && room.holds(get_full_bytes(demands)))
    {
        return take_full_detail(demands);
    }
    detail_usage usage{room, {}};
    std::vector<uint32_t> lods = take_coarsest_lods(demands, usage);

    // By shown error, then by shown size, then the one that came first.
    using candidate = std::pair<float, size_t>;
    const auto comes_later = [&](const candidate& a, const candidate& b)
    {
        if(a.first != b.first)
        {
            return a.first < b.first;
        }
        const float size_a = get_shown_size(demands[a.second]);
        const float size_b = get_shown_size(demands[b.second]);
        return size_a != size_b ? size_a < size_b : a.second > b.second;
    };
    std::priority_queue<candidate, std::vector<candidate>, decltype(comes_later)> candidates(comes_later);
    const auto add_candidate = [&](size_t index)
    {
        const float error = get_shown_error(demands[index], lods[index]);
        if(lods[index] > 0 && (error > wanted_error || wanted_error <= 0.0f))
        {
            candidates.push({error, index});
        }
    };
    for(size_t index = 0; index < demands.size(); ++index)
    {
        if(lods[index] != triangle_lod_left_out)
        {
            add_candidate(index);
        }
    }
    while(!candidates.empty())
    {
        const size_t index = candidates.top().second;
        candidates.pop();
        const traced_submesh& submesh = *demands[index].submesh;
        const uint32_t lod = lods[index];
        // One that does not fit stays as it is: what room is left may still do for others.
        if(usage.try_swap(get_resident_bytes(submesh, lod), get_resident_bytes(submesh, lod - 1)))
        {
            lods[index] = lod - 1;
            add_candidate(index);
        }
    }
    return lods;
}

} // namespace unravel
