#pragma once
#include <engine/engine_export.h>

#include "cluster_mesh.h"

#include <engine/rendering/free_ranges.h>

#include <bgfx/bgfx.h>
#include <hpp/optional.hpp>

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

/**
 * @file cluster_pool.h
 * @brief The buffers that the clusters of all meshes lie in for the shaders. A mesh comes into them and leaves without the others
 *        being uploaded again.
 */

namespace unravel
{

/// The arrays of a cluster_mesh that shaders read. Each is a buffer of a cluster_pool.
enum class cluster_array : uint8_t
{
    clusters,
    chunks,
    groups,
    words,
    count
};

/// An entry of each array: how many there are of them, or where the first one lies.
struct cluster_entries
{
    std::array<uint32_t, size_t(cluster_array::count)> values{};

    /// How many @p mesh has.
    ENGINE_EXPORT static auto of(const cluster_mesh& mesh) -> cluster_entries;

    auto operator[](cluster_array array) -> uint32_t&
    {
        return values[size_t(array)];
    }
    auto operator[](cluster_array array) const -> uint32_t
    {
        return values[size_t(array)];
    }
    /// The bytes that so many take.
    ENGINE_EXPORT auto get_bytes() const -> uint64_t;
    /// Whether @p other are no more of any array.
    ENGINE_EXPORT auto holds(const cluster_entries& other) const -> bool;
    /// With @p other added, each as many as an entry can say at most.
    ENGINE_EXPORT auto plus(const cluster_entries& other) const -> cluster_entries;
};

/// The capacity of a pool made for @p needed, on a device where it may have @p most: with @p has_spare for some more, since more
/// meshes are likely to come to one that already grew.
ENGINE_EXPORT auto get_pool_capacity(const cluster_entries& needed, const cluster_entries& most, bool has_spare) -> cluster_entries;

/// Whether a pool of @p capacity_bytes of which @p taken_bytes are taken is far too large.
ENGINE_EXPORT auto is_pool_loose(uint64_t taken_bytes, uint64_t capacity_bytes) -> bool;

/// Which entries of the arrays are taken.
class ENGINE_EXPORT cluster_space
{
public:
    /// Nothing of @p capacity is taken.
    explicit cluster_space(const cluster_entries& capacity);

    /// Where so many as @p wanted, one of each at least, are now taken in every array; nothing, and none taken, when an array has
    /// no gap for them.
    auto take(const cluster_entries& wanted) -> hpp::optional<cluster_entries>;
    /// Gives back what take gave for @p wanted at @p first.
    void give_back(const cluster_entries& first, const cluster_entries& wanted);

    auto get_capacity_bytes() const -> uint64_t;
    auto get_taken_bytes() const -> uint64_t;

private:
    /// By cluster_array.
    std::vector<free_ranges> ranges_;
};

class ENGINE_EXPORT cluster_pool
{
public:
    cluster_pool() = default;
    ~cluster_pool();
    cluster_pool(const cluster_pool&) = delete;
    auto operator=(const cluster_pool&) -> cluster_pool& = delete;

    /// The most entries the arrays may have on this device.
    static auto get_most_entries() -> cluster_entries;

    /// Lets go of all that is in it, and makes room for @p capacity: none for a capacity of nothing.
    void remake(const cluster_entries& capacity);

    /// Uploads @p mesh, which has clusters, for the draws and dispatches from this frame on. Where it lies, nothing when there is
    /// no gap for it.
    auto add(const std::shared_ptr<const cluster_mesh>& mesh) -> hpp::optional<cluster_entries>;
    /// Frees the room of @p mesh, which add put at @p first.
    void remove(const cluster_mesh& mesh, const cluster_entries& first);

    auto get_capacity_bytes() const -> uint64_t;
    auto get_taken_bytes() const -> uint64_t;

    /// Binds @p array at @p stage for a compute shader to read.
    void bind(cluster_array array, uint8_t stage) const;

private:
    void destroy_buffers();

    /// None without buffers.
    hpp::optional<cluster_space> space_;
    /// Of cluster_array::clusters, chunks and groups, whose entries are rows of four words.
    std::array<bgfx::DynamicVertexBufferHandle, size_t(cluster_array::words)> rows_{
        {{bgfx::kInvalidHandle}, {bgfx::kInvalidHandle}, {bgfx::kInvalidHandle}}};
    bgfx::DynamicIndexBufferHandle words_{bgfx::kInvalidHandle};
};

} // namespace unravel
