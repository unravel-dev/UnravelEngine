#include "nav_overlay.h"

#include <engine/navigation/nav_query.h>
#include <engine/navigation/nav_world.h>
#include <engine/profiler/profiler.h>
#include <engine/rendering/camera.h>
#include <engine/settings/settings.h>

#define XXH_INLINE_ALL
#include <filesystem/xxhash.h>

#include <DetourNavMesh.h>

#include <algorithm>
#include <cmath>

namespace unravel
{

namespace
{
/// The geometries the overlay may hold: the debug draw has 256 for every user, and other gizmos make theirs each frame.
constexpr size_t NAV_OVERLAY_MAX_GEOMETRIES = 160;
/// How far above the ground the overlay floats, so the ground does not hide it.
constexpr float NAV_OVERLAY_LIFT = 0.05f;
/// How much nearer the eye the overlay is drawn, as a share of its distance. A point moved along its own view ray keeps
/// its place on screen and only comes nearer in depth, the more the farther it is, as the depth buffer's steps grow:
/// patches and markers laid on the ground near the overlay's height then stay under it at every distance.
constexpr float NAV_OVERLAY_EYE_PULL = 0.002f;

template<typename T>
auto mix_overlay_value(uint64_t seed, const T& value) -> uint64_t
{
    return XXH3_64bits_withSeed(&value, sizeof(value), seed);
}

/// What the tables say of the tile's polygons, as far as the overlay draws it: their overlay areas, and their islands
/// when the overlay colours by island.
auto hash_overlay_tile_tables(const nav_world& world,
                              uint32_t agent_type,
                              const nav_tile_coord& coord,
                              const nav_poly_index* index,
                              bool by_island) -> uint64_t
{
    const dtNavMesh* mesh = world.get_navmesh(agent_type);
    if(index == nullptr || mesh == nullptr || (!by_island && !index->has_overlay()))
    {
        return 0;
    }
    const dtMeshTile* tile = mesh->getTileAt(coord.x, coord.z, 0);
    if(tile == nullptr || tile->header == nullptr)
    {
        return 0;
    }
    const dtPolyRef base = mesh->getPolyRefBase(tile);
    uint64_t hash = 0;
    for(int p = 0; p < tile->header->polyCount; ++p)
    {
        const dtPolyRef ref = base | dtPolyRef(p);
        hash = mix_overlay_value(hash, index->find_overlay_area(ref));
        if(by_island)
        {
            hash = mix_overlay_value(hash, index->find_island(ref));
        }
    }
    return hash;
}

auto floor_div(int32_t value, int32_t divisor) -> int32_t
{
    return int32_t(std::floor(float(value) / float(divisor)));
}

auto to_abgr(const math::color& color, float alpha) -> uint32_t
{
    const auto channel = [](float value) -> uint32_t
    {
        return uint32_t(std::clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f);
    };
    return (channel(alpha) << 24u) | (channel(color.value.b) << 16u) | (channel(color.value.g) << 8u) | channel(color.value.r);
}
} // namespace

nav_overlay::nav_overlay() = default;

nav_overlay::~nav_overlay() = default;

auto nav_overlay::init(rtti::context& ctx) -> bool
{
    (void)ctx;
    return true;
}

auto nav_overlay::deinit(rtti::context& ctx) -> bool
{
    (void)ctx;
    destroy_all();
    return true;
}

void nav_overlay::set_agent_type(uint32_t agent_type)
{
    if(agent_type != agent_type_)
    {
        agent_type_ = agent_type;
        destroy_all();
    }
}

void nav_overlay::set_colors(nav_overlay_colors colors)
{
    colors_ = colors;
}

void nav_overlay::set_focus_island(uint32_t island)
{
    focus_island_ = island;
}

auto nav_overlay::get_island_color(uint32_t island) -> math::color
{
    // Hues a golden angle apart: neighbouring ids stay far apart in colour.
    const float hue = std::fmod(float(island) * 0.618034f, 1.0f) * 6.0f;
    const float x = 1.0f - std::abs(std::fmod(hue, 2.0f) - 1.0f);
    const int sector = int(hue);
    const math::vec3 rgb = sector == 0   ? math::vec3(1.0f, x, 0.0f)
                           : sector == 1 ? math::vec3(x, 1.0f, 0.0f)
                           : sector == 2 ? math::vec3(0.0f, 1.0f, x)
                           : sector == 3 ? math::vec3(0.0f, x, 1.0f)
                           : sector == 4 ? math::vec3(x, 0.0f, 1.0f)
                                         : math::vec3(1.0f, 0.0f, x);
    // Lifted toward white so the ground under it still reads.
    const math::vec3 light = rgb * 0.75f + math::vec3(0.2f);
    return math::color(light.x, light.y, light.z, 1.0f);
}

auto nav_overlay::get_geometry_count() const -> size_t
{
    size_t count = 0;
    for(const auto& [key, item] : chunks_)
    {
        count += item.parts.size();
    }
    return count;
}

void nav_overlay::destroy(chunk& item)
{
    for(auto& piece : item.parts)
    {
        if(isValid(piece.geometry))
        {
            ddDestroy(piece.geometry);
        }
    }
    item.parts.clear();
}

void nav_overlay::destroy_all()
{
    for(auto& [key, item] : chunks_)
    {
        destroy(item);
    }
    chunks_.clear();
    revision_ = ~0ull;
}

void nav_overlay::update(rtti::context& ctx)
{
    auto& world = ctx.get_cached<nav_world>();
    // The tables carry the islands and, in play, the cost overlays' areas: they are made again at every commit, so
    // the chunks read them only when that is drawn, and a chunk is made again only when what it draws changed.
    const bool by_island = is_by_island();
    const bool needs_index = by_island || world.get_cost_overlay_count() > 0;
    const auto index = needs_index ? world.get_poly_index(agent_type_) : nullptr;
    const bool tables_changed = index != grouped_with_ || by_island != grouped_by_island_;
    if(tables_changed)
    {
        grouped_with_ = index;
        grouped_by_island_ = by_island;
    }
    if(!tables_changed && world.get_revision() == revision_ && world.get_mesh_epoch() == epoch_)
    {
        return;
    }
    APP_SCOPE_PERF("Navigation/Overlay Update");
    revision_ = world.get_revision();
    epoch_ = world.get_mesh_epoch();
    if(agent_type_ >= world.get_agent_types().size())
    {
        destroy_all();
        revision_ = world.get_revision();
        return;
    }
    const auto& tiles = world.get_tiles(agent_type_);
    // A world of many tiles draws in larger chunks, so the geometries stay within their budget.
    for(;;)
    {
        std::map<chunk_key, size_t> counts;
        for(const auto& [coord, tile] : tiles)
        {
            ++counts[{floor_div(coord.x, chunk_side_), floor_div(coord.z, chunk_side_)}];
        }
        // Each chunk holds a geometry per area its tiles have: a guess of two each keeps room for the areas.
        if(counts.size() * 2 <= NAV_OVERLAY_MAX_GEOMETRIES || chunk_side_ >= 64)
        {
            break;
        }
        chunk_side_ *= 2;
        destroy_all();
        revision_ = world.get_revision();
    }

    std::map<chunk_key, uint64_t> signatures;
    std::map<chunk_key, std::vector<nav_tile_coord>> members;
    for(const auto& [coord, tile] : tiles)
    {
        const chunk_key key{floor_div(coord.x, chunk_side_), floor_div(coord.z, chunk_side_)};
        auto& signature = signatures[key];
        signature = mix_overlay_value(signature, coord.x) ^ mix_overlay_value(tile.source_hash, coord.z);
        signature = mix_overlay_value(signature, tile.owner);
        signature = mix_overlay_value(signature, uint64_t(tile.data.size()));
        signature = mix_overlay_value(signature, reinterpret_cast<uintptr_t>(tile.data.data()));
        signature = mix_overlay_value(signature, hash_overlay_tile_tables(world, agent_type_, coord, index.get(), by_island));
        signature = mix_overlay_value(signature, by_island);
        members[key].push_back(coord);
    }
    for(auto it = chunks_.begin(); it != chunks_.end();)
    {
        if(signatures.count(it->first) == 0)
        {
            destroy(it->second);
            it = chunks_.erase(it);
            continue;
        }
        ++it;
    }
    for(const auto& [key, signature] : signatures)
    {
        auto& item = chunks_[key];
        if(item.signature == signature && !item.parts.empty())
        {
            continue;
        }
        destroy(item);
        item.signature = signature;
        std::vector<nav_area_triangles> groups;
        std::vector<DdVertex> vertices;
        for(const auto& coord : members[key])
        {
            get_nav_tile_triangles(world, agent_type_, coord, NAV_OVERLAY_LIFT, groups, index.get(), by_island);
        }
        for(const auto& group : groups)
        {
            if(group.indices.empty() || get_geometry_count() >= NAV_OVERLAY_MAX_GEOMETRIES)
            {
                continue;
            }
            vertices.clear();
            vertices.reserve(group.vertices.size());
            for(const auto& vertex : group.vertices)
            {
                vertices.push_back({vertex.x, vertex.y, vertex.z});
            }
            const GeometryHandle geometry = ddCreateGeometry(uint32_t(vertices.size()),
                                                             vertices.data(),
                                                             uint32_t(group.indices.size()),
                                                             group.indices.data(),
                                                             true);
            if(isValid(geometry))
            {
                item.parts.push_back({group.area, group.island, geometry});
            }
        }
    }
}

void nav_overlay::draw(rtti::context& ctx, const camera& cam, gfx::dd_raii& dd)
{
    if(!ctx.has<nav_world>())
    {
        return;
    }
    update(ctx);
    if(chunks_.empty())
    {
        return;
    }
    std::vector<nav_area_type> areas = get_builtin_nav_areas();
    if(ctx.has<settings>() && !ctx.get<settings>().navigation.areas.empty())
    {
        areas = ctx.get<settings>().navigation.areas;
    }
    DebugDrawEncoderScopePush scope(dd.encoder);
    const math::vec3& eye = cam.get_position();
    const math::mat4 pull = math::translate(math::mat4(1.0f), eye) *
                            math::scale(math::mat4(1.0f), math::vec3(1.0f - NAV_OVERLAY_EYE_PULL)) *
                            math::translate(math::mat4(1.0f), -eye);
    dd.encoder.pushTransform(math::value_ptr(pull));
    for(const auto& [key, item] : chunks_)
    {
        for(const auto& piece : item.parts)
        {
            math::color color = piece.area < areas.size() ? areas[piece.area].color : math::color(0.6f, 0.6f, 0.6f, 1.0f);
            float fill = 0.35f;
            float edge = 0.8f;
            if(grouped_by_island_)
            {
                color = get_island_color(piece.island);
                // What the focused island cannot reach dims to grey.
                if(focus_island_ != 0 && piece.island != focus_island_)
                {
                    color = math::color(0.45f, 0.45f, 0.45f, 1.0f);
                    fill = 0.12f;
                    edge = 0.25f;
                }
                else if(focus_island_ != 0)
                {
                    fill = 0.5f;
                }
            }
            // Detour's triangles face up wound the other way round from the engine's meshes.
            dd.encoder.setState(true, false, false);
            dd.encoder.setWireframe(false);
            dd.encoder.setColor(to_abgr(color, fill));
            dd.encoder.draw(piece.geometry);
            dd.encoder.setWireframe(true);
            dd.encoder.setColor(to_abgr(math::color(color.value.r * 0.55f, color.value.g * 0.55f, color.value.b * 0.55f, 1.0f), edge));
            dd.encoder.draw(piece.geometry);
        }
    }
    dd.encoder.popTransform();
}

} // namespace unravel
