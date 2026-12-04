#pragma once
#include <engine/engine_export.h>

#include <engine/assets/asset_handle.h>
#include <engine/ecs/components/basic_component.h>
#include <engine/foliage/foliage_placement_rule.h>
#include <engine/foliage/foliage_store.h>
#include <engine/foliage/foliage_type.h>

#include <cstdint>
#include <unordered_set>
#include <vector>

namespace unravel
{

/**
 * @brief Many plants and rocks drawn without an entity each: a palette of Foliage Types and a store of placed
 * instances (cells of 24-byte records) that the editor's foliage tools write.
 *
 * Goes on any entity: the instances are in the entity's space, so moving the entity moves them. Its placement rules
 * scatter types over the Terrain of the entity or of its nearest parent with one, by the terrain's painted layers:
 * Generated rules into the store (the editor's Generate), Around Camera rules around each view's camera, never stored.
 * Painting edits the store in edit mode only. While playing, the component draws and answers queries, and instances hidden at run time
 * (hide_instance) are kept in a per-play overlay that the end of play drops with the rest of the session.
 */
class terrain_component;

class ENGINE_EXPORT foliage_component : public component_crtp<foliage_component, owned_component>
{
public:
    /// The palette: the type each instance's type index names.
    auto get_types() const -> const std::vector<asset_handle<foliage_type>>&
    {
        return types_;
    }
    void set_types(const std::vector<asset_handle<foliage_type>>& types);

    /// The placed instances.
    auto get_store() const -> const asset_handle<foliage_store>&
    {
        return store_;
    }
    void set_store(const asset_handle<foliage_store>& store);

    /// 0 to 1: the share of the instances drawn, kept by their thinning rank, so a lower density draws exactly a part
    /// of what a higher one draws.
    auto get_density_scale() const -> float
    {
        return density_scale_;
    }
    void set_density_scale(float scale);

    /// Scales every distance the types are drawn to: their levels of detail and their Cull Screen Size go this much
    /// farther.
    auto get_distance_scale() const -> float
    {
        return distance_scale_;
    }
    void set_distance_scale(float scale);

    /// The instances cast shadows, where their types do.
    bool casts_shadows = true;
    /// Characters and bodies lay the instances over as they pass, where their types' Interaction does
    /// (get_foliage_type_interaction).
    bool bodies_bend_plants = true;
    /// The instances collide with the bodies near them while the physics runs, where their types' Collision does
    /// (get_foliage_type_collision).
    bool plants_collide = true;

    /// The rules that scatter types over the terrain: into the store (Generated) or around the camera (Around Camera).
    auto get_placement_rules() const -> const std::vector<foliage_placement_rule>&
    {
        return placement_rules_;
    }
    /// Sets the rules, each with its values in their ranges (sanitize_foliage_placement_rule).
    void set_placement_rules(const std::vector<foliage_placement_rule>& rules);
    /// Whether any rule is in @p mode.
    auto has_placement_rules(foliage_placement_mode mode) const -> bool;
    /// The fingerprint of the rules: equal for rules alike, whatever component holds them.
    auto get_placement_key() const -> uint64_t
    {
        return placement_key_;
    }

    /// Hides the instance whose id is @p id until play ends (a felled tree): the per-play overlay.
    void hide_instance(uint32_t id);
    /// Shows a hidden instance again.
    void show_instance(uint32_t id);
    /// The ids hidden at run time.
    auto get_hidden_instances() const -> const std::unordered_set<uint32_t>&
    {
        return hidden_;
    }
    /// Counts up whenever the overlay changes.
    auto get_overlay_revision() const -> uint64_t
    {
        return overlay_revision_;
    }

private:
    std::vector<asset_handle<foliage_type>> types_;
    asset_handle<foliage_store> store_;
    std::vector<foliage_placement_rule> placement_rules_;
    uint64_t placement_key_ = 0;
    float density_scale_ = 1.0f;
    float distance_scale_ = 1.0f;
    /// Run-time state, never saved: play end reloads the scene without it.
    std::unordered_set<uint32_t> hidden_;
    uint64_t overlay_revision_ = 0;
};

/**
 * @brief The Terrain a Foliage component's placement rules grow on: the one on its entity, else the one on its nearest
 * parent that has one; null when none has one.
 */
ENGINE_EXPORT auto find_foliage_terrain(const foliage_component& component) -> const terrain_component*;

} // namespace unravel
