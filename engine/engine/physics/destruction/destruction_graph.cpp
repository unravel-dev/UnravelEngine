#include "destruction_graph.h"

#include "destructible.h"

#include <algorithm>
#include <cmath>

namespace unravel
{
// Named, not anonymous: the unity build joins sources and their anonymous namespaces.
namespace destruction_graph_detail
{
/// The share of an impact the struck piece's own bonds always take, however far their middles are from the point: a
/// large piece hit near its edge still loosens.
constexpr float struck_piece_weight = 0.5f;

auto is_valid_piece(const destructible& asset, std::uint32_t piece) -> bool
{
    return piece < asset.pieces.size();
}

} // namespace destruction_graph_detail

auto get_reach_weight(float distance, float radius, float full_radius) -> float
{
    if(!(distance < radius))
    {
        return 0.0f;
    }
    if(distance <= full_radius)
    {
        return 1.0f;
    }
    return 1.0f - (distance - full_radius) / (radius - full_radius);
}

void destruction_graph::reset(const destructible& asset,
                              float strength,
                              bool anchored,
                              std::vector<std::uint8_t> anchored_pieces)
{
    const auto piece_count = static_cast<std::uint32_t>(asset.pieces.size());
    strength_ = std::max(strength, 0.0f);
    health_.assign(asset.bonds.size(), strength_);
    broken_.assign(asset.bonds.size(), 0);
    anchored_ = anchored ? std::move(anchored_pieces) : std::vector<std::uint8_t>{};
    anchored_.resize(piece_count, 0);
    piece_island_.assign(piece_count, 0);
    broken_count_ = 0;
    dirty_islands_.clear();
    is_dirty_.assign(1, 0);

    islands_.assign(1, {});
    auto& whole = islands_.front();
    whole.anchored = anchored;
    whole.pieces.resize(piece_count);
    for(std::uint32_t p = 0; p < piece_count; ++p)
    {
        whole.pieces[p] = p;
    }
    refresh_island(asset, whole);
    ready_ = true;
}

auto destruction_graph::is_ready() const noexcept -> bool
{
    return ready_;
}

auto destruction_graph::apply_damage(const destructible& asset, const destruction_damage& damage) -> bool
{
    using namespace destruction_graph_detail;
    if(!ready_ || !(damage.amount > 0.0f) || !std::isfinite(damage.amount))
    {
        return false;
    }

    // The bonds reached, with how much of the damage each takes.
    thread_local std::vector<std::pair<std::uint32_t, float>> reached;
    reached.clear();
    const float radius = std::isfinite(damage.radius) ? std::max(damage.radius, 0.0f) : 0.0f;
    const float full_radius = std::isfinite(damage.full_radius) ? std::clamp(damage.full_radius, 0.0f, radius) : 0.0f;
    const bool has_piece = is_valid_piece(asset, damage.piece);
    if(radius > 0.0f)
    {
        collect_reached(asset, damage, radius, full_radius, reached);
    }
    else if(has_piece)
    {
        const auto& piece = asset.pieces[damage.piece];
        for(std::uint32_t k = 0; k < piece.bond_count; ++k)
        {
            const std::uint32_t b = asset.piece_bonds[piece.first_bond + k];
            if(broken_[b] == 0)
            {
                reached.emplace_back(b, 1.0f);
            }
        }
    }
    if(reached.empty())
    {
        return false;
    }

    // An impulse spreads over the reached area; an impulse per area takes its value off each bond.
    float per_area = damage.amount;
    if(!damage.per_area)
    {
        float weighted_area = 0.0f;
        for(const auto& [b, weight] : reached)
        {
            weighted_area += weight * asset.bonds[b].get_area_at(damage.scale);
        }
        if(!(weighted_area > 0.0f))
        {
            return false;
        }
        per_area = damage.amount / weighted_area;
    }

    bool has_broken = false;
    for(const auto& [b, weight] : reached)
    {
        health_[b] -= per_area * weight;
        if(health_[b] <= 0.0f)
        {
            break_bond(asset, b);
            has_broken = true;
        }
    }
    return has_broken;
}

void destruction_graph::collect_reached(const destructible& asset,
                                        const destruction_damage& damage,
                                        float radius,
                                        float full_radius,
                                        std::vector<std::pair<std::uint32_t, float>>& reached) const
{
    using namespace destruction_graph_detail;
    const bool has_piece = is_valid_piece(asset, damage.piece);
    const std::uint32_t struck_island = has_piece ? piece_island_[damage.piece] : npos;
    const auto* points = damage.island_points;
    for(std::uint32_t b = 0; b < asset.bonds.size(); ++b)
    {
        const auto& bond = asset.bonds[b];
        const std::uint32_t island = piece_island_[bond.a];
        // A hit on a piece stays in its part: the point is in that part's own space.
        if(broken_[b] != 0 || islands_[island].removed || (has_piece && island != struck_island))
        {
            continue;
        }
        const math::vec3& point = !has_piece && points != nullptr && island < points->size() ? (*points)[island]
                                                                                             : damage.point;
        float weight = get_reach_weight(math::length((bond.centroid - point) * damage.scale), radius, full_radius);
        if(has_piece && (bond.a == damage.piece || bond.b == damage.piece))
        {
            weight = std::max(weight, struck_piece_weight);
        }
        if(weight > 0.0f)
        {
            reached.emplace_back(b, weight);
        }
    }
}

auto destruction_graph::break_all() -> bool
{
    if(!ready_)
    {
        return false;
    }
    bool has_broken = false;
    for(std::uint32_t b = 0; b < broken_.size(); ++b)
    {
        if(broken_[b] == 0)
        {
            broken_[b] = 1;
            health_[b] = 0.0f;
            ++broken_count_;
            has_broken = true;
        }
    }
    if(has_broken)
    {
        for(std::uint32_t i = 0; i < islands_.size(); ++i)
        {
            if(!islands_[i].removed)
            {
                mark_dirty(i);
            }
        }
    }
    return has_broken;
}

auto destruction_graph::split(const destructible& asset) -> std::vector<std::uint32_t>
{
    std::vector<std::uint32_t> made;
    if(!ready_)
    {
        return made;
    }

    // Per piece, the part of its island it falls into while the island is walked.
    std::vector<std::uint32_t> part_of(asset.pieces.size(), npos);
    std::vector<std::uint32_t> queue;
    auto dirty = std::move(dirty_islands_);
    dirty_islands_.clear();
    for(const std::uint32_t island_index : dirty)
    {
        is_dirty_[island_index] = 0;
        if(islands_[island_index].removed)
        {
            continue;
        }
        const auto pieces = islands_[island_index].pieces;

        // Parts: breadth first over the bonds that hold.
        std::vector<std::vector<std::uint32_t>> parts;
        for(const std::uint32_t start : pieces)
        {
            if(part_of[start] != npos)
            {
                continue;
            }
            const auto part = static_cast<std::uint32_t>(parts.size());
            auto& members = parts.emplace_back();
            queue.assign(1, start);
            part_of[start] = part;
            while(!queue.empty())
            {
                const std::uint32_t piece = queue.back();
                queue.pop_back();
                members.push_back(piece);
                const auto& item = asset.pieces[piece];
                for(std::uint32_t k = 0; k < item.bond_count; ++k)
                {
                    const std::uint32_t b = asset.piece_bonds[item.first_bond + k];
                    if(broken_[b] != 0)
                    {
                        continue;
                    }
                    const auto& bond = asset.bonds[b];
                    const std::uint32_t other = bond.a == piece ? bond.b : bond.a;
                    if(part_of[other] == npos && piece_island_[other] == island_index)
                    {
                        part_of[other] = part;
                        queue.push_back(other);
                    }
                }
            }
        }
        for(const std::uint32_t piece : pieces)
        {
            part_of[piece] = npos;
        }
        if(parts.size() < 2)
        {
            continue;
        }

        // The parts that stay: those that hold an anchored piece, or the heaviest.
        std::vector<std::uint8_t> stays(parts.size(), 0);
        if(islands_[island_index].anchored)
        {
            for(std::size_t part = 0; part < parts.size(); ++part)
            {
                stays[part] = std::any_of(parts[part].begin(),
                                          parts[part].end(),
                                          [&](std::uint32_t piece)
                                          {
                                              return anchored_[piece] != 0;
                                          })
                                  ? 1
                                  : 0;
            }
        }
        if(std::find(stays.begin(), stays.end(), std::uint8_t(1)) == stays.end())
        {
            std::size_t heaviest = 0;
            float heaviest_volume = -1.0f;
            for(std::size_t part = 0; part < parts.size(); ++part)
            {
                float volume = 0.0f;
                for(const std::uint32_t piece : parts[part])
                {
                    volume += asset.pieces[piece].volume;
                }
                if(volume > heaviest_volume)
                {
                    heaviest_volume = volume;
                    heaviest = part;
                }
            }
            stays[heaviest] = 1;
        }

        std::vector<std::uint32_t> kept;
        for(std::size_t part = 0; part < parts.size(); ++part)
        {
            if(stays[part] != 0)
            {
                kept.insert(kept.end(), parts[part].begin(), parts[part].end());
                continue;
            }
            const auto new_index = static_cast<std::uint32_t>(islands_.size());
            destruction_island made_island;
            made_island.parent = island_index;
            made_island.pieces = std::move(parts[part]);
            std::sort(made_island.pieces.begin(), made_island.pieces.end());
            for(const std::uint32_t piece : made_island.pieces)
            {
                piece_island_[piece] = new_index;
            }
            refresh_island(asset, made_island);
            islands_.push_back(std::move(made_island));
            is_dirty_.push_back(0);
            made.push_back(new_index);
        }
        std::sort(kept.begin(), kept.end());
        auto& island = islands_[island_index];
        island.pieces = std::move(kept);
        ++island.version;
        refresh_island(asset, island);
    }
    return made;
}

void destruction_graph::remove_island(std::uint32_t island)
{
    if(island < islands_.size())
    {
        islands_[island].removed = true;
    }
}

auto destruction_graph::get_islands() const noexcept -> const std::vector<destruction_island>&
{
    return islands_;
}

auto destruction_graph::get_islands() noexcept -> std::vector<destruction_island>&
{
    return islands_;
}

auto destruction_graph::get_island_of(std::uint32_t piece) const -> std::uint32_t
{
    return piece < piece_island_.size() ? piece_island_[piece] : npos;
}

auto destruction_graph::is_anchored_piece(std::uint32_t piece) const -> bool
{
    return piece < anchored_.size() && anchored_[piece] != 0;
}

auto destruction_graph::get_bond_health(std::uint32_t bond) const -> float
{
    return bond < health_.size() ? std::max(health_[bond], 0.0f) : 0.0f;
}

auto destruction_graph::is_bond_broken(std::uint32_t bond) const -> bool
{
    return bond < broken_.size() && broken_[bond] != 0;
}

auto destruction_graph::get_broken_bond_count() const noexcept -> std::uint32_t
{
    return broken_count_;
}

auto destruction_graph::get_bond_count() const noexcept -> std::uint32_t
{
    return static_cast<std::uint32_t>(broken_.size());
}

auto destruction_graph::get_strength() const noexcept -> float
{
    return strength_;
}

auto destruction_graph::is_intact() const noexcept -> bool
{
    return broken_count_ == 0 && islands_.size() <= 1;
}

auto destruction_graph::break_bonds(const destructible& asset, const std::vector<std::uint32_t>& bonds) -> bool
{
    if(!ready_)
    {
        return false;
    }
    const auto broken_before = broken_count_;
    for(const auto bond : bonds)
    {
        if(bond < broken_.size())
        {
            break_bond(asset, bond);
        }
    }
    return broken_count_ != broken_before;
}

auto destruction_graph::find_overloaded_bonds(const destructible& asset,
                                              const std::vector<float>& piece_weights,
                                              const math::vec3& scale,
                                              float strength) const -> std::vector<std::uint32_t>
{
    std::vector<std::uint32_t> overloaded;
    const auto piece_count = static_cast<std::uint32_t>(asset.pieces.size());
    if(!ready_ || strength <= 0.0f || piece_weights.size() < piece_count)
    {
        return overloaded;
    }
    // Steps from each piece of a held island to its nearest held piece, over the bonds that still hold.
    constexpr std::uint32_t unreached = UINT32_MAX;
    std::vector<std::uint32_t> depth(piece_count, unreached);
    std::vector<std::uint32_t> order;
    order.reserve(piece_count);
    for(std::uint32_t p = 0; p < piece_count; ++p)
    {
        const auto& island = islands_[piece_island_[p]];
        if(anchored_[p] != 0 && island.anchored && !island.removed)
        {
            depth[p] = 0;
            order.push_back(p);
        }
    }
    for(std::size_t next = 0; next < order.size(); ++next)
    {
        const std::uint32_t piece = order[next];
        const auto* links = asset.get_piece_bonds(piece);
        for(std::uint32_t k = 0; k < asset.pieces[piece].bond_count; ++k)
        {
            const auto& bond = asset.bonds[links[k]];
            const std::uint32_t other = bond.a == piece ? bond.b : bond.a;
            if(broken_[links[k]] == 0 && depth[other] == unreached)
            {
                depth[other] = depth[piece] + 1;
                order.push_back(other);
            }
        }
    }
    // From the farthest pieces in: a piece passes what it carries and its own weight on to its nearer neighbours.
    std::vector<float> carried(piece_count, 0.0f);
    std::vector<float> bond_load(asset.bonds.size(), 0.0f);
    for(auto it = order.rbegin(); it != order.rend(); ++it)
    {
        const std::uint32_t piece = *it;
        if(depth[piece] == 0)
        {
            continue;
        }
        const float load = carried[piece] + piece_weights[piece];
        const auto* links = asset.get_piece_bonds(piece);
        std::uint32_t nearer = 0;
        for(std::uint32_t k = 0; k < asset.pieces[piece].bond_count; ++k)
        {
            const auto& bond = asset.bonds[links[k]];
            const std::uint32_t other = bond.a == piece ? bond.b : bond.a;
            nearer += broken_[links[k]] == 0 && depth[other] + 1 == depth[piece] ? 1 : 0;
        }
        if(nearer == 0)
        {
            continue;
        }
        const float share = load / float(nearer);
        for(std::uint32_t k = 0; k < asset.pieces[piece].bond_count; ++k)
        {
            const auto& bond = asset.bonds[links[k]];
            const std::uint32_t other = bond.a == piece ? bond.b : bond.a;
            if(broken_[links[k]] == 0 && depth[other] + 1 == depth[piece])
            {
                bond_load[links[k]] += share;
                carried[other] += share;
            }
        }
    }
    for(std::uint32_t b = 0; b < bond_load.size(); ++b)
    {
        const float area = asset.bonds[b].get_area_at(scale);
        if(bond_load[b] > 0.0f && bond_load[b] > strength * area)
        {
            overloaded.push_back(b);
        }
    }
    return overloaded;
}

void destruction_graph::break_bond(const destructible& asset, std::uint32_t bond)
{
    if(broken_[bond] != 0)
    {
        return;
    }
    broken_[bond] = 1;
    health_[bond] = 0.0f;
    ++broken_count_;
    mark_dirty(piece_island_[asset.bonds[bond].a]);
    mark_dirty(piece_island_[asset.bonds[bond].b]);
}

void destruction_graph::mark_dirty(std::uint32_t island)
{
    if(island < is_dirty_.size() && is_dirty_[island] == 0)
    {
        is_dirty_[island] = 1;
        dirty_islands_.push_back(island);
    }
}

void destruction_graph::refresh_island(const destructible& asset, destruction_island& island) const
{
    island.volume = 0.0f;
    math::vec3 weighted(0.0f);
    for(const std::uint32_t piece : island.pieces)
    {
        const auto& item = asset.pieces[piece];
        island.volume += item.volume;
        weighted += item.center_of_mass * item.volume;
    }
    island.center_of_mass = island.volume > 0.0f ? weighted / island.volume : math::vec3(0.0f);
}

} // namespace unravel
