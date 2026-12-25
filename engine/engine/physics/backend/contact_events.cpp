#include "contact_events.h"

#include <engine/engine.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/scene.h>
#include <engine/physics/ecs/components/physics_component.h>
#include <engine/scripting/ecs/systems/script_system.h>

#include <algorithm>

#include <utility>

namespace unravel
{

namespace
{

class script_contact_listener final : public contact_listener
{
public:
    void on_contact(const contact_report& report) override
    {
        auto& scripts = engine::context().get_cached<script_system>();
        const bool is_sensor = report.kind == contact_kind::sensor;
        if(report.has_ended)
        {
            is_sensor ? scripts.on_sensor_exit(report.a, report.b, report.points, report.reason)
                      : scripts.on_collision_exit(report.a, report.b, report.points, report.reason);
            return;
        }
        is_sensor ? scripts.on_sensor_enter(report.a, report.b, report.points)
                  : scripts.on_collision_enter(report.a, report.b, report.points);
    }
};

void put_hardest_first(std::vector<manifold_point>& points)
{
    const auto hardest = std::max_element(points.begin(),
                                          points.end(),
                                          [](const manifold_point& lhs, const manifold_point& rhs)
                                          {
                                              return lhs.impulse < rhs.impulse;
                                          });
    if(hardest != points.end())
    {
        std::iter_swap(points.begin(), hardest);
    }
}

auto find_links(entt::handle entity) -> contact_links*
{
    auto* participant = entity ? entity.try_get<contact_participant>() : nullptr;
    return participant != nullptr ? &participant->links : nullptr;
}

/// What an entity asks to be told of. One without a physics component (a character, a terrain) has no flags to set: it
/// asks for the defaults, and for nothing when it hears nothing.
auto get_contact_flags(entt::handle entity, bool can_hear) -> contact_event_flags
{
    const auto* body = entity ? entity.try_get<physics_component>() : nullptr;
    if(body != nullptr)
    {
        return body->get_contact_event_flags();
    }
    return can_hear ? contact_event_flags_default : contact_event_flags::none;
}

/// What is turned off meets nothing, though its colliders may stand until its system takes them away.
auto is_turned_on(entt::handle entity) -> bool
{
    return entity && entity.all_of<active_component>();
}

auto is_tracked(contact_event_flags flags, contact_kind kind) -> bool
{
    return has_any(flags,
                   kind == contact_kind::sensor ? contact_event_flags::sensor_events
                                                : contact_event_flags::collision_events);
}

/// Whether a side that goes away owes the other the end of their contact.
auto owes_end(contact_event_flags flags, contact_kind kind) -> bool
{
    return has_any(flags,
                   kind == contact_kind::sensor ? contact_event_flags::sensor_exit_on_destroy
                                                : contact_event_flags::collision_exit_on_destroy);
}

} // namespace

auto get_script_contact_listener() -> contact_listener&
{
    static script_contact_listener listener;
    return listener;
}

contact_events::contact_events() noexcept : pairs_(&find_links)
{
}

void contact_events::start(entt::registry& registry, contact_listener& listener)
{
    registry_ = &registry;
    listener_ = &listener;
    hearing_[size_t(contact_kind::collision)] = &registry.storage<hears_collisions>();
    hearing_[size_t(contact_kind::sensor)] = &registry.storage<hears_sensors>();
    registry.on_destroy<contact_participant>().connect<&contact_events::on_destroy_participant>(*this);
    // For the play alone: without a connection scene::destroy_entity skips its walk of the subtree.
    on_pre_destroy(registry).connect<&contact_events::on_pre_destroy_entity>(*this);
}

void contact_events::stop()
{
    pairs_.clear();
    began_.clear();
    ended_.clear();
    if(registry_ == nullptr)
    {
        return;
    }
    on_pre_destroy(*registry_).disconnect<&contact_events::on_pre_destroy_entity>(*this);
    registry_->on_destroy<contact_participant>().disconnect<&contact_events::on_destroy_participant>(*this);
    registry_->clear<contact_participant>();
    registry_ = nullptr;
    listener_ = nullptr;
    hearing_ = {};
}

auto contact_events::may_anyone_hear(contact_kind kind) const -> bool
{
    const auto* hearing = hearing_[size_t(kind)];
    return hearing != nullptr && !hearing->empty();
}

auto contact_events::can_hear(entt::handle entity, contact_kind kind) const -> bool
{
    return may_anyone_hear(kind) && hearing_[size_t(kind)]->contains(entity.entity());
}

auto contact_events::is_heard(entt::handle a, entt::handle b, contact_kind kind) const -> bool
{
    return can_hear(a, kind) || (kind == contact_kind::collision && can_hear(b, kind));
}

auto contact_events::get_pair_flags(entt::handle a, entt::handle b, contact_kind kind) const -> contact_event_flags
{
    const auto flags = get_contact_flags(a, can_hear(a, kind));
    return kind == contact_kind::sensor ? flags : flags | get_contact_flags(b, can_hear(b, kind));
}

auto contact_events::find_pair(entt::handle a, entt::handle b, contact_kind kind) -> uint32_t
{
    const auto* links_a = find_links(a);
    const auto* links_b = find_links(b);
    if(links_a == nullptr || links_b == nullptr)
    {
        return contact_links::npos;
    }
    // Both lists hold the pair, and the ground's is long.
    return pairs_.visit(links_a->tracked <= links_b->tracked ? a : b,
                        [&](uint32_t, const graph::slot& pair)
                        {
                            if(pair.payload.kind != kind)
                            {
                                return false;
                            }
                            const bool is_same = pair.a == a && pair.b == b;
                            // Two sensors that overlap each report the other.
                            return is_same || (kind == contact_kind::collision && pair.a == b && pair.b == a);
                        });
}

auto contact_events::get_state(entt::handle a, entt::handle b, contact_kind kind) -> pair_state
{
    const uint32_t id = find_pair(a, b, kind);
    if(id == contact_links::npos)
    {
        return pair_state::apart;
    }
    return pairs_.get(id).seen_stamp == pairs_.stamp() ? pair_state::noted : pair_state::going_on;
}

void contact_events::begin_step()
{
    pairs_.advance_stamp();
    began_.clear();
    ended_.clear();
}

auto contact_events::touch(entt::handle a, entt::handle b, contact_kind kind) -> std::vector<manifold_point>*
{
    // Cheapest first: a pile of debris nobody hears costs a probe or two a pair and no memory.
    if(!is_heard(a, b, kind))
    {
        return nullptr;
    }

    const uint32_t existing = find_pair(a, b, kind);
    if(existing != contact_links::npos)
    {
        auto& pair = pairs_.get(existing);
        pair.seen_stamp = pairs_.stamp();
        const bool is_new = !pair.enter_dispatched;
        return is_new && pair.a == a ? &pair.payload.points : nullptr;
    }

    const auto flags = get_pair_flags(a, b, kind);
    if(!is_tracked(flags, kind) || !is_turned_on(a) || !is_turned_on(b))
    {
        return nullptr;
    }
    a.get_or_emplace<contact_participant>();
    b.get_or_emplace<contact_participant>();
    const uint32_t id = pairs_.insert(a, b, owes_end(flags, kind));
    auto& pair = pairs_.get(id);
    pair.payload.kind = kind;
    pair.payload.has_ended = false;
    pair.payload.reason = contact_end_reason::separated;
    pair.payload.a = a;
    pair.payload.b = b;
    pair.payload.points.clear();
    began_.push_back({id, pair.generation});
    return &pair.payload.points;
}

void contact_events::end_separated_pairs()
{
    // Backwards, as erasing moves the last live pair into the freed place.
    const auto& live = pairs_.live();
    for(size_t i = live.size(); i != 0; --i)
    {
        const uint32_t id = live[i - 1];
        auto& pair = pairs_.get(id);
        if(pair.seen_stamp == pairs_.stamp())
        {
            continue;
        }
        if(pair.enter_dispatched)
        {
            ended_.push_back(std::move(pair.payload));
            ended_.back().has_ended = true;
        }
        pairs_.erase(id);
    }
}

void contact_events::end_step()
{
    end_separated_pairs();
    for(const auto& ref : began_)
    {
        // An earlier report may have destroyed a side.
        if(!pairs_.is_live(ref.slot, ref.generation))
        {
            continue;
        }
        auto& pair = pairs_.get(ref.slot);
        pair.enter_dispatched = true;
        put_hardest_first(pair.payload.points);
        reported_ = pair.payload;
        listener_->on_contact(reported_);
    }
    for(const auto& report : ended_)
    {
        listener_->on_contact(report);
    }
}

void contact_events::release(entt::handle entity, contact_end_reason reason, bool notify)
{
    physics_vector<contact_report, 8> owed;
    pairs_.visit(entity,
                 [&](uint32_t id, graph::slot& pair)
                 {
                     // A begin that was never reported gets no end: for the listener that pair never was.
                     if(notify && pair.flush_on_destroy && pair.enter_dispatched)
                     {
                         owed.push_back(std::move(pair.payload));
                         owed.back().has_ended = true;
                         owed.back().reason = pair.a == entity ? mirror_contact_end_reason(reason) : reason;
                     }
                     pairs_.erase(id);
                     return false;
                 });
    for(const auto& report : owed)
    {
        listener_->on_contact(report);
    }
}

void contact_events::refresh_policy(entt::handle entity)
{
    pairs_.visit(entity,
                 [&](uint32_t id, graph::slot& pair)
                 {
                     const auto kind = pair.payload.kind;
                     const auto flags = get_pair_flags(pair.a, pair.b, kind);
                     if(is_tracked(flags, kind))
                     {
                         pairs_.set_flush_on_destroy(id, owes_end(flags, kind));
                     }
                     else
                     {
                         pairs_.erase(id);
                     }
                     return false;
                 });
}

void contact_events::on_pre_destroy_entity(entt::registry& registry, entt::entity entity)
{
    // One compare and out for an entity that owes nothing, which is nearly every one.
    const entt::handle going(registry, entity);
    const auto* links = find_links(going);
    if(links != nullptr && links->flush_pending != 0)
    {
        release(going, contact_end_reason::other_destroyed, true);
    }
}

void contact_events::on_destroy_participant(entt::registry& registry, entt::entity entity)
{
    // The destroy funnel has reported what was owed, and suppresses this while the entity goes.
    release(entt::handle(registry, entity), contact_end_reason::other_destroyed, !scene::is_destroy_suppressed());
}

} // namespace unravel
