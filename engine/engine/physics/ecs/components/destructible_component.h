#pragma once

#include <engine/engine_export.h>

#include <engine/assets/asset_handle.h>
#include <engine/ecs/components/basic_component.h>
#include <engine/layers/layer_mask.h>
#include <engine/physics/destruction/destructible.h>
#include <engine/physics/destruction/destructible_runtime.h>
#include <engine/physics/physics_material.h>
#include <math/math.h>

#include <bitset>
#include <cstdint>
#include <memory>
#include <vector>

namespace unravel
{
struct prefab;

/**
 * @enum destructible_anchors
 * @brief What holds a destructible where it stands. Persisted by value: new values go last.
 */
enum class destructible_anchors : std::uint8_t
{
    /// Nothing: the whole object is one body that falls and tumbles until it breaks (a vase, a crate).
    none = 0,
    /// The pieces at the bottom of the object hold, so a wall stands until what holds it up is broken.
    bottom = 1,
    /// The pieces that touch static colliders hold, so a beam stays between the walls it rests on.
    static_contact = 2,
};

/**
 * @struct destructible_damage_request
 * @brief Damage waiting for the next physics step, in world space.
 */
struct destructible_damage_request
{
    math::vec3 point{0.0f};
    /// Newton seconds, or newton seconds per square meter with per_area.
    float amount{0.0f};
    /// Meters; 0 reaches the bonds of the piece that was hit, or of the piece nearest the point.
    float radius{0.0f};
    /// Meters within which the damage is at full strength; it fades to nothing at radius.
    float full_radius{0.0f};
    /// The damage is a blast's, per area: the parts it breaks off a held part fly out of it with its impulse per area
    /// on the faces they show the point.
    bool per_area{false};
    /// The piece that was hit, when it is known.
    std::uint32_t piece{UINT32_MAX};
    /// The hit landed on the object, on a shape that stands for several pieces: the piece nearest the point is the one
    /// hit.
    bool is_on_object{false};
    /// Newton seconds, in world space, that throw the parts this damage breaks off.
    math::vec3 push{0.0f};
    /// Kilograms of what pushed, which moves on with the parts it breaks off a held part: they take no more speed
    /// than it came at.
    float pusher_mass{0.0f};
    /// The physics backend's own handle of the body that pushed, 0 for none: when the push breaks parts off a held
    /// part, that body moves on with them instead of bouncing off.
    std::uint64_t pusher{0};
};

/**
 * @class destructible_component
 * @brief Makes the model on its entity break into the pieces of a Destructible asset when it is hit hard enough.
 *
 * Whole, the object costs what a static model costs: one body, the model drawn as it is. Hits, explosions and scripts
 * damage the bonds between its pieces; parts that lose their hold fall away as bodies of their own and are cleared
 * once they come to rest. Breaking happens in the physics steps of a playing scene: damage, shatter and repair asked for
 * before play starts are dropped when it starts.
 */
class ENGINE_EXPORT destructible_component : public component_crtp<destructible_component, owned_component>
{
public:
    static void on_create_component(entt::registry& r, entt::entity e);
    static void on_destroy_component(entt::registry& r, entt::entity e);

    /// The pieces the object breaks into. It cuts the model the entity's model component draws.
    void set_asset(const asset_handle<destructible>& asset);
    auto get_asset() const noexcept -> const asset_handle<destructible>&;

    /// Kilograms of the whole object, shared among its pieces by their size.
    void set_mass(float mass);
    auto get_mass() const noexcept -> float;

    /// Friction, bounce and how much the bonds take before they break (Fracture Strength).
    void set_material(const asset_handle<physics_material>& material);
    auto get_material() const noexcept -> const asset_handle<physics_material>&;

    void set_anchors(destructible_anchors anchors);
    auto get_anchors() const noexcept -> destructible_anchors;

    /// With bottom anchors: meters above the object's lowest point within which pieces hold.
    void set_anchor_height(float height);
    auto get_anchor_height() const noexcept -> float;

    /// Whether things that hit the object damage it.
    void set_impact_damage(bool enabled);
    auto get_impact_damage() const noexcept -> bool;

    /// Seconds a broken-off part lies still before it is cleared away; 0 keeps it.
    void set_debris_delay(float seconds);
    auto get_debris_delay() const noexcept -> float;

    /// Seconds after which a broken-off part is cleared away even if it still moves; 0 for never.
    void set_debris_lifetime(float seconds);
    auto get_debris_lifetime() const noexcept -> float;

    /// Seconds a cleared part takes to shrink to nothing.
    void set_debris_shrink_time(float seconds);
    auto get_debris_shrink_time() const noexcept -> float;

    /// Parts smaller than this, in cubic meters, do not collide with each other.
    void set_small_debris_volume(float volume);
    auto get_small_debris_volume() const noexcept -> float;

    void set_include_layers(layer_mask mask);
    auto get_include_layers() const noexcept -> layer_mask;
    void set_exclude_layers(layer_mask mask);
    auto get_exclude_layers() const noexcept -> layer_mask;
    /// The layers the pieces collide with: the include layers less the exclude layers.
    auto get_collision_mask() const noexcept -> layer_mask;

    /// A prefab placed where a part breaks off (dust, a sound), scaled by the part's size.
    void set_break_effect(const asset_handle<prefab>& effect);
    auto get_break_effect() const noexcept -> const asset_handle<prefab>&;

    /// Seconds a break effect stays before it is removed; 0 leaves it to remove itself.
    void set_break_effect_lifetime(float seconds);
    auto get_break_effect_lifetime() const noexcept -> float;

    /// Kilograms a part needs to raise a break event and the break effect.
    void set_break_event_min_mass(float mass);
    auto get_break_event_min_mass() const noexcept -> float;

    /// Whether broken-off parts are shown between physics steps.
    void set_interpolate(bool interpolate);
    auto get_interpolate() const noexcept -> bool;

    /**
     * @brief Damages the object at a world point with an impulse (newton seconds), spread over the bonds within
     *        @p radius meters. Applied at the end of the next physics step. The parts it breaks off near the point
     *        share @p push (newton seconds, world space) and fly off with it.
     */
    void apply_damage(const math::vec3& point, float impulse, float radius, const math::vec3& push = math::vec3(0.0f));
    /**
     * @brief Damages the object with an impulse per area (newton seconds per square meter), as an explosion does: in
     *        full within @p full_radius meters of @p point, then less with distance up to @p radius meters. Applied at
     *        the end of the next physics step. The parts it breaks off fly away from the point, as from a blast.
     */
    void apply_damage_per_area(const math::vec3& point, float impulse_per_area, float radius, float full_radius = 0.0f);
    /// Queues damage as it is; used by the physics for hits.
    void queue_damage(const destructible_damage_request& request);
    /// Breaks every bond at the end of the next physics step; the pieces are pushed gently away from the middle.
    void shatter();
    /// Makes the object whole again at the next physics step.
    void repair();

    /// Whether no bond has broken.
    auto is_intact() const -> bool;
    /// The share of bonds that broke, 0 to 1.
    auto get_broken_bond_fraction() const -> float;
    /// The asset when it has loaded and holds pieces, without waiting for it; null otherwise.
    auto get_loaded_asset() const -> std::shared_ptr<destructible>;
    /// The asset the object is drawn and simulated from: the run-time state's while the physics holds one, else the
    /// loaded asset (get_loaded_asset).
    auto get_shown_asset() const -> std::shared_ptr<destructible>;
    /// Pieces the asset holds, 0 while it is not loaded.
    auto get_piece_count() const -> std::uint32_t;
    /// Pieces in the parts that broke off the object and have not been cleared away yet.
    auto get_detached_piece_count() const -> std::uint32_t;

    /// The run-time state: made by the physics on the first damage, dropped when play ends or the object is repaired.
    auto get_runtime() const noexcept -> const std::shared_ptr<destructible_runtime>&;
    void set_runtime(std::shared_ptr<destructible_runtime> runtime);

    /// Damage and requests waiting for the next step.
    /// Moves the queued damage into @p taken (emptied first); the queue keeps the capacity @p taken had.
    void take_damage_requests(std::vector<destructible_damage_request>& taken);
    /// Drops the queued damage and shatter: nothing breaks the object.
    void drop_damage_requests() noexcept;
    auto has_damage_requests() const noexcept -> bool;
    auto take_shatter_request() noexcept -> bool;
    auto is_shatter_requested() const noexcept -> bool;
    auto take_repair_request() noexcept -> bool;

    /// Settings the backend applies to live bodies changed (material, layers, mass).
    auto are_settings_dirty() const noexcept -> bool;
    void set_settings_dirty(bool dirty) noexcept;

    /// Drops the run-time state and the requests, for a new play.
    void reset_runtime_state();

private:

    asset_handle<destructible> asset_;
    float mass_{50.0f};
    asset_handle<physics_material> material_;
    destructible_anchors anchors_{destructible_anchors::bottom};
    float anchor_height_{0.05f};
    bool impact_damage_{true};
    float debris_delay_{3.0f};
    float debris_lifetime_{30.0f};
    float debris_shrink_time_{1.0f};
    float small_debris_volume_{0.0005f};
    layer_mask include_layers_{layer_reserved::everything_layer};
    layer_mask exclude_layers_{layer_reserved::nothing_layer};
    asset_handle<prefab> break_effect_;
    float break_effect_lifetime_{5.0f};
    float break_event_min_mass_{0.5f};
    bool interpolate_{true};

    std::shared_ptr<destructible_runtime> runtime_;
    std::vector<destructible_damage_request> damage_requests_;
    bool shatter_requested_{false};
    bool repair_requested_{false};
    bool settings_dirty_{true};
};

} // namespace unravel
