#include "cluster_pool.h"

#include <engine/rendering/gpu_resource_utils.h>

#include <graphics/eviction.h>

#include <algorithm>
#include <functional>
#include <limits>
#include <vector>

namespace unravel
{
namespace
{

constexpr auto cluster_array_count = size_t(cluster_array::count);

constexpr std::array<uint32_t, cluster_array_count> cluster_entry_bytes{
    sizeof(cluster_record), sizeof(cluster_chunk), sizeof(cluster_group_record), sizeof(uint32_t)};

/// The part of what the meshes take that a pool with spare has besides: one in this many.
constexpr uint32_t pool_spare_divisor = 8;
/// A pool is loose when so many times what is taken fits into it.
constexpr uint64_t loose_pool_factor = 2;

/// The rows of an entry of @p array, which is not that of the words.
constexpr auto get_entry_rows(cluster_array array) -> uint32_t
{
    return cluster_entry_bytes[size_t(array)] / uint32_t(sizeof(cluster_row));
}

/// Memory for @p entries, each of which @p place moves to where what it names lies in the pool.
template<typename T, typename Place>
auto make_placed_copy(const std::vector<T>& entries, const Place& place) -> const bgfx::Memory*
{
    const bgfx::Memory* memory = bgfx::alloc(uint32_t(entries.size() * sizeof(T)));
    auto* placed = reinterpret_cast<T*>(memory->data);
    for(T entry : entries)
    {
        place(entry);
        *placed++ = entry;
    }
    return memory;
}

/// The memory of @p entries, a part of @p owner, which stays until it is uploaded.
template<typename T>
auto make_shared_ref(const std::shared_ptr<const cluster_mesh>& owner, const std::vector<T>& entries) -> const bgfx::Memory*
{
    using owner_t = std::shared_ptr<const cluster_mesh>;
    const auto release = [](void* /*data*/, void* held)
    {
        delete static_cast<owner_t*>(held);
    };
    return bgfx::makeRef(entries.data(), uint32_t(entries.size() * sizeof(T)), release, new owner_t(owner));
}

} // namespace

auto get_pool_capacity(const cluster_entries& needed, const cluster_entries& most, bool has_spare) -> cluster_entries
{
    cluster_entries capacity = needed;
    for(size_t i = 0; has_spare && i < cluster_array_count; ++i)
    {
        capacity.values[i] += std::min(needed.values[i] / pool_spare_divisor, most.values[i] - needed.values[i]);
    }
    return capacity;
}

auto is_pool_loose(uint64_t taken_bytes, uint64_t capacity_bytes) -> bool
{
    return taken_bytes * loose_pool_factor < capacity_bytes;
}

auto cluster_entries::of(const cluster_mesh& mesh) -> cluster_entries
{
    return {{uint32_t(mesh.clusters.size()), uint32_t(mesh.chunks.size()), uint32_t(mesh.groups.size()), uint32_t(mesh.words.size())}};
}

auto cluster_entries::get_bytes() const -> uint64_t
{
    uint64_t bytes = 0;
    for(size_t i = 0; i < cluster_array_count; ++i)
    {
        bytes += uint64_t(values[i]) * cluster_entry_bytes[i];
    }
    return bytes;
}

auto cluster_entries::holds(const cluster_entries& other) const -> bool
{
    return std::equal(values.begin(), values.end(), other.values.begin(), std::greater_equal<>());
}

auto cluster_entries::plus(const cluster_entries& other) const -> cluster_entries
{
    cluster_entries sum;
    for(size_t i = 0; i < cluster_array_count; ++i)
    {
        sum.values[i] = uint32_t(std::min<uint64_t>(uint64_t(values[i]) + other.values[i], std::numeric_limits<uint32_t>::max()));
    }
    return sum;
}

cluster_space::cluster_space(const cluster_entries& capacity)
{
    ranges_.reserve(cluster_array_count);
    for(const uint32_t count : capacity.values)
    {
        ranges_.emplace_back(count);
    }
}

auto cluster_space::take(const cluster_entries& wanted) -> hpp::optional<cluster_entries>
{
    for(size_t i = 0; i < cluster_array_count; ++i)
    {
        if(!ranges_[i].has_gap(wanted.values[i]))
        {
            return {};
        }
    }
    cluster_entries first;
    for(size_t i = 0; i < cluster_array_count; ++i)
    {
        first.values[i] = *ranges_[i].allocate(wanted.values[i]);
    }
    return first;
}

void cluster_space::give_back(const cluster_entries& first, const cluster_entries& wanted)
{
    for(size_t i = 0; i < cluster_array_count; ++i)
    {
        ranges_[i].free(first.values[i], wanted.values[i]);
    }
}

auto cluster_space::get_capacity_bytes() const -> uint64_t
{
    cluster_entries capacity;
    for(size_t i = 0; i < cluster_array_count; ++i)
    {
        capacity.values[i] = ranges_[i].get_count();
    }
    return capacity.get_bytes();
}

auto cluster_space::get_taken_bytes() const -> uint64_t
{
    cluster_entries taken;
    for(size_t i = 0; i < cluster_array_count; ++i)
    {
        taken.values[i] = ranges_[i].get_used();
    }
    return taken.get_bytes();
}

cluster_pool::~cluster_pool()
{
    destroy_buffers();
}

void cluster_pool::destroy_buffers()
{
    for(auto& buffer : rows_)
    {
        gpu_resource::destroy_handle(buffer);
    }
    gpu_resource::destroy_handle(words_);
}

auto cluster_pool::get_most_entries() -> cluster_entries
{
    // A bgfx::Memory and what a cluster names of the words are 32 bits.
    constexpr uint64_t most_bytes = std::numeric_limits<uint32_t>::max();
    cluster_entries most;
    for(size_t i = 0; i < cluster_array_count; ++i)
    {
        const bool has_rows = i != size_t(cluster_array::words);
        const uint64_t on_device =
            has_rows ? gpu_resource::get_max_uint4_buffer_bytes() : gpu_resource::get_max_buffer_bytes(sizeof(uint32_t));
        most.values[i] = uint32_t(std::min(on_device, most_bytes) / cluster_entry_bytes[i]);
    }
    return most;
}

void cluster_pool::remake(const cluster_entries& capacity)
{
    destroy_buffers();
    space_.reset();
    const uint64_t bytes = capacity.get_bytes();
    if(bytes == 0)
    {
        return;
    }
    gfx::eviction::reclaim_for(bytes);
    for(size_t i = 0; i < rows_.size(); ++i)
    {
        rows_[i] = gpu_resource::make_dynamic_uint4_buffer(capacity.values[i] * get_entry_rows(cluster_array(i)));
    }
    words_ = gpu_resource::make_dynamic_uint_table(capacity[cluster_array::words]);
    gfx::eviction::note_pending_allocation(bytes);
    space_.emplace(capacity);
}

auto cluster_pool::add(const std::shared_ptr<const cluster_mesh>& mesh) -> hpp::optional<cluster_entries>
{
    const auto place = space_ ? space_->take(cluster_entries::of(*mesh)) : hpp::optional<cluster_entries>();
    if(!place)
    {
        return place;
    }
    const cluster_entries& first = *place;
    const auto upload = [&](cluster_array array, const bgfx::Memory* entries)
    {
        bgfx::update(rows_[size_t(array)], first[array] * get_entry_rows(array), entries);
    };
    const auto place_cluster = [&](cluster_record& cluster)
    {
        move_cluster(cluster, first[cluster_array::groups], first[cluster_array::words]);
    };
    const auto place_chunk = [&](cluster_chunk& chunk)
    {
        move_chunk(chunk, first[cluster_array::clusters]);
    };
    upload(cluster_array::clusters, make_placed_copy(mesh->clusters, place_cluster));
    upload(cluster_array::chunks, make_placed_copy(mesh->chunks, place_chunk));
    upload(cluster_array::groups, make_shared_ref(mesh, mesh->groups));
    bgfx::update(words_, first[cluster_array::words], make_shared_ref(mesh, mesh->words));
    return place;
}

void cluster_pool::remove(const cluster_mesh& mesh, const cluster_entries& first)
{
    space_->give_back(first, cluster_entries::of(mesh));
}

auto cluster_pool::get_capacity_bytes() const -> uint64_t
{
    return space_ ? space_->get_capacity_bytes() : 0;
}

auto cluster_pool::get_taken_bytes() const -> uint64_t
{
    return space_ ? space_->get_taken_bytes() : 0;
}

void cluster_pool::bind(cluster_array array, uint8_t stage) const
{
    if(array == cluster_array::words)
    {
        bgfx::setBuffer(stage, words_, bgfx::Access::Read);
        return;
    }
    bgfx::setBuffer(stage, rows_[size_t(array)], bgfx::Access::Read);
}

} // namespace unravel
