#pragma once

#include <engine/engine_export.h>

#include <math/math.h>

#include <cstdint>
#include <utility>
#include <vector>

namespace unravel
{
class destructible;

/**
 * @brief The share of damage, or of a blast's push, that reaches @p distance meters from its point: all of it within
 *        @p full_radius, fading to nothing at @p radius.
 */
auto get_reach_weight(float distance, float radius, float full_radius) -> float;

/**
 * @struct destruction_damage
 * @brief Damage at a point of a destructible, in the object's own space (unscaled).
 *
 * An impulse spreads over the bonds it reaches by their area, so a wide hit takes less off each bond than a narrow one.
 * An impulse per area (an explosion's) takes that much off every bond it reaches, less with distance.
 */
struct destruction_damage
{
    /// Where the damage lands, in the object's own space.
    math::vec3 point{0.0f};
    /// Newton seconds, or newton seconds per square meter with per_area.
    float amount{0.0f};
    /// Bonds whose middle lies within this distance are reached, less with distance. 0 reaches only the bonds of the
    /// piece that was hit. Distances are measured at scale: in meters for an object placed at @p scale.
    float radius{0.0f};
    /// Bonds whose middle lies within this distance take the full damage; it fades to nothing at radius.
    float full_radius{0.0f};
    /// Whether amount is an impulse per area.
    bool per_area{false};
    /// How the object's own space is scaled where it stands, so a thin wall's depth counts as thin. Each axis at least
    /// 0, the sign left out.
    math::vec3 scale{1.0f};
    /// The piece that was hit, when it is known.
    std::uint32_t piece{UINT32_MAX};
    /// For damage that reaches out from a point with no piece hit: the point in each island's own space, by island,
    /// as the parts that broke off moved away. Without it, every island takes the damage at point.
    const std::vector<math::vec3>* island_points{nullptr};
};

/**
 * @struct destruction_island
 * @brief Pieces of a destructible that still hang together and move as one body.
 */
struct destruction_island
{
    /// The pieces, by index into destructible::pieces.
    std::vector<std::uint32_t> pieces;
    /// Held where the object stands: the island moves with the object, not by physics.
    bool anchored{false};
    /// The island lost every piece to other islands or was cleared away: it has no body and draws nothing.
    bool removed{false};
    /// The island this one broke off, or UINT32_MAX for the first.
    std::uint32_t parent{UINT32_MAX};
    /// Counts changes to pieces, so a backend knows to build the island's shapes again.
    std::uint32_t version{0};
    /// Cubic meters of the pieces, in the object's own space.
    float volume{0.0f};
    /// Where the pieces' mass is centred, in the object's own space.
    math::vec3 center_of_mass{0.0f};
};

/**
 * @class destruction_graph
 * @brief The bonds of a destructible and how much more each one takes, and the islands the pieces fall into as bonds
 * break. It knows nothing of bodies: a physics backend makes one body per island.
 */
class ENGINE_EXPORT destruction_graph
{
public:
    static constexpr std::uint32_t npos = UINT32_MAX;

    /**
     * @brief Makes the object whole: every bond takes @p strength (newton seconds per square meter) before it breaks,
     *        and all pieces are one island, held where it stands when @p anchored.
     * @param anchored_pieces Per piece, whether it holds an anchored object where it stands. Ignored when @p anchored
     *        is false; empty holds none.
     */
    void reset(const destructible& asset, float strength, bool anchored, std::vector<std::uint8_t> anchored_pieces);

    /// Whether reset made the graph for an asset.
    auto is_ready() const noexcept -> bool;

    /**
     * @brief Takes damage off the bonds it reaches, their faces measured at the damage's scale.
     * @return Whether a bond broke.
     */
    auto apply_damage(const destructible& asset, const destruction_damage& damage) -> bool;

    /// Breaks every bond. Returns whether one broke.
    auto break_all() -> bool;
    /// Breaks the bonds @p bonds, as indices into the asset's bonds. Returns whether one broke.
    auto break_bonds(const destructible& asset, const std::vector<std::uint32_t>& bonds) -> bool;
    /**
     * @brief Finds the bonds of held islands that carry more weight than their face takes. Each piece's weight flows
     *        to the held pieces along the bonds that lead closest to them, shared evenly where several do, so a beam
     *        carries what rests on it and a column what stands on it.
     * @param piece_weights Newtons each piece weighs.
     * @param scale The object's scale, which the bonds' faces are measured at.
     * @param strength Pascals a bond's face carries before it breaks.
     * @return The overloaded bonds, by index.
     */
    auto find_overloaded_bonds(const destructible& asset,
                               const std::vector<float>& piece_weights,
                               const math::vec3& scale,
                               float strength) const -> std::vector<std::uint32_t>;

    /**
     * @brief Splits the islands that lost bonds into the parts that still hang together. An anchored island keeps the
     *        parts that hold an anchored piece; any other keeps its heaviest part. Each other part becomes a new island.
     * @return The new islands, by index.
     */
    auto split(const destructible& asset) -> std::vector<std::uint32_t>;

    /// Clears an island away: it keeps its pieces for drawing, and is marked removed.
    void remove_island(std::uint32_t island);

    auto get_islands() const noexcept -> const std::vector<destruction_island>&;
    auto get_islands() noexcept -> std::vector<destruction_island>&;
    /// The island a piece belongs to.
    auto get_island_of(std::uint32_t piece) const -> std::uint32_t;
    /// Whether a piece holds an anchored object where it stands.
    auto is_anchored_piece(std::uint32_t piece) const -> bool;
    /// What a bond still takes before it breaks, in newton seconds per square meter; 0 once broken.
    auto get_bond_health(std::uint32_t bond) const -> float;
    auto is_bond_broken(std::uint32_t bond) const -> bool;
    auto get_broken_bond_count() const noexcept -> std::uint32_t;
    auto get_bond_count() const noexcept -> std::uint32_t;
    /// What every bond takes when whole.
    auto get_strength() const noexcept -> float;
    /// Whether no bond has broken.
    auto is_intact() const noexcept -> bool;

private:
    void break_bond(const destructible& asset, std::uint32_t bond);
    void mark_dirty(std::uint32_t island);
    void refresh_island(const destructible& asset, destruction_island& island) const;
    /// The bonds damage reaches, into @p reached with their share: with a known piece, every bond of its island within
    /// @p radius of the point and every bond of the piece itself; without one, every bond within @p radius of the point
    /// in its island's own space.
    void collect_reached(const destructible& asset,
                         const destruction_damage& damage,
                         float radius,
                         float full_radius,
                         std::vector<std::pair<std::uint32_t, float>>& reached) const;

    std::vector<float> health_;
    std::vector<std::uint8_t> broken_;
    std::vector<std::uint8_t> anchored_;
    std::vector<std::uint32_t> piece_island_;
    std::vector<destruction_island> islands_;
    std::vector<std::uint32_t> dirty_islands_;
    std::vector<std::uint8_t> is_dirty_;
    std::uint32_t broken_count_{0};
    float strength_{0.0f};
    bool ready_{false};
};

} // namespace unravel
