#pragma once
#include <engine/engine_export.h>

#include <hpp/span.hpp>

#include <cstdint>
#include <limits>
#include <vector>

/**
 * @file triangle_lod_choice.h
 * @brief Which LOD of each mesh rays are traced through when the scene's triangles do not all fit the GPU.
 */

namespace unravel
{

/// The bytes a mesh takes in each buffer.
struct triangle_bytes
{
    uint64_t trees = 0;
    uint64_t vertices = 0;

    auto get_total() const -> uint64_t
    {
        return trees + vertices;
    }
    auto operator+=(const triangle_bytes& other) -> triangle_bytes&;
    auto operator-=(const triangle_bytes& other) -> triangle_bytes&;
};

/// The room there is for the triangles.
struct triangle_budget
{
    /// The most bytes of one buffer.
    uint64_t buffer_bytes = 0;
    /// The most bytes of both.
    uint64_t total_bytes = 0;

    /// Whether @p bytes stay within it.
    auto holds(const triangle_bytes& bytes) const -> bool;
};

/// A mesh that asks for room.
struct triangle_demand
{
    /// What each of its LODs takes, the most detailed first.
    std::vector<triangle_bytes> lods;
    /// How large the mesh shows: of two that do not both fit, the one of the larger importance keeps its detail.
    int importance = 0;
};

/// choose_triangle_lods: the mesh is left out.
constexpr uint32_t triangle_lod_left_out = std::numeric_limits<uint32_t>::max();

/**
 * @brief The LOD each of @p demands gets within @p budget, or triangle_lod_left_out.
 *
 * Every mesh keeps its full detail while all of them fit. Past that, the meshes that show largest take what they need
 * first: a mesh is left out only when the budget does not hold even its last LOD beside those of the larger ones, and
 * what room is left then buys the larger ones their finer LODs back.
 */
ENGINE_EXPORT auto choose_triangle_lods(hpp::span<const triangle_demand> demands, const triangle_budget& budget)
    -> std::vector<uint32_t>;

/// The room the device has for the triangles of a scene: its largest buffers, and half of the memory it may use.
ENGINE_EXPORT auto get_device_triangle_budget() -> triangle_budget;

} // namespace unravel
