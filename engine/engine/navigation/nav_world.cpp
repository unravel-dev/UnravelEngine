#include "nav_world.h"

#include <engine/events.h>
#include <engine/navigation/nav_data.h>

#include <concurrency/concurrentqueue.h>
#include <concurrency/parallel.h>
#include <logging/logging.h>

#include <DetourNavMesh.h>

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cmath>
#include <cstring>
#include <set>

namespace unravel
{
namespace
{
/// Tiles a mesh has room for when made; it doubles when full.
constexpr size_t nav_initial_tile_capacity = 256;
/// The most polygons Detour's node pool holds.
constexpr uint32_t nav_max_search_budget = 65535;
/// The fewest: Detour's node pool hashes a quarter of its size, which must be at least one.
constexpr uint32_t nav_min_search_budget = 16;

/// An epoch no mesh of any world had before: a thread's query made over a mesh of another epoch is made again.
auto next_nav_mesh_epoch() -> uint64_t
{
    static std::atomic<uint64_t> last{0};
    return last.fetch_add(1, std::memory_order_relaxed) + 1;
}

void free_navmesh(dtNavMesh* mesh)
{
    dtFreeNavMesh(mesh);
}

/// Whether @p data is a Detour tile of this build's version standing at @p coord.
auto is_tile_data_at(const std::vector<uint8_t>& data, const nav_tile_coord& coord) -> bool
{
    dtMeshHeader header{};
    return read_nav_tile_header(data, header) && header.version == DT_NAVMESH_VERSION && header.x == coord.x &&
           header.y == coord.z && header.layer == 0;
}
} // namespace

struct nav_world::request_queue
{
    moodycamel::ConcurrentQueue<std::shared_ptr<nav_path_request>> pending;
};

struct nav_world::mesh_slot
{
    std::unique_ptr<dtNavMesh, void (*)(dtNavMesh*)> mesh{nullptr, &free_navmesh};
    size_t capacity = 0;
    std::unordered_map<nav_tile_coord, nav_world_tile> tiles;
    std::unordered_map<nav_tile_coord, dtTileRef> refs;
};

nav_world::nav_world()
    : own_thread_(std::this_thread::get_id())
    , requests_(std::make_unique<request_queue>())
    , scheduler_(std::make_unique<nav_build_scheduler>())
{
    install_nav_library_hooks();
    std::vector<float> costs;
    for(const auto& area : get_builtin_nav_areas())
    {
        costs.push_back(area.cost);
    }
    set_area_costs(std::move(costs));
    configure({nav_agent_type{}}, NAV_DEFAULT_TILE_SIZE);
}

nav_world::~nav_world()
{
    // Detour's meshes point into the tiles' data: they go first.
    for(auto& slot : meshes_)
    {
        slot->mesh.reset();
    }
}

auto nav_world::init(rtti::context& ctx) -> bool
{
    (void)ctx;
    // The threading mode is settled once the threader has started: builds run where it says.
    set_scheduler_settings(nav_scheduler_settings::make_default());
    return true;
}

auto nav_world::deinit(rtti::context& ctx) -> bool
{
    clear();
    return true;
}

auto nav_world::make_mesh(size_t capacity) const -> std::unique_ptr<dtNavMesh, void (*)(dtNavMesh*)>
{
    std::unique_ptr<dtNavMesh, void (*)(dtNavMesh*)> mesh(dtAllocNavMesh(), &free_navmesh);
    if(!mesh)
    {
        return mesh;
    }
    dtNavMeshParams params{};
    params.orig[0] = 0.0f;
    params.orig[1] = 0.0f;
    params.orig[2] = 0.0f;
    params.tileWidth = tile_size_;
    params.tileHeight = tile_size_;
    params.maxTiles = int(capacity);
    params.maxPolys = int(1u << DT_POLY_BITS);
    if(dtStatusFailed(mesh->init(&params)))
    {
        mesh.reset();
    }
    return mesh;
}

void nav_world::configure(const std::vector<nav_agent_type>& agent_types, float tile_size)
{
    const float size = tile_size > 0.0f ? tile_size : NAV_DEFAULT_TILE_SIZE;
    if(!meshes_.empty() && agent_types == agent_types_ && size == tile_size_)
    {
        return;
    }
    clear();
    for(auto& slot : meshes_)
    {
        slot->mesh.reset();
    }
    meshes_.clear();
    agent_types_ = agent_types;
    tile_size_ = size;
    for(size_t i = 0; i < agent_types_.size(); ++i)
    {
        auto slot = std::make_unique<mesh_slot>();
        slot->capacity = nav_initial_tile_capacity;
        slot->mesh = make_mesh(slot->capacity);
        meshes_.push_back(std::move(slot));
    }
    poly_indexes_.assign(agent_types_.size(), nullptr);
    poly_index_overlay_revisions_.assign(agent_types_.size(), 0);
    ++revision_;
    mesh_epoch_ = next_nav_mesh_epoch();
}

auto nav_world::get_agent_types() const -> const std::vector<nav_agent_type>&
{
    return agent_types_;
}

auto nav_world::get_tile_size() const -> float
{
    return tile_size_;
}

void nav_world::remove_from_mesh(mesh_slot& slot, const nav_tile_coord& coord)
{
    const auto ref = slot.refs.find(coord);
    if(ref == slot.refs.end())
    {
        return;
    }
    if(slot.mesh)
    {
        slot.mesh->removeTile(ref->second, nullptr, nullptr);
    }
    slot.refs.erase(ref);
}

auto nav_world::add_to_mesh(mesh_slot& slot, nav_world_tile& tile) -> bool
{
    if(!slot.mesh)
    {
        return false;
    }
    dtMeshHeader header{};
    std::memcpy(&header, tile.data.data(), sizeof(header));
    const nav_tile_coord coord{header.x, header.y};
    dtTileRef ref = 0;
    const dtStatus status = slot.mesh->addTile(tile.data.data(), int(tile.data.size()), 0, 0, &ref);
    if(dtStatusSucceed(status))
    {
        slot.refs[coord] = ref;
        apply_link_states(slot, coord, 0);
        return true;
    }
    // A full mesh grows, taking every tile of the slot along, this one included.
    return dtStatusDetail(status, DT_OUT_OF_MEMORY) && grow(slot) && slot.refs.count(coord) != 0;
}

auto nav_world::grow(mesh_slot& slot) -> bool
{
    auto bigger = make_mesh(slot.capacity * 2);
    if(!bigger)
    {
        return false;
    }
    // The tiles move to the larger mesh; Detour links them again as they go in.
    slot.mesh.reset();
    slot.refs.clear();
    slot.mesh = std::move(bigger);
    slot.capacity *= 2;
    mesh_epoch_ = next_nav_mesh_epoch();
    for(auto& [coord, tile] : slot.tiles)
    {
        dtTileRef ref = 0;
        if(dtStatusSucceed(slot.mesh->addTile(tile.data.data(), int(tile.data.size()), 0, 0, &ref)))
        {
            slot.refs[coord] = ref;
            apply_link_states(slot, coord, 0);
        }
    }
    return true;
}

auto nav_world::apply_link_states(mesh_slot& slot, const nav_tile_coord& coord, uint32_t only) -> bool
{
    const auto ref = slot.refs.find(coord);
    if(!slot.mesh || ref == slot.refs.end())
    {
        return false;
    }
    const dtMeshTile* tile = slot.mesh->getTileByRef(ref->second);
    if(tile == nullptr || tile->header == nullptr || tile->header->offMeshConCount == 0)
    {
        return false;
    }
    bool changed = false;
    const dtPolyRef base = slot.mesh->getPolyRefBase(tile);
    for(int i = 0; i < tile->header->offMeshConCount; ++i)
    {
        const dtOffMeshConnection& link = tile->offMeshCons[i];
        if(link.userId == 0 || (only != 0 && link.userId != only))
        {
            continue;
        }
        const dtPoly& poly = tile->polys[link.poly];
        const bool enabled = disabled_links_.count(link.userId) == 0;
        const auto flags = uint16_t(enabled ? poly.flags | NAV_POLY_FLAG_WALK : poly.flags & ~NAV_POLY_FLAG_WALK);
        if(flags != poly.flags)
        {
            slot.mesh->setPolyFlags(base | dtPolyRef(link.poly), flags);
            changed = true;
        }
    }
    return changed;
}

void nav_world::set_link_enabled(uint32_t id, bool enabled)
{
    if(id == 0 || enabled == (disabled_links_.count(id) == 0))
    {
        return;
    }
    if(enabled)
    {
        disabled_links_.erase(id);
    }
    else
    {
        disabled_links_.insert(id);
    }
    bool changed = false;
    for(auto& slot : meshes_)
    {
        for(const auto& [coord, ref] : slot->refs)
        {
            changed = apply_link_states(*slot, coord, id) || changed;
        }
    }
    if(changed)
    {
        // Paths and islands across the link are not what they were.
        ++revision_;
    }
}

auto nav_world::is_link_enabled(uint32_t id) const -> bool
{
    return disabled_links_.count(id) == 0;
}

auto nav_world::set_tile(uint32_t agent_type,
                         const nav_tile_coord& coord,
                         uint64_t owner,
                         std::vector<uint8_t> data,
                         uint64_t source_hash,
                         std::shared_ptr<const std::vector<uint8_t>> voxel_cache,
                         std::shared_ptr<const nav_tile_graph> graph) -> nav_tile_commit
{
    if(agent_type >= meshes_.size())
    {
        return nav_tile_commit::rejected;
    }
    auto& slot = *meshes_[agent_type];
    const auto existing = slot.tiles.find(coord);
    const auto is_refused_here = [&](const nav_tile_conflict& conflict)
    {
        return conflict.agent_type == agent_type && conflict.coord == coord && conflict.refused == owner;
    };
    if(existing != slot.tiles.end() && existing->second.owner != owner)
    {
        // Nothing walkable of this owner's is there: it asks for nothing the holder has.
        if(data.empty())
        {
            conflicts_.erase(std::remove_if(conflicts_.begin(), conflicts_.end(), is_refused_here), conflicts_.end());
            return nav_tile_commit::removed;
        }
        if(std::none_of(conflicts_.begin(), conflicts_.end(), is_refused_here))
        {
            conflicts_.push_back({agent_type, coord, existing->second.owner, owner});
        }
        return nav_tile_commit::conflict;
    }
    conflicts_.erase(std::remove_if(conflicts_.begin(), conflicts_.end(), is_refused_here), conflicts_.end());
    if(data.empty())
    {
        if(existing != slot.tiles.end())
        {
            remove_from_mesh(slot, coord);
            slot.tiles.erase(existing);
            ++revision_;
        }
        return nav_tile_commit::removed;
    }
    if(!is_tile_data_at(data, coord))
    {
        return nav_tile_commit::rejected;
    }
    if(existing != slot.tiles.end())
    {
        remove_from_mesh(slot, coord);
        slot.tiles.erase(existing);
    }
    nav_world_tile tile;
    tile.owner = owner;
    tile.source_hash = source_hash;
    tile.data = std::move(data);
    tile.voxel_cache = std::move(voxel_cache);
    tile.graph = std::move(graph);
    auto& placed = slot.tiles[coord];
    placed = std::move(tile);
    ++revision_;
    if(!add_to_mesh(slot, placed))
    {
        slot.tiles.erase(coord);
        return nav_tile_commit::rejected;
    }
    return nav_tile_commit::added;
}

auto nav_world::remove_tile(uint32_t agent_type, const nav_tile_coord& coord, uint64_t owner) -> bool
{
    if(agent_type >= meshes_.size())
    {
        return false;
    }
    auto& slot = *meshes_[agent_type];
    const auto existing = slot.tiles.find(coord);
    if(existing == slot.tiles.end() || existing->second.owner != owner)
    {
        return false;
    }
    remove_from_mesh(slot, coord);
    slot.tiles.erase(existing);
    conflicts_.erase(std::remove_if(conflicts_.begin(),
                                    conflicts_.end(),
                                    [&](const nav_tile_conflict& conflict)
                                    {
                                        return conflict.agent_type == agent_type && conflict.coord == coord &&
                                               conflict.holder == owner;
                                    }),
                     conflicts_.end());
    ++revision_;
    return true;
}

auto nav_world::remove_owner(uint64_t owner) -> size_t
{
    scheduler_->cancel_owner(owner);
    size_t removed = 0;
    for(auto& slot : meshes_)
    {
        for(auto it = slot->tiles.begin(); it != slot->tiles.end();)
        {
            if(it->second.owner != owner)
            {
                ++it;
                continue;
            }
            remove_from_mesh(*slot, it->first);
            it = slot->tiles.erase(it);
            ++removed;
        }
    }
    conflicts_.erase(std::remove_if(conflicts_.begin(),
                                    conflicts_.end(),
                                    [&](const nav_tile_conflict& conflict)
                                    {
                                        return conflict.holder == owner || conflict.refused == owner;
                                    }),
                     conflicts_.end());
    if(removed > 0)
    {
        ++revision_;
    }
    return removed;
}

void nav_world::clear()
{
    scheduler_->cancel_all();
    for(auto& slot : meshes_)
    {
        for(auto& [coord, ref] : slot->refs)
        {
            if(slot->mesh)
            {
                slot->mesh->removeTile(ref, nullptr, nullptr);
            }
        }
        slot->refs.clear();
        slot->tiles.clear();
    }
    conflicts_.clear();
    ++revision_;
}

auto nav_world::find_tile(uint32_t agent_type, const nav_tile_coord& coord) const -> const nav_world_tile*
{
    if(agent_type >= meshes_.size())
    {
        return nullptr;
    }
    const auto& tiles = meshes_[agent_type]->tiles;
    const auto found = tiles.find(coord);
    return found != tiles.end() ? &found->second : nullptr;
}

auto nav_world::get_tiles(uint32_t agent_type) const -> const std::unordered_map<nav_tile_coord, nav_world_tile>&
{
    static const std::unordered_map<nav_tile_coord, nav_world_tile> none;
    return agent_type < meshes_.size() ? meshes_[agent_type]->tiles : none;
}

auto nav_world::get_navmesh(uint32_t agent_type) const -> const dtNavMesh*
{
    return agent_type < meshes_.size() ? meshes_[agent_type]->mesh.get() : nullptr;
}

auto nav_world::get_conflicts() const -> const std::vector<nav_tile_conflict>&
{
    return conflicts_;
}

void nav_world::clear_conflicts()
{
    conflicts_.clear();
}

auto nav_world::find_owner_tiles_gone(uint64_t owner,
                                      const std::function<bool(uint32_t agent_type, const nav_tile_coord& coord)>& is_kept) const
    -> std::vector<std::pair<uint32_t, nav_tile_coord>>
{
    std::vector<std::pair<uint32_t, nav_tile_coord>> gone;
    for(uint32_t agent_type = 0; agent_type < uint32_t(get_agent_types().size()); ++agent_type)
    {
        for(const auto& [coord, tile] : get_tiles(agent_type))
        {
            if(tile.owner == owner && !is_kept(agent_type, coord))
            {
                gone.emplace_back(agent_type, coord);
            }
        }
    }
    return gone;
}

void nav_world::forget_refused(uint64_t owner,
                               const std::function<bool(uint32_t agent_type, const nav_tile_coord& coord)>& is_wanted)
{
    conflicts_.erase(std::remove_if(conflicts_.begin(),
                                    conflicts_.end(),
                                    [&](const nav_tile_conflict& conflict)
                                    {
                                        return conflict.refused == owner && !is_wanted(conflict.agent_type, conflict.coord);
                                    }),
                     conflicts_.end());
}

auto nav_world::get_revision() const -> uint64_t
{
    return revision_;
}

auto nav_world::get_mesh_epoch() const -> uint64_t
{
    return mesh_epoch_;
}

auto nav_world::get_scheduler() -> nav_build_scheduler&
{
    return *scheduler_;
}

void nav_world::set_scheduler_settings(const nav_scheduler_settings& settings)
{
    scheduler_->cancel_all();
    scheduler_ = std::make_unique<nav_build_scheduler>(settings);
}

auto nav_world::is_own_thread() const -> bool
{
    return std::this_thread::get_id() == own_thread_;
}

void nav_world::set_area_costs(std::vector<float> costs)
{
    for(auto& cost : costs)
    {
        cost = std::isfinite(cost) ? std::max(cost, 0.0f) : 1.0f;
    }
    area_costs_ = std::move(costs);
}

auto nav_world::get_area_cost(uint8_t area) const -> float
{
    return area < area_costs_.size() ? area_costs_[area] : 1.0f;
}

void nav_world::set_path_search_budget(uint32_t polygons)
{
    path_search_budget_ = std::clamp<uint32_t>(polygons, nav_min_search_budget, nav_max_search_budget);
}

auto nav_world::get_path_search_budget() const -> uint32_t
{
    return path_search_budget_;
}

void nav_world::set_cost_overlay(uint64_t owner, const nav_area_mark& mark, uint32_t agent_types)
{
    auto& overlay = overlays_[owner];
    overlay.mark = std::make_unique<nav_area_mark>(mark);
    overlay.agent_types = agent_types;
    ++overlay_revision_;
}

void nav_world::remove_cost_overlay(uint64_t owner)
{
    if(overlays_.erase(owner) != 0)
    {
        ++overlay_revision_;
    }
}

void nav_world::clear_cost_overlays()
{
    if(!overlays_.empty())
    {
        overlays_.clear();
        ++overlay_revision_;
    }
}

auto nav_world::get_cost_overlay_count() const -> size_t
{
    return overlays_.size();
}

auto nav_world::get_poly_index(uint32_t agent_type) const -> std::shared_ptr<const nav_poly_index>
{
    if(agent_type >= meshes_.size() || !meshes_[agent_type]->mesh)
    {
        return nullptr;
    }
    auto& index = poly_indexes_[agent_type];
    const bool is_current = index && index->get_epoch() == mesh_epoch_ && index->get_revision() == revision_ &&
                            poly_index_overlay_revisions_[agent_type] == overlay_revision_;
    if(is_current)
    {
        return index;
    }
    if(!is_own_thread())
    {
        // Tables behind the mesh could put a polygon on the wrong island: the query searches without them.
        return nullptr;
    }
    std::vector<const nav_area_mark*> marks;
    std::set<uint64_t> owners;
    for(const auto& [owner, overlay] : overlays_)
    {
        owners.insert(owner);
    }
    // In the owners' order, so the same overlays give the same tables.
    for(const auto owner : owners)
    {
        const auto& overlay = overlays_.at(owner);
        if(agent_type < 32 && (overlay.agent_types & (1u << agent_type)) != 0)
        {
            marks.push_back(overlay.mark.get());
        }
    }
    // While the mesh is the one the last tables were made over, they lend theirs: only the overlays are made again.
    index = nav_poly_index::make(*meshes_[agent_type]->mesh, mesh_epoch_, revision_, marks, index.get());
    poly_index_overlay_revisions_[agent_type] = overlay_revision_;
    return index;
}

auto nav_world::request_path(const math::vec3& from, const math::vec3& to, const nav_query_filter& filter)
    -> std::shared_ptr<nav_path_request>
{
    auto request = std::make_shared<nav_path_request>(from, to, filter);
    requests_->pending.enqueue(request);
    return request;
}

auto nav_world::get_pending_request_count() const -> size_t
{
    return requests_->pending.size_approx();
}

void nav_world::answer_requests(size_t max)
{
    if(max == 0 || requests_->pending.size_approx() == 0)
    {
        return;
    }
    std::vector<std::shared_ptr<nav_path_request>> taken(max);
    taken.resize(requests_->pending.try_dequeue_bulk(taken.begin(), max));
    taken.erase(std::remove_if(taken.begin(),
                               taken.end(),
                               [](const std::shared_ptr<nav_path_request>& request)
                               {
                                   return request->is_cancelled();
                               }),
                taken.end());
    if(taken.empty())
    {
        return;
    }
    // The tables are made here, on the world's own thread, before the loop reads them.
    for(const auto& request : taken)
    {
        get_poly_index(request->get_agent_type());
    }
    poolstl::for_each_par_if(taken.size() > 1,
                             taken.begin(),
                             taken.end(),
                             [this](const std::shared_ptr<nav_path_request>& request)
                             {
                                 const nav_read_scope scope;
                                 request->answer(*this);
                             });
}

auto nav_world::sync(const nav_sync_budget& budget) -> size_t
{
    assert(nav_read_scope::get_open_count() == 0 && "Navigation tiles change while another thread queries them.");
    scheduler_->run_budget(budget.build_time);
    std::vector<nav_build_result> finished;
    scheduler_->take_finished(budget.max_tiles, finished);
    size_t swapped = 0;
    for(auto& result : finished)
    {
        on_tile_built(result);
        auto& output = result.output;
        if(!output.error.empty())
        {
            APPLOG_WARNING("Navigation tile ({}, {}) of agent type {} was not built. {}",
                           output.coord.x,
                           output.coord.z,
                           result.agent_type,
                           output.error);
            continue;
        }
        const auto commit = set_tile(result.agent_type,
                                     output.coord,
                                     result.owner,
                                     std::move(output.data),
                                     result.source_hash,
                                     std::move(output.voxel_cache),
                                     std::move(output.graph));
        swapped += commit == nav_tile_commit::added || commit == nav_tile_commit::removed ? 1 : 0;
    }
    answer_requests(budget.max_requests);
    return swapped;
}

void get_nav_tile_triangles(const nav_world& world,
                            uint32_t agent_type,
                            const nav_tile_coord& coord,
                            float lift,
                            std::vector<nav_area_triangles>& out,
                            const nav_poly_index* index,
                            bool by_island)
{
    const dtNavMesh* mesh = world.get_navmesh(agent_type);
    if(mesh == nullptr)
    {
        return;
    }
    const dtMeshTile* tile = mesh->getTileAt(coord.x, coord.z, 0);
    if(tile == nullptr || tile->header == nullptr)
    {
        return;
    }
    const auto find_group = [&](uint8_t area, uint32_t island) -> nav_area_triangles&
    {
        for(auto& group : out)
        {
            if(group.area == area && group.island == island)
            {
                return group;
            }
        }
        out.push_back({area, island, {}, {}});
        return out.back();
    };
    const dtPolyRef base = mesh->getPolyRefBase(tile);
    for(int p = 0; p < tile->header->polyCount; ++p)
    {
        const dtPoly& poly = tile->polys[p];
        if(poly.getType() == DT_POLYTYPE_OFFMESH_CONNECTION || tile->detailMeshes == nullptr)
        {
            continue;
        }
        const dtPolyRef ref = base | dtPolyRef(p);
        uint8_t area = from_recast_area(poly.getArea());
        uint32_t island = 0;
        if(index != nullptr && by_island)
        {
            area = 0;
            island = index->find_island(ref);
        }
        else if(index != nullptr)
        {
            area = index->get_area(ref, poly.getArea());
        }
        auto& group = find_group(area, island);
        const dtPolyDetail& detail = tile->detailMeshes[p];
        for(int t = 0; t < int(detail.triCount); ++t)
        {
            const unsigned char* tri = &tile->detailTris[(detail.triBase + unsigned(t)) * 4];
            for(int k = 0; k < 3; ++k)
            {
                const float* v = tri[k] < poly.vertCount
                                     ? &tile->verts[poly.verts[tri[k]] * 3]
                                     : &tile->detailVerts[(detail.vertBase + unsigned(tri[k] - poly.vertCount)) * 3];
                group.indices.push_back(uint32_t(group.vertices.size()));
                group.vertices.emplace_back(v[0], v[1] + lift, v[2]);
            }
        }
    }
}

} // namespace unravel
