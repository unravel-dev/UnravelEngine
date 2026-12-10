/*
 * Validation suite for the .nav file's tiles on every player: a tile written on this machine is laid out as the
 * browser's 32-bit player reads it, and Detour's own header checks refuse tiles of another kind.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "navigation format"
 *
 * What it pins:
 *   - a tile with every part (vertices, polygons, links, detail meshes, a tree and links between points) is as long as
 *     its parts at the sizes of the 32-bit player, and Detour's addTile finds each part where that layout puts it;
 *   - a .nav file's tiles come back byte for byte, each one whole;
 *   - Detour refuses a tile of another magic or version, and a tile cut short or with a count it does not hold is not
 *     whole, so a .nav file holding one reads as damaged.
 */

#include "../tests.h"

#include <engine/navigation/nav_data.h>
#include <engine/navigation/nav_links.h>
#include <engine/navigation/nav_tile_builder.h>

#include <DetourNavMesh.h>

#include <array>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

using namespace unravel;
using namespace unravel::test;

namespace
{

/// The sizes of a Detour tile's parts in the browser's 32-bit player (wasm32): its fields are fixed-width integers and
/// floats, the polygon references 64-bit, and Detour rounds each part up to four bytes.
struct format_layout_32
{
    static constexpr int64_t header = 100;
    static constexpr int64_t vertex = 12;
    static constexpr int64_t polygon = 32;
    static constexpr int64_t link = 16;
    static constexpr int64_t detail_mesh = 12;
    static constexpr int64_t detail_vertex = 12;
    static constexpr int64_t detail_triangle = 4;
    static constexpr int64_t tree_node = 16;
    static constexpr int64_t point_link = 36;
};

/// Where each part of a tile starts in its data, and how long the data is, in the 32-bit player's layout.
struct format_offsets
{
    int64_t vertices = 0;
    int64_t polygons = 0;
    int64_t links = 0;
    int64_t detail_meshes = 0;
    int64_t detail_vertices = 0;
    int64_t detail_triangles = 0;
    int64_t tree = 0;
    int64_t point_links = 0;
    int64_t size = 0;
};

auto format_align(int64_t bytes) -> int64_t
{
    return (bytes + 3) & ~int64_t(3);
}

auto read_format_header(const std::vector<uint8_t>& data) -> dtMeshHeader
{
    dtMeshHeader header{};
    std::memcpy(&header, data.data(), sizeof(header));
    return header;
}

auto get_format_offsets(const dtMeshHeader& header) -> format_offsets
{
    using layout = format_layout_32;
    format_offsets at;
    at.vertices = format_align(layout::header);
    at.polygons = at.vertices + format_align(layout::vertex * header.vertCount);
    at.links = at.polygons + format_align(layout::polygon * header.polyCount);
    at.detail_meshes = at.links + format_align(layout::link * header.maxLinkCount);
    at.detail_vertices = at.detail_meshes + format_align(layout::detail_mesh * header.detailMeshCount);
    at.detail_triangles = at.detail_vertices + format_align(layout::detail_vertex * header.detailVertCount);
    at.tree = at.detail_triangles + format_align(layout::detail_triangle * header.detailTriCount);
    at.point_links = at.tree + format_align(layout::tree_node * header.bvNodeCount);
    at.size = at.point_links + format_align(layout::point_link * header.offMeshConCount);
    return at;
}

auto make_format_uuid(uint8_t index) -> hpp::uuid
{
    std::array<uint8_t, 16> bytes{};
    bytes[15] = index;
    return hpp::uuid(bytes);
}

auto make_format_block(uint8_t id, const math::vec3& min, const math::vec3& max) -> nav_source
{
    nav_source source;
    source.entity = make_format_uuid(id);
    source.kind = nav_source_kind::box;
    source.world = math::translate(math::mat4(1.0f), (min + max) * 0.5f);
    source.size = max - min;
    source.bounds = math::bbox(min, max);
    return source;
}

/// Tile 0, 0 of two floors with a 2 m gap between them, a pillar on one and a jump link across the gap: a tile with
/// every part Detour writes.
auto build_format_tile() -> std::vector<uint8_t>
{
    nav_tile_input input;
    input.config = make_nav_build_config(nav_agent_type{}, nav_detail::standard, NAV_DEFAULT_TILE_SIZE);
    input.coord = {0, 0};
    input.min_y = -10.0f;
    input.max_y = 20.0f;
    input.sources = {make_format_block(1, math::vec3(1.0f, -1.0f, 1.0f), math::vec3(7.0f, 0.0f, 15.0f)),
                     make_format_block(2, math::vec3(9.0f, -1.0f, 1.0f), math::vec3(15.0f, 0.0f, 15.0f)),
                     make_format_block(3, math::vec3(3.0f, 0.0f, 6.0f), math::vec3(5.0f, 3.0f, 8.0f))};
    nav_link_source link;
    link.start = math::vec3(6.5f, 0.0f, 12.0f);
    link.end = math::vec3(9.5f, 0.0f, 12.0f);
    link.traversal = nav_link_traversal::jump;
    link.area = nav_area::jump;
    link.id = 11;
    input.links = {link};
    auto output = build_nav_tile(std::move(input));
    require(output.error.empty(), "the test tile builds: " + output.error);
    return std::move(output.data);
}

/// Offset of @p part from the start of @p data, in bytes.
auto format_offset_of(const void* part, const std::vector<uint8_t>& data) -> int64_t
{
    return static_cast<const uint8_t*>(part) - data.data();
}

void test_tiles_have_the_32_bit_layout()
{
    const auto data = build_format_tile();
    require(data.size() >= sizeof(dtMeshHeader), "the tile has a header");
    const dtMeshHeader header = read_format_header(data);
    check(header.magic == DT_NAVMESH_MAGIC, "the tile has Detour's magic");
    check(header.version == DT_NAVMESH_VERSION, "and Detour's version");
    check(header.polyCount > 0 && header.vertCount > 0 && header.maxLinkCount > 0, "the tile has polygons and links");
    check(header.detailMeshCount > 0 && header.detailVertCount >= 0 && header.detailTriCount > 0,
          "the tile has detail meshes");
    check(header.bvNodeCount > 0, "the tile has a tree");
    check(header.offMeshConCount == 1, "the tile has the link between points");

    const auto at = get_format_offsets(header);
    check(at.size == int64_t(data.size()), "the tile is as long as its parts at the 32-bit player's sizes");
    check(is_nav_tile_whole(data), "the engine finds the tile whole");

    // Detour's own reading of the tile, from the data in place.
    std::unique_ptr<dtNavMesh, void (*)(dtNavMesh*)> mesh(dtAllocNavMesh(), &dtFreeNavMesh);
    dtNavMeshParams params{};
    params.tileWidth = NAV_DEFAULT_TILE_SIZE;
    params.tileHeight = NAV_DEFAULT_TILE_SIZE;
    params.maxTiles = 4;
    params.maxPolys = 1 << 16;
    require(dtStatusSucceed(mesh->init(&params)), "a Detour mesh starts");
    auto copy = data;
    dtTileRef ref = 0;
    require(dtStatusSucceed(mesh->addTile(copy.data(), int(copy.size()), 0, 0, &ref)), "Detour takes the tile");
    const dtMeshTile* tile = mesh->getTileByRef(ref);
    require(tile != nullptr, "the tile is in the mesh");
    check(format_offset_of(tile->verts, copy) == at.vertices, "the vertices are where the 32-bit layout puts them");
    check(format_offset_of(tile->polys, copy) == at.polygons, "the polygons are where it puts them");
    check(format_offset_of(tile->links, copy) == at.links, "the links are where it puts them");
    check(format_offset_of(tile->detailMeshes, copy) == at.detail_meshes, "the detail meshes are where it puts them");
    check(format_offset_of(tile->detailVerts, copy) == at.detail_vertices, "the detail vertices are where it puts them");
    check(format_offset_of(tile->detailTris, copy) == at.detail_triangles, "the detail triangles are where it puts them");
    check(format_offset_of(tile->bvTree, copy) == at.tree, "the tree is where it puts it");
    check(format_offset_of(tile->offMeshCons, copy) == at.point_links, "the link between points is where it puts it");
    check(tile->offMeshCons[0].userId == 11u, "the link reads back with its id");
    mesh->removeTile(ref, nullptr, nullptr);
}

void test_file_keeps_whole_tiles()
{
    const auto data = build_format_tile();
    nav_data file;
    file.detour_version = get_nav_detour_version();
    file.tile_size = NAV_DEFAULT_TILE_SIZE;
    nav_data_agent_type agent;
    agent.name = nav_agent_type{}.name;
    nav_data_tile tile;
    tile.data = data;
    agent.tiles.push_back(tile);
    file.agent_types.push_back(agent);

    const auto bytes = write_nav_data_bytes(file);
    require(!bytes.empty(), "the file writes");
    const auto read = read_nav_data_bytes(bytes);
    require(read && read->agent_types.size() == 1 && read->agent_types[0].tiles.size() == 1, "the file reads back");
    const auto& read_data = read->agent_types[0].tiles[0].data;
    check(read_data == data, "its tile comes back byte for byte");
    check(is_nav_tile_whole(read_data), "and whole");

    // A tile cut short inside a file that is otherwise sound: the file reads as damaged.
    auto damaged = file;
    damaged.agent_types[0].tiles[0].data.resize(data.size() - 4);
    check(read_nav_data_bytes(write_nav_data_bytes(damaged)) == nullptr, "a file holding a tile cut short reads as none");
}

void test_foreign_tiles_are_refused()
{
    const auto data = build_format_tile();
    dtNavMeshParams params{};
    params.tileWidth = NAV_DEFAULT_TILE_SIZE;
    params.tileHeight = NAV_DEFAULT_TILE_SIZE;
    params.maxTiles = 4;
    params.maxPolys = 1 << 16;
    const auto add_to_new_mesh = [&](std::vector<uint8_t> tile) -> dtStatus
    {
        std::unique_ptr<dtNavMesh, void (*)(dtNavMesh*)> mesh(dtAllocNavMesh(), &dtFreeNavMesh);
        mesh->init(&params);
        dtTileRef ref = 0;
        const dtStatus status = mesh->addTile(tile.data(), int(tile.size()), 0, 0, &ref);
        if(dtStatusSucceed(status))
        {
            mesh->removeTile(ref, nullptr, nullptr);
        }
        return status;
    };
    const auto with_header = [&](auto change)
    {
        auto tile = data;
        dtMeshHeader header = read_format_header(tile);
        change(header);
        std::memcpy(tile.data(), &header, sizeof(header));
        return tile;
    };

    const auto other_magic = with_header([](dtMeshHeader& header) { header.magic += 1; });
    check(dtStatusDetail(add_to_new_mesh(other_magic), DT_WRONG_MAGIC), "Detour refuses a tile of another magic");
    check(!is_nav_tile_whole(other_magic), "and the engine does not find it whole");

    const auto other_version = with_header([](dtMeshHeader& header) { header.version += 1; });
    check(dtStatusDetail(add_to_new_mesh(other_version), DT_WRONG_VERSION), "Detour refuses a tile of another version");
    check(!is_nav_tile_whole(other_version), "and the engine does not find it whole");

    auto cut = data;
    cut.resize(data.size() - 4);
    check(!is_nav_tile_whole(cut), "a tile cut short is not whole");
    auto longer = data;
    longer.resize(data.size() + 4);
    check(!is_nav_tile_whole(longer), "a tile with bytes past its parts is not whole");
    check(!is_nav_tile_whole(with_header([](dtMeshHeader& header) { header.polyCount += 1; })),
          "a tile whose header counts a polygon more than it holds is not whole");
    check(!is_nav_tile_whole(with_header([](dtMeshHeader& header) { header.offMeshConCount = -1; })),
          "a tile whose header holds a count below zero is not whole");
    check(!is_nav_tile_whole(std::vector<uint8_t>(data.begin(), data.begin() + 16)),
          "a tile shorter than its header is not whole");
    check(add_to_new_mesh(data) == DT_SUCCESS, "the tile as built still goes in");
}

void run_navigation_format_suite(rtti::context& ctx)
{
    (void)ctx;
    install_nav_library_hooks();
    RUN_CASE(test_tiles_have_the_32_bit_layout());
    RUN_CASE(test_file_keeps_whole_tiles());
    RUN_CASE(test_foreign_tiles_are_refused());
}

} // namespace

REGISTER_TEST_SUITE("navigation format", run_navigation_format_suite)
