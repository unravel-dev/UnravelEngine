#include "triangle_lod_choice.h"

#include <engine/rendering/gpu_resource_utils.h>
#include <graphics/device_caps.h>
#include <graphics/eviction.h>

#include <algorithm>
#include <cstddef>
#include <numeric>

namespace unravel
{
namespace
{

/// The part of the device's memory the scene's triangles may take: one in this many.
constexpr uint64_t traced_memory_divisor = 2;

} // namespace

auto triangle_bytes::operator+=(const triangle_bytes& other) -> triangle_bytes&
{
    trees += other.trees;
    vertices += other.vertices;
    return *this;
}

auto triangle_bytes::operator-=(const triangle_bytes& other) -> triangle_bytes&
{
    trees -= other.trees;
    vertices -= other.vertices;
    return *this;
}

auto triangle_budget::holds(const triangle_bytes& bytes) const -> bool
{
    return bytes.trees <= buffer_bytes && bytes.vertices <= buffer_bytes && bytes.get_total() <= total_bytes;
}

auto choose_triangle_lods(hpp::span<const triangle_demand> demands, const triangle_budget& budget) -> std::vector<uint32_t>
{
    std::vector<uint32_t> lods(demands.size(), 0u);
    triangle_bytes used;
    for(const triangle_demand& demand : demands)
    {
        used += demand.lods.front();
    }
    if(budget.holds(used))
    {
        return lods;
    }

    std::vector<size_t> largest_first(demands.size());
    std::iota(largest_first.begin(), largest_first.end(), size_t(0));
    std::stable_sort(largest_first.begin(),
                     largest_first.end(),
                     [&](size_t a, size_t b)
                     {
                         return demands[a].importance > demands[b].importance;
                     });
    const auto fits_with = [&](const triangle_bytes& more)
    {
        triangle_bytes sum = used;
        sum += more;
        return budget.holds(sum);
    };
    used = {};
    for(const size_t index : largest_first)
    {
        const auto& sizes = demands[index].lods;
        const bool is_in = fits_with(sizes.back());
        lods[index] = is_in ? uint32_t(sizes.size() - 1) : triangle_lod_left_out;
        used += is_in ? sizes.back() : triangle_bytes{};
    }
    for(const size_t index : largest_first)
    {
        if(lods[index] == triangle_lod_left_out)
        {
            continue;
        }
        const auto& sizes = demands[index].lods;
        used -= sizes[lods[index]];
        const auto finest = std::find_if(sizes.begin(), sizes.begin() + ptrdiff_t(lods[index]), fits_with);
        lods[index] = uint32_t(finest - sizes.begin());
        used += *finest;
    }
    return lods;
}

auto get_device_triangle_budget() -> triangle_budget
{
    const gfx::device_caps& caps = gfx::get_device_caps();
    const bool is_direct3d = caps.renderer == bgfx::RendererType::Direct3D11 || caps.renderer == bgfx::RendererType::Direct3D12;
    constexpr uint64_t largest_view = uint64_t(gpu_resource::max_uint4_view_rows) * 4 * sizeof(uint32_t);
    triangle_budget budget;
    budget.buffer_bytes = is_direct3d ? std::min<uint64_t>(caps.max_storage_buffer_size, largest_view)
                                      : caps.max_storage_buffer_size;
    const uint64_t device_bytes = gfx::eviction::current_budget().hard_limit_bytes;
    // Without a budget the device's memory is not known.
    budget.total_bytes = device_bytes > 0 ? device_bytes / traced_memory_divisor : budget.buffer_bytes * 2;
    return budget;
}

} // namespace unravel
