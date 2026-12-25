#pragma once

#include <engine/engine_export.h>

#include <engine/physics/backend/contact_graph.h>
#include <engine/physics/physics_types.h>

#include <entt/entity/registry.hpp>

#include <array>
#include <cstdint>
#include <vector>

namespace unravel
{

enum class contact_kind : uint8_t
{
    /// Two solid sides touch. Both hear of it.
    collision,
    /// A body is inside a sensor. Only the sensor hears of it.
    sensor
};

/**
 * @struct contact_report
 * @brief A contact that began or ended, as its sides are told of it.
 */
struct contact_report
{
    contact_kind kind{contact_kind::collision};
    /// It ended, by reason; else it began.
    bool has_ended{false};
    /// Why it ended, relative to a. Separated for one that began.
    contact_end_reason reason{contact_end_reason::separated};
    /// The two sides; for a sensor contact a is the sensor.
    entt::handle a{};
    entt::handle b{};
    /// Where they touched in the step the contact began in, stated from a, first the point that pressed hardest: a
    /// solver also keeps points that barely miss. An end carries them too: the bodies have parted, so there are none of
    /// its own.
    std::vector<manifold_point> points;
};

/**
 * @class contact_listener
 * @brief Is told of the contacts of a physics world.
 */
class contact_listener
{
public:
    virtual ~contact_listener() = default;

    /// Called between steps. It may destroy entities, the two sides included.
    virtual void on_contact(const contact_report& report) = 0;
};

/// The listener that hands contacts to the scripts of their entities.
ENGINE_EXPORT auto get_script_contact_listener() -> contact_listener&;

/**
 * @struct hears_collisions
 * @brief Marks an entity that is told of its collisions. A script component keeps the mark while one of its scripts
 *        overrides such a callback. Contacts are looked for, measured and tracked for marked entities alone.
 */
struct hears_collisions
{
};

/// Marks an entity that is told what is inside its sensor, as hears_collisions does for collisions.
struct hears_sensors
{
};

/// The contacts of an entity that was in one since play began, whatever its colliders belong to: a body, a character, a
/// terrain's tiles, plants. However many of its colliders touch another entity, the two are in one contact.
struct contact_participant
{
    contact_links links{};
};

/**
 * @class contact_events
 * @brief Turns what touches in each step into contacts that begin and end, and reports them.
 *
 * A backend calls begin_step, then touch for each pair its step left touching, then end_step, which reports. The rules
 * are the same on every backend: who hears, what is tracked, and which ends are owed when a side goes away.
 */
class ENGINE_EXPORT contact_events
{
public:
    contact_events() noexcept;

    /// Has @p listener told of the contacts of @p registry's entities until stop. This object stays where it is and the
    /// listener lives until then.
    void start(entt::registry& registry, contact_listener& listener);
    /// Drops every pair without telling anyone.
    void stop();

    /// Whether any entity hears contacts of a kind. While none does, a backend has nothing to look for.
    auto may_anyone_hear(contact_kind kind) const -> bool;
    /// Whether anyone is told of a contact of these two. For a sensor contact @p a is the sensor.
    auto is_heard(entt::handle a, entt::handle b, contact_kind kind) const -> bool;
    /// Calls @p visit with each entity that hears contacts of a kind.
    template<typename Visit>
    void each_hearing(contact_kind kind, Visit&& visit) const
    {
        if(!may_anyone_hear(kind))
        {
            return;
        }
        for(const entt::entity entity : *hearing_[size_t(kind)])
        {
            visit(entt::handle(*registry_, entity));
        }
    }

    void begin_step();

    /**
     * @brief Notes that two sides touch in this step. A solid pair is one pair whichever side is named first.
     *
     * @return Where to add the contact's points, stated from @p a, when the pair began in this step; null when there is
     *         nothing to add: nobody hears, a side is turned off, the pair is an old one, or its points were stated
     *         from @p b.
     */
    auto touch(entt::handle a, entt::handle b, contact_kind kind) -> std::vector<manifold_point>*;

    /// What is known of a contact of two entities while a step's contacts are noted.
    enum class pair_state : uint8_t
    {
        /// Not tracked: it begins if they touch.
        apart,
        /// It began in an earlier step and ends unless it is noted in this one.
        going_on,
        /// Noted in this step.
        noted
    };
    /// Lets a backend skip a costly look for a contact it has already, or for the points of an old one.
    auto get_state(entt::handle a, entt::handle b, contact_kind kind) -> pair_state;

    /// Ends the pairs that touched no more, then reports what began and what ended.
    void end_step();

    /**
     * @brief Drops every pair of an entity and reports the ends that were owed.
     *
     * The pairs are gone before anyone is told, so a listener that destroys further entities can neither observe nor
     * repeat what is being reported.
     *
     * @param reason What became of @p entity, as the other side of each pair is told: other_destroyed or
     *               other_disabled. The entity itself is told the same of itself.
     * @param notify False during teardown, where the ends are noise or were reported already.
     */
    void release(entt::handle entity, contact_end_reason reason, bool notify);

    /// Applies an entity's changed contact flags to its pairs. Those no longer tracked are dropped without a report.
    void refresh_policy(entt::handle entity);

private:
    using graph = contact_graph<contact_report>;

    /// Identifies a pair across a listener's calls, which may have freed it.
    struct pair_ref
    {
        uint32_t slot{contact_links::npos};
        uint32_t generation{0};
    };

    auto can_hear(entt::handle entity, contact_kind kind) const -> bool;
    /// The flags that govern a pair: the sensor's alone, or those of either side of a collision. So a projectile
    /// without a script that dies inside a sensor with one still gives the sensor its exit.
    auto get_pair_flags(entt::handle a, entt::handle b, contact_kind kind) const -> contact_event_flags;
    auto find_pair(entt::handle a, entt::handle b, contact_kind kind) -> uint32_t;
    void end_separated_pairs();
    /// Reports the ends an entity owes while its whole hierarchy still stands (on_pre_destroy).
    void on_pre_destroy_entity(entt::registry& registry, entt::entity entity);
    void on_destroy_participant(entt::registry& registry, entt::entity entity);

    entt::registry* registry_{nullptr};
    contact_listener* listener_{nullptr};
    /// The marked entities, by contact_kind.
    std::array<const entt::sparse_set*, 2> hearing_{};
    graph pairs_;
    std::vector<pair_ref> began_;
    std::vector<contact_report> ended_;
    /// What is being reported: a copy, as a listener that destroys a side frees the pair. Kept for its capacity.
    contact_report reported_;
};

} // namespace unravel
