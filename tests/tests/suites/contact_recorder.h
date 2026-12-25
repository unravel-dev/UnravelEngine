#pragma once

#include <engine/physics/backend/contact_events.h>

#include <algorithm>
#include <iterator>
#include <vector>

namespace unravel::test
{

/// Is told of contacts in place of the scripts, and keeps them. A backend takes it before play
/// (physics_backend::set_contact_listener), and it outlives the play.
class contact_recorder final : public contact_listener
{
public:
    /// Marks an entity as one whose contacts are reported, as its scripts would.
    static void hear(entt::handle entity)
    {
        entity.emplace_or_replace<hears_collisions>();
        entity.emplace_or_replace<hears_sensors>();
    }

    void on_contact(const contact_report& report) override
    {
        reports.push_back(report);
    }

    /// The reports of contacts between two entities that began, or that ended, whichever side was named first.
    auto find(entt::handle one, entt::handle other, bool has_ended) const -> std::vector<contact_report>
    {
        std::vector<contact_report> found;
        std::copy_if(reports.begin(),
                     reports.end(),
                     std::back_inserter(found),
                     [&](const contact_report& report)
                     {
                         const bool is_pair = (report.a == one && report.b == other) ||
                                              (report.a == other && report.b == one);
                         return is_pair && report.has_ended == has_ended;
                     });
        return found;
    }

    auto count_begun(entt::handle one, entt::handle other) const -> int
    {
        return int(find(one, other, false).size());
    }

    auto count_ended(entt::handle one, entt::handle other) const -> int
    {
        return int(find(one, other, true).size());
    }

    /// The highest speed at the points of a contact.
    static auto get_speed(const contact_report& report) -> float
    {
        float highest = 0.0f;
        for(const auto& point : report.points)
        {
            highest = std::max(highest, point.speed);
        }
        return highest;
    }

    std::vector<contact_report> reports;
};

} // namespace unravel::test
