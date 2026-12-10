#include "nav_avoidance.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace unravel
{

namespace
{
/// Below this, two lines count as parallel.
constexpr float nav_parallel_epsilon = 1e-5f;

/// The z of the cross product of @p a and @p b: positive when @p b turns left of @p a.
auto nav_det(const math::vec2& a, const math::vec2& b) -> float
{
    return a.x * b.y - a.y * b.x;
}

/// Whether @p velocity lies right of @p line, outside what it allows.
auto breaks_nav_line(const nav_velocity_line& line, const math::vec2& velocity) -> bool
{
    return nav_det(line.direction, line.point - velocity) > 0.0f;
}

/**
 * @brief The best velocity on line @p index of @p lines within @p max_speed that lines 0 to @p index - 1 allow: the
 * point nearest @p preferred, or with @p is_direction the point farthest along it. False when no point of the line
 * qualifies.
 */
auto solve_on_nav_line(const std::vector<nav_velocity_line>& lines,
                       size_t index,
                       float max_speed,
                       const math::vec2& preferred,
                       bool is_direction,
                       math::vec2& result) -> bool
{
    const nav_velocity_line& line = lines[index];
    const float along = math::dot(line.point, line.direction);
    const float discriminant = along * along + max_speed * max_speed - math::dot(line.point, line.point);
    if(discriminant < 0.0f)
    {
        // The speed circle lies wholly outside the half-plane.
        return false;
    }
    const float root = std::sqrt(discriminant);
    float t_left = -along - root;
    float t_right = -along + root;
    for(size_t i = 0; i < index; ++i)
    {
        const float denominator = nav_det(line.direction, lines[i].direction);
        const float numerator = nav_det(lines[i].direction, line.point - lines[i].point);
        if(std::abs(denominator) <= nav_parallel_epsilon)
        {
            // Parallel: either line i allows all of this line or none of it.
            if(numerator < 0.0f)
            {
                return false;
            }
            continue;
        }
        const float t = numerator / denominator;
        if(denominator >= 0.0f)
        {
            t_right = std::min(t_right, t);
        }
        else
        {
            t_left = std::max(t_left, t);
        }
        if(t_left > t_right)
        {
            return false;
        }
    }
    if(is_direction)
    {
        result = line.point + (math::dot(preferred, line.direction) > 0.0f ? t_right : t_left) * line.direction;
        return true;
    }
    const float t = std::clamp(math::dot(line.direction, preferred - line.point), t_left, t_right);
    result = line.point + t * line.direction;
    return true;
}

/**
 * @brief The velocity within @p max_speed nearest @p preferred (or farthest along it, with @p is_direction) that every
 * line allows, found one line at a time. Returns the index of the first line that could not be met, or the line count
 * when all were; @p result then holds the best velocity before that line.
 */
auto solve_nav_lines(const std::vector<nav_velocity_line>& lines,
                     float max_speed,
                     const math::vec2& preferred,
                     bool is_direction,
                     math::vec2& result) -> size_t
{
    if(is_direction)
    {
        result = preferred * max_speed;
    }
    else if(math::dot(preferred, preferred) > max_speed * max_speed)
    {
        result = math::normalize(preferred) * max_speed;
    }
    else
    {
        result = preferred;
    }
    for(size_t i = 0; i < lines.size(); ++i)
    {
        if(breaks_nav_line(lines[i], result))
        {
            const math::vec2 before = result;
            if(!solve_on_nav_line(lines, i, max_speed, preferred, is_direction, result))
            {
                result = before;
                return i;
            }
        }
    }
    return lines.size();
}

/**
 * @brief When lines from @p first on cannot all hold: the velocity that minimises the largest distance by which it
 * breaks any of them, keeping the first @p hard_count lines whole.
 */
void solve_nav_lines_relaxed(const std::vector<nav_velocity_line>& lines,
                             size_t hard_count,
                             size_t first,
                             float max_speed,
                             math::vec2& result)
{
    float distance = 0.0f;
    // One list per thread, kept from call to call: no allocation per agent.
    thread_local std::vector<nav_velocity_line> projected;
    for(size_t i = first; i < lines.size(); ++i)
    {
        if(nav_det(lines[i].direction, lines[i].point - result) <= distance)
        {
            continue;
        }
        // The velocities that break line i no more than each earlier soft line: the bisectors of each pair.
        projected.assign(lines.begin(), lines.begin() + std::ptrdiff_t(std::min(hard_count, i)));
        for(size_t j = hard_count; j < i; ++j)
        {
            nav_velocity_line line;
            const float denominator = nav_det(lines[i].direction, lines[j].direction);
            if(std::abs(denominator) <= nav_parallel_epsilon)
            {
                if(math::dot(lines[i].direction, lines[j].direction) > 0.0f)
                {
                    // Same direction: line j adds nothing.
                    continue;
                }
                line.point = 0.5f * (lines[i].point + lines[j].point);
            }
            else
            {
                line.point = lines[i].point +
                             (nav_det(lines[j].direction, lines[i].point - lines[j].point) / denominator) * lines[i].direction;
            }
            const math::vec2 direction = lines[j].direction - lines[i].direction;
            const float length = math::length(direction);
            if(length <= nav_parallel_epsilon)
            {
                continue;
            }
            line.direction = direction / length;
            projected.push_back(line);
        }
        const math::vec2 before = result;
        const math::vec2 away(-lines[i].direction.y, lines[i].direction.x);
        if(solve_nav_lines(projected, max_speed, away, true, result) < projected.size())
        {
            // In exact arithmetic this cannot fail: a rounding error keeps the velocity found before.
            result = before;
        }
        distance = nav_det(lines[i].direction, lines[i].point - result);
    }
}
/// The edge, through @p corner, of the directions that pass within @p radius of it: the left one as seen from the
/// agent, or the right one. @p corner is relative to the agent and farther than @p radius.
auto get_nav_wall_leg(const math::vec2& corner, float radius, bool is_left) -> math::vec2
{
    const float distance_sq = math::dot(corner, corner);
    const float leg = std::sqrt(std::max(distance_sq - radius * radius, 0.0f));
    if(is_left)
    {
        return math::vec2(corner.x * leg - corner.y * radius, corner.x * radius + corner.y * leg) / distance_sq;
    }
    return math::vec2(corner.x * leg + corner.y * radius, -corner.x * radius + corner.y * leg) / distance_sq;
}

/// The line along the round end of a wall's cut-off at @p center, the side of it nearest @p velocity.
auto get_nav_cutoff_circle_line(const math::vec2& velocity, const math::vec2& center, float radius) -> nav_velocity_line
{
    math::vec2 out = velocity - center;
    const float length = math::length(out);
    // A velocity on the centre points straight back toward the agent.
    out = length > 1e-6f ? out / length : -center / std::max(math::length(center), 1e-6f);
    nav_velocity_line line;
    line.direction = math::vec2(out.y, -out.x);
    line.point = center + radius * out;
    return line;
}

/**
 * @brief The line nearest @p velocity along the edge of the velocities that come within @p radius of the wall from
 * @p first to @p second (relative to the agent, @p first on the left as the agent sees it, both farther than
 * @p radius) within the horizon: a cone that passes the wall's ends, cut off where the wall is reached later.
 *
 * Every velocity the line allows misses the wall. A velocity that only grazes one of its ends is allowed, so an agent
 * walks past a corner at its own speed.
 */
auto get_nav_wall_cone_line(math::vec2 first,
                            math::vec2 second,
                            float radius,
                            float inverse_horizon,
                            const math::vec2& velocity) -> nav_velocity_line
{
    const math::vec2 edge = second - first;
    const float edge_sq = math::dot(edge, edge);
    const float radius_sq = radius * radius;
    const float along_edge = edge_sq > 1e-8f ? math::dot(-first, edge) / edge_sq : 0.0f;
    const math::vec2 to_line = -first - along_edge * edge;
    const float line_distance_sq = math::dot(to_line, to_line);
    // Seen end on, both edges of the cone pass the same corner.
    const bool is_end_on = edge_sq <= 1e-8f || ((along_edge < 0.0f || along_edge > 1.0f) && line_distance_sq <= radius_sq);
    if(is_end_on && along_edge > 1.0f)
    {
        first = second;
    }
    else if(is_end_on)
    {
        second = first;
    }
    const math::vec2 left_leg = get_nav_wall_leg(first, radius, true);
    const math::vec2 right_leg = get_nav_wall_leg(second, radius, false);
    const math::vec2 left_cutoff = first * inverse_horizon;
    const math::vec2 right_cutoff = second * inverse_horizon;
    const math::vec2 cutoff = right_cutoff - left_cutoff;
    const float cutoff_sq = math::dot(cutoff, cutoff);
    const float scaled_radius = radius * inverse_horizon;
    const float along_cutoff =
        is_end_on || cutoff_sq <= 1e-12f ? 0.5f : math::dot(velocity - left_cutoff, cutoff) / cutoff_sq;
    const float along_left = math::dot(velocity - left_cutoff, left_leg);
    const float along_right = math::dot(velocity - right_cutoff, right_leg);
    if((along_cutoff < 0.0f && along_left < 0.0f) || (is_end_on && along_left < 0.0f && along_right < 0.0f))
    {
        return get_nav_cutoff_circle_line(velocity, left_cutoff, scaled_radius);
    }
    if(along_cutoff > 1.0f && along_right < 0.0f)
    {
        return get_nav_cutoff_circle_line(velocity, right_cutoff, scaled_radius);
    }
    // Nearest the cut-off, the left edge or the right edge, whichever is closest to the velocity.
    constexpr float none = std::numeric_limits<float>::max();
    const auto distance_sq_to = [&](const math::vec2& point)
    {
        const math::vec2 offset = velocity - point;
        return math::dot(offset, offset);
    };
    const bool is_on_cutoff = !is_end_on && along_cutoff >= 0.0f && along_cutoff <= 1.0f;
    const float cutoff_distance = is_on_cutoff ? distance_sq_to(left_cutoff + along_cutoff * cutoff) : none;
    const float left_distance = along_left >= 0.0f ? distance_sq_to(left_cutoff + along_left * left_leg) : none;
    const float right_distance = along_right >= 0.0f ? distance_sq_to(right_cutoff + along_right * right_leg) : none;
    nav_velocity_line line;
    if(cutoff_distance <= left_distance && cutoff_distance <= right_distance)
    {
        line.direction = -cutoff / std::sqrt(cutoff_sq);
        line.point = left_cutoff + scaled_radius * math::vec2(-line.direction.y, line.direction.x);
    }
    else if(left_distance <= right_distance)
    {
        line.direction = left_leg;
        line.point = left_cutoff + scaled_radius * math::vec2(-line.direction.y, line.direction.x);
    }
    else
    {
        line.direction = -right_leg;
        line.point = right_cutoff + scaled_radius * math::vec2(-line.direction.y, line.direction.x);
    }
    return line;
}

} // namespace

auto make_nav_neighbour_line(const math::vec2& relative_position,
                             const math::vec2& relative_velocity,
                             float combined_radius,
                             float time_horizon,
                             float step_time,
                             const math::vec2& velocity,
                             float share) -> nav_velocity_line
{
    nav_velocity_line line;
    math::vec2 change{0.0f};
    const float distance_sq = math::dot(relative_position, relative_position);
    const float radius_sq = combined_radius * combined_radius;
    if(distance_sq > radius_sq)
    {
        // Apart: the velocities that collide within the horizon form a truncated cone; the change is to its nearest
        // edge, the cut-off circle at its tip or one of its legs.
        const float inverse_horizon = 1.0f / std::max(time_horizon, 1e-3f);
        const math::vec2 from_cutoff = relative_velocity - relative_position * inverse_horizon;
        const float from_cutoff_sq = math::dot(from_cutoff, from_cutoff);
        const float along = math::dot(from_cutoff, relative_position);
        if(along < 0.0f && along * along > radius_sq * from_cutoff_sq)
        {
            const float length = std::sqrt(from_cutoff_sq);
            const math::vec2 unit = from_cutoff / length;
            line.direction = math::vec2(unit.y, -unit.x);
            change = (combined_radius * inverse_horizon - length) * unit;
        }
        else
        {
            const float leg = std::sqrt(distance_sq - radius_sq);
            const math::vec2& p = relative_position;
            if(nav_det(p, from_cutoff) > 0.0f)
            {
                line.direction = math::vec2(p.x * leg - p.y * combined_radius, p.x * combined_radius + p.y * leg) /
                                 distance_sq;
            }
            else
            {
                line.direction = -math::vec2(p.x * leg + p.y * combined_radius, -p.x * combined_radius + p.y * leg) /
                                 distance_sq;
            }
            change = math::dot(relative_velocity, line.direction) * line.direction - relative_velocity;
        }
    }
    else
    {
        // Overlapping: the change parts them within this frame.
        const float inverse_step = 1.0f / std::max(step_time, 1e-4f);
        const math::vec2 from_cutoff = relative_velocity - relative_position * inverse_step;
        const float length = math::length(from_cutoff);
        const math::vec2 unit = length > 1e-6f ? from_cutoff / length : math::vec2(1.0f, 0.0f);
        line.direction = math::vec2(unit.y, -unit.x);
        change = (combined_radius * inverse_step - length) * unit;
    }
    line.point = velocity + share * change;
    return line;
}

auto is_in_front_of_nav_wall(const math::vec2& position, const math::vec2& a, const math::vec2& b) -> bool
{
    constexpr float on_line = 1e-3f;
    const math::vec2 edge = b - a;
    const float length = math::length(edge);
    return length > 1e-6f && nav_det(position - a, edge) > on_line * length;
}

auto make_nav_wall_line(const math::vec2& position,
                        const math::vec2& a,
                        const math::vec2& b,
                        float radius,
                        float time_horizon,
                        const math::vec2& velocity) -> hpp::optional<nav_velocity_line>
{
    const math::vec2 edge = b - a;
    const float edge_sq = math::dot(edge, edge);
    const float t = edge_sq > 0.0f ? std::clamp(math::dot(position - a, edge) / edge_sq, 0.0f, 1.0f) : 0.0f;
    const math::vec2 away = position - (a + t * edge);
    const float distance = math::length(away);
    if(edge_sq <= 1e-8f && distance <= 1e-4f)
    {
        return hpp::nullopt;
    }
    const float inverse_horizon = 1.0f / std::max(time_horizon, 1e-3f);
    if(distance <= radius)
    {
        // Already closer than the radius: away from the wall, fast enough to clear it within the horizon. On the wall
        // itself, back to the side the wanted velocity comes from.
        math::vec2 normal = distance > 1e-4f ? away / distance : math::vec2(-edge.y, edge.x) / std::sqrt(edge_sq);
        if(distance <= 1e-4f && math::dot(normal, velocity) > 0.0f)
        {
            normal = -normal;
        }
        nav_velocity_line line;
        line.point = normal * ((radius - distance) * inverse_horizon);
        line.direction = math::vec2(normal.y, -normal.x);
        return line;
    }
    // The wall seen from the agent, its first corner on the left.
    math::vec2 first = a - position;
    math::vec2 second = b - position;
    if(nav_det(first, second - first) > 0.0f)
    {
        std::swap(first, second);
    }
    return get_nav_wall_cone_line(first, second, radius, inverse_horizon, velocity);
}

auto solve_nav_velocity(const std::vector<nav_velocity_line>& lines,
                        size_t hard_count,
                        float max_speed,
                        const math::vec2& preferred) -> math::vec2
{
    math::vec2 result{0.0f};
    const size_t failed = solve_nav_lines(lines, max_speed, preferred, false, result);
    if(failed < lines.size())
    {
        solve_nav_lines_relaxed(lines, std::min(hard_count, lines.size()), failed, max_speed, result);
    }
    return result;
}

} // namespace unravel
