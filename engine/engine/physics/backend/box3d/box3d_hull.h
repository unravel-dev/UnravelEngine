#pragma once

#include <box3d/collision.h>

#include <cstdint>
#include <vector>

namespace box3d
{

/**
 * @brief The Box3D hull of @p points, within Box3D's limits of faces and edges.
 *
 * It keeps as many vertices as Box3D takes. A hull that would be too large for that (a detailed mesh: the built-in
 * sphere's has hundreds of faces) is made again with fewer, down to the count that always fits. Box3D adds the
 * farthest point left at each step, so a smaller hull keeps the points that reach farthest and the shape keeps its
 * size. Null for points that lie flat: thinner than a thousandth of their longest side, or than 0.05 mm. The caller
 * destroys the hull with b3DestroyHull. Any thread.
 */
auto create_hull_within_limits(const b3Vec3* points, int count) -> b3HullData*;

/// Whether this thread is trying a hull that Box3D may refuse for its size: Box3D logs the refusal, which is expected
/// there, and a smaller hull follows.
auto is_trying_hull_within_limits() -> bool;

/// A destructible's surface ids carry the piece above the combine modes, plus one, so a hit, a ray and a compound
/// child tell which piece they touched. The friction and restitution callbacks read only the low bits.
auto encode_destructible_piece(std::uint64_t material_id, std::uint32_t piece) -> std::uint64_t;

/// The piece a destructible's surface id carries, or -1 for a surface that names none.
auto decode_destructible_piece(std::uint64_t material_id) -> int;

/**
 * @brief The bytes of the compound of a destructible's piece hulls at @p scale: child k is @p hulls[k] stretched by
 * @p scale, and its surface id carries piece k (encode_destructible_piece), so a hit or a ray on the whole object tells
 * which piece it touched. A null hull is left out. Empty when Box3D makes no compound. Any thread.
 */
auto make_piece_compound_bytes(const b3HullData* const* hulls, std::uint32_t count, b3Vec3 scale)
    -> std::vector<std::uint8_t>;

/**
 * @brief The hull of each of @p piece_count pieces inside @p bytes, the bytes of a compound make_piece_compound_bytes
 * made: entry k is piece k's hull at the compound's scale, null for a piece the compound leaves out. The hulls are read
 * where they are, by their offsets, so the bytes must outlive the result. Empty when the bytes
 * hold no compound this Box3D reads. Any thread.
 */
auto find_compound_piece_hulls(const std::uint8_t* bytes, std::size_t size, std::uint32_t piece_count)
    -> std::vector<const b3HullData*>;

} // namespace box3d
