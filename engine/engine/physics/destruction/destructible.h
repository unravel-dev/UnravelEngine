#pragma once
#include <engine/engine_export.h>

#include <engine/physics/destruction/destructible_recipe.h>
#include <engine/rendering/mesh.h>

#include <math/math.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace unravel
{

/**
 * @struct destructible_frame
 * @brief Where a destructible object, or one of its parts, is: its origin, how it is turned and how it is scaled.
 */
struct destructible_frame
{
    math::vec3 position{0.0f};
    math::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    math::vec3 scale{1.0f};

    /// A point of the object's own space, in the world.
    auto to_world(const math::vec3& local) const -> math::vec3
    {
        return position + rotation * (local * scale);
    }

    /// A world point, in the object's own space.
    auto to_local(const math::vec3& world) const -> math::vec3
    {
        return (glm::inverse(rotation) * (world - position)) / scale;
    }
};

/// @p scale as a destructible is placed at: each axis keeps its sign, so a mirrored object breaks mirrored, and is at
/// least 1e-6 long, so a frame can divide by it.
inline auto get_destructible_scale(const math::vec3& scale) -> math::vec3
{
    constexpr float min_scale = 1e-6f;
    const math::vec3 size = math::max(math::abs(scale), math::vec3(min_scale));
    return math::vec3(scale.x < 0.0f ? -size.x : size.x,
                      scale.y < 0.0f ? -size.y : size.y,
                      scale.z < 0.0f ? -size.z : size.z);
}

/// Whether two poses are the same up to what float rounding moves, so a pose read back from a transform matches the one
/// written to it.
inline auto is_same_destructible_pose(const math::vec3& position_a,
                                      const math::quat& rotation_a,
                                      const math::vec3& position_b,
                                      const math::quat& rotation_b) -> bool
{
    return math::all(math::epsilonEqual(position_a, position_b, 1e-5f)) &&
           math::all(math::epsilonEqual(rotation_a, rotation_b, 1e-6f));
}

/**
 * @struct destructible_piece
 * @brief One piece a destructible breaks into, in the object's own space (unscaled).
 */
struct destructible_piece
{
    /// Where the piece's mass is centred.
    math::vec3 center_of_mass{0.0f};
    /// Cubic meters.
    float volume{0.0f};
    math::vec3 bounds_min{0.0f};
    math::vec3 bounds_max{0.0f};
    /// The piece's bonds: destructible::piece_bonds[first_bond, first_bond + bond_count).
    std::uint32_t first_bond{0};
    std::uint32_t bond_count{0};
    /// The corners of the piece's collision hull: destructible::hull_points[first_hull_point, + hull_point_count).
    std::uint32_t first_hull_point{0};
    std::uint32_t hull_point_count{0};
    /// The piece's Box3D hull: destructible::hull_bytes[hull_offset, hull_offset + hull_size).
    std::uint32_t hull_offset{0};
    std::uint32_t hull_size{0};
};

/**
 * @struct destructible_bond
 * @brief Where two pieces touch: the face the cut made between them.
 */
struct destructible_bond
{
    std::uint32_t a{0};
    std::uint32_t b{0};
    /// Square meters of shared face in the object's own space.
    float area{0.0f};
    /// The middle of the shared face.
    math::vec3 centroid{0.0f};
    /// The shared face's unit normal in the object's own space, pointing from a to b.
    math::vec3 normal{0.0f, 1.0f, 0.0f};

    /// Square meters of shared face where the object is drawn at @p scale: a stretch along the face grows it, a
    /// stretch across it does not.
    auto get_area_at(const math::vec3& scale) const -> float
    {
        const math::vec3 size = math::max(math::abs(scale), math::vec3(1e-6f));
        return area * size.x * size.y * size.z * math::length(normal / size);
    }
};

/**
 * @struct destructible_chunk
 * @brief A group of pieces cut inside one larger cell: pieces[first_piece, first_piece + piece_count).
 */
struct destructible_chunk
{
    std::uint32_t first_piece{0};
    std::uint32_t piece_count{0};
    /// The Box3D hull around all of the chunk's pieces, as a piece's. None for an object of one chunk, and none where
    /// the hull would be much larger than the pieces, filling an opening they leave: those pieces collide on their own.
    std::uint32_t hull_offset{0};
    std::uint32_t hull_size{0};
};

/**
 * @struct destructible_gi_part
 * @brief Pieces GI keeps as one surface while they stand together, all of one chunk: the pieces listed in
 * destructible::gi_part_pieces[first, first + count). Submesh i of destructible::gi_mesh is part i, with its distance
 * field and cards. A part larger than the smallest is split in two halves, parts first_child and first_child + 1,
 * which GI keeps in its place once it no longer stands whole.
 */
struct destructible_gi_part
{
    std::uint32_t first{0};
    std::uint32_t count{0};
    /// UINT32_MAX for a part that is not split.
    std::uint32_t first_child{UINT32_MAX};
};

/**
 * @struct destructible_report
 * @brief What the cut found, for the inspector and the project audit.
 */
struct destructible_report
{
    /// Edges of the model with a face on one side only: holes, which can leave pieces without some faces.
    std::uint32_t open_edge_count{0};
    /// Cut outlines that could not be closed with a face.
    std::uint32_t open_cap_outlines{0};
    /// Pieces that joined a neighbour for being smaller than the recipe's minimum.
    std::uint32_t merged_piece_count{0};
    /// Cubic meters of all pieces together.
    float total_volume{0.0f};
    /// Triangles of the model that was cut.
    std::uint32_t source_triangle_count{0};
    /// Problems worth fixing, as full sentences.
    std::vector<std::string> warnings;
};

/**
 * @brief Bytes on 16-byte boundaries, as the physics reads hull and compound data.
 */
class ENGINE_EXPORT aligned_bytes
{
public:
    aligned_bytes() = default;

    void assign(const std::uint8_t* bytes, std::size_t count);
    void resize(std::size_t count);
    auto data() -> std::uint8_t*;
    auto data() const -> const std::uint8_t*;
    auto size() const -> std::size_t;
    auto empty() const -> bool;

private:
    struct alignas(16) block
    {
        std::uint8_t bytes[16];
    };
    std::vector<block> blocks_;
    std::size_t size_{0};
};

/**
 * @class destructible
 * @brief A model cut into pieces (a .destructible asset): the recipe people write and what the editor cut from it when
 * the asset compiled. Pieces are data, not entities: the destructible component draws them through one model and
 * simulates them as a few bodies.
 */
class ENGINE_EXPORT destructible
{
public:
    using sptr = std::shared_ptr<destructible>;

    /// How the model is cut: what the .destructible file holds.
    destructible_recipe recipe;

    /// The pieces, grouped by chunk.
    std::vector<destructible_piece> pieces;
    /// The bonds, sorted by their pieces.
    std::vector<destructible_bond> bonds;
    /// Every piece's bonds by index into bonds (destructible_piece::first_bond).
    std::vector<std::uint32_t> piece_bonds;
    std::vector<destructible_chunk> chunks;
    /// The corners of every piece's hull.
    std::vector<math::vec3> hull_points;
    /// Box3D hull data of every piece and chunk, each starting on a 16-byte boundary.
    aligned_bytes hull_bytes;
    /// Box3D compound data of every piece hull, at the recipe's cut scale (the scale the model is drawn at): the whole
    /// object's collision.
    aligned_bytes compound_bytes;
    /// The bounds of all pieces.
    math::vec3 bounds_min{0.0f};
    math::vec3 bounds_max{0.0f};
    destructible_report report;
    /// The material slot of the faces the cut opened: the one after the model's.
    std::uint32_t interior_slot{0};

    /// The pieces as one mesh: each vertex follows its piece as a bone (bone i is piece i). Material slots: the model's,
    /// then one for the faces the cut opened. Filled when the asset compiles; moved into pieces_mesh when it loads.
    mesh::load_data pieces_mesh_data;
    /// The pieces mesh, made when the asset loads.
    std::shared_ptr<mesh> pieces_mesh;

    /// The parts GI places for a broken object, a tree per chunk: the first parts are the chunks', one each in chunk
    /// order, and every other part is a half of a larger one. None when the model has no distance field.
    std::vector<destructible_gi_part> gi_parts;
    /// The pieces of the GI parts, each piece once, in an order that makes every part's pieces one range.
    std::vector<std::uint32_t> gi_part_pieces;
    /// The GI parts as one mesh without bones: submesh i is part i, in the object's own space stretched by the
    /// recipe's cut scale, with its distance field and cards. Filled when the asset compiles; moved into gi_mesh when
    /// it loads.
    mesh::load_data gi_mesh_data;
    /// The GI parts mesh, made the first time an object of the asset is drawn broken, and the id GI keys it by.
    std::shared_ptr<mesh> gi_mesh;
    hpp::uuid gi_mesh_uid;

    /// Whether the asset holds pieces: its compile cut the model.
    auto has_pieces() const -> bool;
    /// Cubic meters of all pieces at scale 1, never zero.
    auto get_total_volume() const -> float;
    /// The typical size of a piece in meters at @p scale, the edge of a cube of a piece's mean volume: how far an
    /// impact on the object reaches.
    auto get_piece_size(const math::vec3& scale) const -> float;
    /// The height of every piece's lowest corner where @p frame places the object, into @p lowest; returns the lowest
    /// of all.
    auto get_lowest_heights(const destructible_frame& frame, std::vector<float>& lowest) const -> float;
    /// The bonds of piece @p piece_index, as indices into bonds.
    auto get_piece_bonds(std::uint32_t piece_index) const -> const std::uint32_t*;
    /// The Box3D hull bytes of a piece, null for a piece without a hull.
    auto get_piece_hull(std::uint32_t piece_index) const -> const std::uint8_t*;
    /// The Box3D hull bytes of a chunk, null for a chunk without a hull.
    auto get_chunk_hull(std::uint32_t chunk_index) const -> const std::uint8_t*;
    /// Builds pieces_mesh from pieces_mesh_data. Any thread. Without @p hardware_copy the mesh holds no GPU buffers,
    /// for code that only reads it.
    auto prepare_pieces_mesh(bool hardware_copy = true) -> bool;
    /// Builds gi_mesh from gi_mesh_data, with GPU buffers for the GI card captures unless @p hardware_copy is false.
    /// Any thread. False for an asset without GI parts, and for one whose mesh does not load, which then has none.
    auto prepare_gi_mesh(bool hardware_copy = true) -> bool;
    /// How many GI parts are not split: the smallest surfaces GI keeps of a broken object.
    auto get_smallest_gi_part_count() const -> std::size_t;
};

} // namespace unravel
