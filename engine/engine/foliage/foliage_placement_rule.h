#pragma once
#include <engine/engine_export.h>

#include <engine/assets/asset_handle.h>
#include <engine/foliage/foliage_type.h>

#include <base/basetypes.hpp>

#include <cstdint>

namespace unravel
{

/// Where a placement rule's plants go.
enum class foliage_placement_mode : uint8_t
{
    /// The editor's Generate writes them into the Foliage component's store (foliage_flag_generated), saved with it:
    /// trees, shrubs, rocks.
    generated,
    /// They grow around each view's camera as it moves, out to the type's Max Distance, and are never stored: grass,
    /// ferns, flowers, pebbles.
    around_camera,
};

/// The densest a rule places, plants on 100 square metres.
constexpr float FOLIAGE_MAX_RULE_DENSITY = 10000.0f;
/// The highest and lowest a rule's height range reaches, metres in the terrain's space.
constexpr float FOLIAGE_RULE_HEIGHT_LIMIT = 10000.0f;

/**
 * @brief A rule that places a Foliage Type over a terrain by its painted layer, slope and height, evenly or in
 * clusters: one of a Foliage component's placement rules. The terrain is the one of the component's entity or of its
 * nearest parent with one (find_foliage_terrain). A plant's place, turn and scale come from its rule (its seed, type
 * and settings), not from the rule's place in the list, so editing one rule leaves the others' plants where they are.
 */
struct foliage_placement_rule
{
    asset_handle<foliage_type> type;
    foliage_placement_mode mode = foliage_placement_mode::generated;
    /// The terrain layer it grows on, counted from 0 in the terrain's Layers list (as Terrain Paint counts them).
    uint32_t layer = 0;
    /// It grows on the whole terrain, whatever is painted there; Layer is not read.
    bool every_layer = false;
    /// Plants on 100 square metres where the layer covers the ground fully and everything else allows it.
    float density = 1.0f;
    /// The slopes it grows on, degrees from level ground.
    frange_t slope{0.0f, 35.0f};
    /// The heights it grows between, metres in the terrain's space.
    frange_t height{-FOLIAGE_RULE_HEIGHT_LIMIT, FOLIAGE_RULE_HEIGHT_LIMIT};
    /// Metres across the clusters it grows in; 0 spreads it evenly. Rules with the same Seed and Cluster Size share
    /// their clusters: a lower cover keeps the heart of a higher one's, so a forest's saplings and dead wood can grow
    /// in its groves and its fringe.
    float cluster_size = 0.0f;
    /// The share of the ground its clusters cover, 0 to 1.
    float cluster_cover = 0.5f;
    /// It grows on the ground its clusters leave bare instead of in them. With another rule's Seed, Cluster Size and
    /// Cluster Cover it grows exactly where that rule does not (meadow grass that stays out of a forest); a lower
    /// cover lets it reach into the other rule's fringe, a higher one leaves a bare ring between them.
    bool outside_clusters = false;
    /// Varies where it grows: two rules alike but for their seed grow apart. Rules with the same seed and Cluster
    /// Size share their clusters; a rule given a seed of its own lays clusters of its own.
    uint32_t seed = 0;
};

/// @p rule with its values in their ranges: densities and sizes not below 0, the cover in 0 to 1, slopes in 0 to 90
/// degrees and heights within FOLIAGE_RULE_HEIGHT_LIMIT, each range's bounds in order.
ENGINE_EXPORT auto sanitize_foliage_placement_rule(foliage_placement_rule rule) -> foliage_placement_rule;

} // namespace unravel
