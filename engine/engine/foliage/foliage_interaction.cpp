#include "foliage_interaction.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <limits>

namespace unravel
{

namespace
{
/// A hash of @p stamp (FNV-1a over its values, then mixed): a key adds those of its stamps, whatever their order. Its
/// sizes count in millimetres, so a resting body that jitters by less keeps its key, and its weight in 1024ths.
auto hash_interaction_stamp(const foliage_interaction_stamp& stamp) -> uint64_t
{
    const auto to_steps = [](float value, double steps)
    {
        return std::isfinite(value) ? int64_t(std::llround(double(value) * steps)) : int64_t(0);
    };
    const int64_t values[8] = {to_steps(stamp.position.x, 1000.0),
                               to_steps(stamp.position.y, 1000.0),
                               to_steps(stamp.position.z, 1000.0),
                               to_steps(stamp.radius, 1000.0),
                               to_steps(stamp.weight, 1024.0),
                               to_steps(stamp.is_flat ? -stamp.height : stamp.height, 1000.0),
                               to_steps(stamp.run.x, 1000.0),
                               to_steps(stamp.run.y, 1000.0)};
    uint8_t bytes[sizeof(values)];
    std::memcpy(bytes, values, sizeof(values));
    uint64_t hash = 0xcbf29ce484222325ull;
    for(const uint8_t byte : bytes)
    {
        hash = (hash ^ byte) * 0x100000001b3ull;
    }
    hash ^= hash >> 33;
    hash *= 0xff51afd7ed558ccdull;
    hash ^= hash >> 33;
    return hash;
}

/// Adds @p stamp's box and hash to @p interaction's.
void count_interaction_stamp(foliage_interaction& interaction, const foliage_interaction_stamp& stamp)
{
    const auto box = get_foliage_interaction_stamp_box(stamp);
    interaction.box.add_point(box.min);
    interaction.box.add_point(box.max);
    interaction.key += hash_interaction_stamp(stamp);
}

/// The squared distance from @p point to @p box.
auto get_interaction_box_distance(const math::vec3& point, const math::bbox& box) -> float
{
    const math::vec3 outside = point - math::clamp(point, box.min, box.max);
    return math::dot(outside, outside);
}

/// Whether @p body can bend a plant: a finite place, axis and reach.
auto is_interacting_body(const foliage_interaction_body& body) -> bool
{
    return body.radius > 0.0f && std::isfinite(body.radius) && body.height >= 0.0f && std::isfinite(body.height) &&
           std::isfinite(body.base.x) && std::isfinite(body.base.y) && std::isfinite(body.base.z);
}

/// The squared distance from @p point to the nearest of @p eyes.
auto get_interaction_eye_distance(const math::vec3& point, hpp::span<const math::vec3> eyes) -> float
{
    float nearest = std::numeric_limits<float>::max();
    for(const auto& eye : eyes)
    {
        const math::vec3 to_eye = point - eye;
        nearest = std::min(nearest, math::dot(to_eye, to_eye));
    }
    return nearest;
}

/// Where @p body stands: the middle of its footprint, its axis's foot for a body without one; a long body turning on
/// the spot stays where it is.
auto get_interaction_body_middle(const foliage_interaction_body& body) -> math::vec3
{
    return body.base + math::vec3(body.run.x * 0.5f, 0.0f, body.run.y * 0.5f);
}

/// The stamp a point of a body's trail where the body was as @p from lays with @p weight toward the trail's next point
/// @p to (null: none): its capsule swept from one to the other, a long body's footprint swept whole, as wide as the
/// footprint is across the way it went and as long as it is along it.
auto make_trail_stamp(const foliage_interaction_body& from, const foliage_interaction_body* to, float weight)
    -> foliage_interaction_stamp
{
    const math::vec3 from_middle = get_interaction_body_middle(from);
    const math::vec2 way = to != nullptr ? math::vec2(get_interaction_body_middle(*to).x - from_middle.x,
                                                      get_interaction_body_middle(*to).z - from_middle.z)
                                         : math::vec2(0.0f);
    // The run covers both ends' heights, so a trail up or down a slope bends the plants all along it.
    const float low = to != nullptr ? std::min(from.base.y, to->base.y) : from.base.y;
    const float height = from.height + (to != nullptr ? std::abs(to->base.y - from.base.y) : 0.0f);
    const float footprint = math::length(from.run);
    if(to == nullptr || !(footprint > 1e-4f))
    {
        return {math::vec3(from.base.x, low, from.base.z),
                from.radius,
                weight,
                height,
                to != nullptr ? way : from.run,
                from.is_flat};
    }
    const float way_length = math::length(way);
    const math::vec2 direction = way_length > 1e-4f ? way / way_length : from.run / footprint;
    const float along = std::abs(math::dot(from.run, direction));
    const float across = std::abs(from.run.x * direction.y - from.run.y * direction.x);
    const math::vec2 start = math::vec2(from_middle.x, from_middle.z) - direction * (0.5f * along);
    return {math::vec3(start.x, low, start.y),
            from.radius + 0.5f * across,
            weight,
            height,
            way + direction * along,
            from.is_flat};
}

/// Whether @p point lies under @p body (FOLIAGE_INTERACTION_HELD_SHARE of its radius).
auto is_under_interaction_body(const math::vec3& point, const foliage_interaction_body& body) -> bool
{
    const math::vec3 to_body = point - get_interaction_body_middle(body);
    const float held = body.radius * FOLIAGE_INTERACTION_HELD_SHARE;
    return math::dot(to_body, to_body) < held * held;
}
} // namespace

void foliage_interaction::clear()
{
    stamps.clear();
    box = math::bbox{};
    key = 0;
}

auto get_foliage_interaction_stamp_box(const foliage_interaction_stamp& stamp) -> math::bbox
{
    const math::vec3 end = stamp.position + math::vec3(stamp.run.x, 0.0f, stamp.run.y);
    const float rounding = stamp.is_flat ? 0.0f : stamp.radius;
    // Across, the wake reaches past the side.
    const float across = stamp.radius + std::min(stamp.radius * FOLIAGE_INTERACTION_WAKE, FOLIAGE_INTERACTION_MAX_WAKE);
    math::bbox box;
    box.min = math::min(stamp.position, end) - math::vec3(across, rounding, across);
    box.max = math::max(stamp.position, end) + math::vec3(across, stamp.height + rounding, across);
    return box;
}

void select_foliage_interaction(const foliage_interaction& all,
                                const math::bbox& bounds,
                                const math::vec3& eye,
                                foliage_interaction& out,
                                const math::bbox* within)
{
    out.clear();
    if(!all.is_active() || !bounds.is_populated() || !all.box.intersect(bounds))
    {
        return;
    }
    for(const auto& stamp : all.stamps)
    {
        if(get_foliage_interaction_stamp_box(stamp).intersect(bounds))
        {
            out.stamps.push_back(stamp);
        }
    }
    // More stamps than the cull reads: the ones nearest the camera, where the bending shows, a fading stamp as far as
    // it has faded (twice as far at half its weight), so a body is never left out for its own old trail.
    if(out.stamps.size() > FOLIAGE_INTERACTION_STAMPS)
    {
        std::vector<std::pair<float, uint32_t>> nearest(out.stamps.size());
        for(uint32_t i = 0; i < uint32_t(out.stamps.size()); ++i)
        {
            const auto& stamp = out.stamps[i];
            const float weight = std::max(stamp.weight, 0.1f);
            nearest[i] = {get_interaction_box_distance(eye, get_foliage_interaction_stamp_box(stamp)) /
                              (weight * weight),
                          i};
        }
        std::nth_element(nearest.begin(), nearest.begin() + FOLIAGE_INTERACTION_STAMPS, nearest.end());
        std::vector<foliage_interaction_stamp> kept;
        kept.reserve(FOLIAGE_INTERACTION_STAMPS);
        for(uint32_t i = 0; i < FOLIAGE_INTERACTION_STAMPS; ++i)
        {
            kept.push_back(out.stamps[nearest[i].second]);
        }
        out.stamps.assign(kept.begin(), kept.end());
    }
    if(within != nullptr)
    {
        out.stamps.erase(std::remove_if(out.stamps.begin(),
                                        out.stamps.end(),
                                        [&](const foliage_interaction_stamp& stamp)
                                        {
                                            return !get_foliage_interaction_stamp_box(stamp).intersect(*within);
                                        }),
                         out.stamps.end());
    }
    for(const auto& stamp : out.stamps)
    {
        count_interaction_stamp(out, stamp);
    }
}

auto write_foliage_interaction_stamps(const foliage_interaction& interaction, math::vec4* out) -> uint32_t
{
    const auto count = uint32_t(std::min<size_t>(interaction.stamps.size(), FOLIAGE_INTERACTION_STAMPS));
    for(uint32_t i = 0; i < count; ++i)
    {
        const auto& stamp = interaction.stamps[i];
        out[i * 2] = math::vec4(stamp.position, stamp.radius);
        // A flat stamp's height goes negative, at least FOLIAGE_INTERACTION_MIN_RADIUS so that 0 stays flat.
        const float height = stamp.is_flat ? -std::max(stamp.height, FOLIAGE_INTERACTION_MIN_RADIUS) : stamp.height;
        out[i * 2 + 1] = math::vec4(stamp.weight, height, stamp.run.x, stamp.run.y);
    }
    return count;
}

auto get_foliage_interaction_mask(const foliage_interaction& interaction, const math::bbox& box) -> uint32_t
{
    uint32_t mask = 0;
    const auto count = uint32_t(std::min<size_t>(interaction.stamps.size(), FOLIAGE_INTERACTION_STAMPS));
    for(uint32_t i = 0; i < count; ++i)
    {
        if(get_foliage_interaction_stamp_box(interaction.stamps[i]).intersect(box))
        {
            mask |= 1u << i;
        }
    }
    return mask;
}

auto get_foliage_interaction_bend(const foliage_interaction& interaction,
                                  const math::vec3& centre,
                                  const math::vec2& half_size,
                                  uint32_t mask) -> math::vec2
{
    math::vec2 sum(0.0f);
    float total = 0.0f;
    float strongest = 0.0f;
    const float half_width = half_size.x;
    const float half_height = half_size.y;
    const float fade = std::max(half_width, FOLIAGE_INTERACTION_MIN_RADIUS);
    const math::vec2 plant(centre.x, centre.z);
    const auto count = uint32_t(std::min<size_t>(interaction.stamps.size(), FOLIAGE_INTERACTION_STAMPS));
    for(uint32_t i = 0; i < count; ++i)
    {
        if((mask & (1u << i)) == 0u)
        {
            continue;
        }
        const auto& stamp = interaction.stamps[i];
        // How far out from its axis the capsule reaches at the plant's nearest height, from its foot to its top: its
        // radius beside the axis, less above or below it, as a ball's side curves in.
        const float gap = std::max({stamp.position.y - (centre.y + half_height),
                                    centre.y - half_height - (stamp.position.y + stamp.height),
                                    0.0f});
        // A flat side reaches its whole radius across between its axis's ends and nothing past them.
        if(stamp.is_flat ? !(gap <= 0.0f) : !(gap < stamp.radius))
        {
            continue;
        }
        const float width = stamp.is_flat ? stamp.radius : std::sqrt(stamp.radius * stamp.radius - gap * gap);
        // The wake reaches past the side; the push fades out across it and the plant's half width short of the full
        // depth.
        const float wake = std::min(width * FOLIAGE_INTERACTION_WAKE, FOLIAGE_INTERACTION_MAX_WAKE);
        const float reach = width + wake + half_width;
        // From the nearest place along the run.
        const math::vec2 start(stamp.position.x, stamp.position.z);
        const float run_squared = math::dot(stamp.run, stamp.run);
        const float along =
            run_squared > 1e-8f ? std::clamp(math::dot(plant - start, stamp.run) / run_squared, 0.0f, 1.0f) : 0.0f;
        const math::vec2 away = plant - (start + stamp.run * along);
        const float distance = math::length(away);
        if(!(distance < reach) || !(distance > 1e-4f))
        {
            continue;
        }
        // A plant the capsule reaches FOLIAGE_INTERACTION_FULL_DEPTH into lays over fully; less out to the wake's edge.
        const float push =
            stamp.weight * std::min((reach - distance) / (wake + FOLIAGE_INTERACTION_FULL_DEPTH * fade), 1.0f);
        sum += away * (push / distance);
        total += push;
        strongest = std::max(strongest, push);
    }
    // The pushes' sum is at most their total long, so the bend is at most the strongest push, and at most 1.
    return total > 0.0f ? sum * (strongest / total) : math::vec2(0.0f);
}

auto pack_foliage_interaction_bend(const math::vec2& bend) -> float
{
    const auto to_step = [](float value)
    {
        return std::isfinite(value) ? std::floor(std::clamp(value, -1.0f, 1.0f) * FOLIAGE_INTERACTION_PACK_STEPS + 0.5f)
                                    : 0.0f;
    };
    return to_step(bend.x) + to_step(bend.y) * FOLIAGE_INTERACTION_PACK_ROW;
}

auto unpack_foliage_interaction_bend(float packed) -> math::vec2
{
    const float row = std::floor(packed / FOLIAGE_INTERACTION_PACK_ROW + 0.5f);
    const float column = packed - row * FOLIAGE_INTERACTION_PACK_ROW;
    return math::vec2(column, row) / FOLIAGE_INTERACTION_PACK_STEPS;
}

void foliage_interactors::update(entt::registry& registry,
                                 hpp::span<const math::vec3> eyes,
                                 double time,
                                 float recovery)
{
    gather_foliage_interaction_bodies(registry, gathered_);
    update(gathered_, eyes, time, recovery);
}

void foliage_interactors::update(const std::vector<foliage_interaction_body>& bodies,
                                 hpp::span<const math::vec3> eyes,
                                 double time,
                                 float recovery)
{
    if(!(recovery > 0.0f) || !std::isfinite(recovery) || !std::isfinite(time))
    {
        reset();
        return;
    }
    interaction_.is_bending = true;
    take_bodies(bodies, eyes);
    age_trail(time, recovery);
    follow_bodies(time);
    extend_trail(time, recovery);
    trim_trail();
    lay_stamps(eyes, time, recovery);
}

void foliage_interactors::reset()
{
    bodies_.clear();
    trail_.clear();
    by_body_.clear();
    has_trail_time_ = false;
    interaction_.clear();
    interaction_.is_bending = false;
}

void foliage_interactors::take_bodies(const std::vector<foliage_interaction_body>& bodies,
                                      hpp::span<const math::vec3> eyes)
{
    bodies_.clear();
    std::copy_if(bodies.begin(), bodies.end(), std::back_inserter(bodies_), &is_interacting_body);
    // More bodies than it takes: the ones nearest a camera, where the bending shows; without one, the same ones from
    // frame to frame.
    if(bodies_.size() > FOLIAGE_INTERACTION_BODIES && eyes.empty())
    {
        std::sort(bodies_.begin(),
                  bodies_.end(),
                  [](const foliage_interaction_body& lhs, const foliage_interaction_body& rhs)
                  {
                      return lhs.id < rhs.id;
                  });
    }
    else if(bodies_.size() > FOLIAGE_INTERACTION_BODIES)
    {
        std::nth_element(bodies_.begin(),
                         bodies_.begin() + FOLIAGE_INTERACTION_BODIES,
                         bodies_.end(),
                         [&](const foliage_interaction_body& lhs, const foliage_interaction_body& rhs)
                         {
                             return get_interaction_eye_distance(get_interaction_body_middle(lhs), eyes) <
                                    get_interaction_eye_distance(get_interaction_body_middle(rhs), eyes);
                         });
    }
    bodies_.resize(std::min<size_t>(bodies_.size(), FOLIAGE_INTERACTION_BODIES));
    std::sort(bodies_.begin(),
              bodies_.end(),
              [](const foliage_interaction_body& lhs, const foliage_interaction_body& rhs)
              {
                  return lhs.id < rhs.id;
              });
}

void foliage_interactors::age_trail(double time, float recovery)
{
    // The game time went back: the trails are from a later time.
    if(has_trail_time_ && time < last_trail_time_)
    {
        trail_.clear();
        has_trail_time_ = false;
    }
    // A body that went leaves its live point where it was last seen; points that faded out leave the trails.
    for(auto& point : trail_)
    {
        const auto body = std::lower_bound(bodies_.begin(),
                                           bodies_.end(),
                                           point.body.id,
                                           [](const foliage_interaction_body& lhs, uint64_t id)
                                           {
                                               return lhs.id < id;
                                           });
        const bool is_there = body != bodies_.end() && body->id == point.body.id;
        point.ends = point.ends || (point.is_live && !is_there);
        point.is_live = point.is_live && is_there;
        point.is_held = false;
    }
    trail_.erase(std::remove_if(trail_.begin(),
                                trail_.end(),
                                [&](const trail_point& point)
                                {
                                    return !point.is_live && !(time - point.time < double(recovery));
                                }),
                 trail_.end());
}

void foliage_interactors::sort_trail()
{
    by_body_.resize(trail_.size());
    for(uint32_t i = 0; i < uint32_t(trail_.size()); ++i)
    {
        by_body_[i] = i;
    }
    // Each body's points stay in the order they were laid, oldest first.
    std::stable_sort(by_body_.begin(),
                     by_body_.end(),
                     [&](uint32_t lhs, uint32_t rhs)
                     {
                         return trail_[lhs].body.id < trail_[rhs].body.id;
                     });
}

void foliage_interactors::follow_bodies(double time)
{
    sort_trail();
    const size_t laid = trail_.size();
    for(const auto& body : bodies_)
    {
        const auto first = std::lower_bound(by_body_.begin(),
                                            by_body_.end(),
                                            body.id,
                                            [&](uint32_t index, uint64_t id)
                                            {
                                                return trail_[index].body.id < id;
                                            });
        const auto last = std::upper_bound(first,
                                           by_body_.end(),
                                           body.id,
                                           [&](uint64_t id, uint32_t index)
                                           {
                                               return id < trail_[index].body.id;
                                           });
        const bool has_live = first != last && trail_[*(last - 1)].is_live;
        // A body that jumped ends its trail where it was.
        const auto is_jump = [&](const trail_point& live)
        {
            const float frame = float(std::max(time - live.time, 0.0));
            return math::distance(get_interaction_body_middle(live.body), get_interaction_body_middle(body)) >
                   FOLIAGE_INTERACTION_JUMP + FOLIAGE_INTERACTION_JUMP_SPEED * frame;
        };
        if(has_live && is_jump(trail_[*(last - 1)]))
        {
            trail_[*(last - 1)].is_live = false;
            trail_[*(last - 1)].ends = true;
        }
        if(!has_live || trail_[*(last - 1)].ends)
        {
            // A body seen for the first time, back or after a jump, starts a trail where it is.
            trail_.push_back({body, time, false, true, false});
            trail_.push_back({body, time, true, false, false});
            continue;
        }
        auto& live = trail_[*(last - 1)];
        live.body = body;
        live.time = time;
        // The newest point of the body's trail stays fresh while the body lies on it.
        if(last - first > 1 && !trail_[*(last - 2)].ends)
        {
            auto& newest = trail_[*(last - 2)];
            newest.is_held = is_under_interaction_body(get_interaction_body_middle(newest.body), body);
            newest.time = newest.is_held ? time : newest.time;
        }
    }
    if(trail_.size() != laid)
    {
        sort_trail();
    }
}

void foliage_interactors::extend_trail(double time, float recovery)
{
    const double step =
        std::max(double(recovery) / FOLIAGE_INTERACTION_TRAIL_RUNS, double(FOLIAGE_INTERACTION_TRAIL_STEP));
    const bool is_step = !has_trail_time_ || time - last_trail_time_ >= step;
    if(!is_step)
    {
        return;
    }
    // A body that moved off the newest point of its trail leaves its live point there as a new one and follows on.
    const size_t laid = trail_.size();
    for(size_t i = 0; i < by_body_.size(); ++i)
    {
        auto& point = trail_[by_body_[i]];
        const bool is_held_newest =
            i > 0 && trail_[by_body_[i - 1]].body.id == point.body.id && trail_[by_body_[i - 1]].is_held;
        if(!point.is_live || is_held_newest)
        {
            continue;
        }
        point.is_live = false;
        point.is_held = true;
        const auto body = point.body;
        trail_.push_back({body, time, true, false, false});
    }
    if(trail_.size() != laid)
    {
        sort_trail();
    }
    last_trail_time_ = time;
    has_trail_time_ = true;
}

void foliage_interactors::trim_trail()
{
    if(trail_.size() <= FOLIAGE_INTERACTION_TRAIL_POINTS)
    {
        return;
    }
    // The oldest points no body lies on leave first: the trails shorten from their ends.
    std::vector<std::pair<double, uint32_t>> oldest;
    for(uint32_t i = 0; i < uint32_t(trail_.size()); ++i)
    {
        if(!trail_[i].is_live && !trail_[i].is_held)
        {
            oldest.emplace_back(trail_[i].time, i);
        }
    }
    const size_t excess = std::min(trail_.size() - FOLIAGE_INTERACTION_TRAIL_POINTS, oldest.size());
    std::nth_element(oldest.begin(), oldest.begin() + std::ptrdiff_t(excess), oldest.end());
    std::vector<uint8_t> leaves(trail_.size(), 0);
    for(size_t i = 0; i < excess; ++i)
    {
        leaves[oldest[i].second] = 1;
    }
    size_t kept = 0;
    for(size_t i = 0; i < trail_.size(); ++i)
    {
        if(leaves[i] == 0)
        {
            trail_[kept++] = trail_[i];
        }
    }
    trail_.resize(kept);
    sort_trail();
}

void foliage_interactors::lay_stamps(hpp::span<const math::vec3> eyes, double time, float recovery)
{
    interaction_.clear();
    const auto add = [&](const foliage_interaction_stamp& stamp)
    {
        interaction_.stamps.push_back(stamp);
        count_interaction_stamp(interaction_, stamp);
    };
    for(const auto& body : bodies_)
    {
        add({body.base, body.radius, 1.0f, body.height, body.run, body.is_flat});
    }
    // Each point no body lies on stamps the run to the next point of its body's trail, fading with its age; the last
    // point of a body that went stamps where it was.
    trail_stamps_.clear();
    for(size_t i = 0; i < by_body_.size(); ++i)
    {
        const auto& point = trail_[by_body_[i]];
        // Plants stay pressed at first and stand up faster toward the end of the recovery.
        const float age = float(time - point.time) / recovery;
        const float weight = 1.0f - age * age;
        if(point.is_live || point.is_held || !(weight > 0.0f))
        {
            continue;
        }
        const bool has_next =
            !point.ends && i + 1 < by_body_.size() && trail_[by_body_[i + 1]].body.id == point.body.id;
        trail_stamps_.push_back(
            make_trail_stamp(point.body, has_next ? &trail_[by_body_[i + 1]].body : nullptr, std::min(weight, 1.0f)));
    }
    // More than it takes: the ones nearest a camera, where the bending shows; without one, the newest.
    const size_t room =
        FOLIAGE_INTERACTION_CANDIDATES - std::min<size_t>(interaction_.stamps.size(), FOLIAGE_INTERACTION_CANDIDATES);
    if(trail_stamps_.size() > room)
    {
        std::nth_element(trail_stamps_.begin(),
                         trail_stamps_.begin() + std::ptrdiff_t(room),
                         trail_stamps_.end(),
                         [&](const foliage_interaction_stamp& lhs, const foliage_interaction_stamp& rhs)
                         {
                             return eyes.empty() ? lhs.weight > rhs.weight
                                                 : get_interaction_eye_distance(lhs.position, eyes) <
                                                       get_interaction_eye_distance(rhs.position, eyes);
                         });
    }
    trail_stamps_.resize(std::min(trail_stamps_.size(), room));
    for(const auto& stamp : trail_stamps_)
    {
        add(stamp);
    }
}

} // namespace unravel
