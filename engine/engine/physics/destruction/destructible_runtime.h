#pragma once

#include <engine/physics/destruction/destructible.h>
#include <engine/physics/destruction/destruction_graph.h>

#include <math/math.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <vector>

namespace unravel
{

/**
 * @struct destructible_island_state
 * @brief Where one island of a broken destructible is and what clears it away. Parallel to the graph's islands.
 *
 * An island's body carries the object's own frame (its origin and turn, without scale) as it moves: a piece of the
 * island is drawn at that frame times the object's scale.
 */
struct destructible_island_state
{
    /// The object frame on the island's body at the last step, and at the step before, in world space.
    math::vec3 position{0.0f};
    math::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    math::vec3 previous_position{0.0f};
    math::quat previous_rotation{1.0f, 0.0f, 0.0f, 0.0f};
    /// Meters per second of the island's center of mass at the last step.
    math::vec3 velocity{0.0f};
    /// Meters per second a new island's body starts with on top of the part it broke off: the push of the damage.
    math::vec3 launch_velocity{0.0f};
    /// Whether the island's body sleeps.
    bool asleep{false};
    /// Seconds since the island broke off.
    float age{0.0f};
    /// Seconds the island has slept for.
    float rest_time{0.0f};
    /// How large its pieces are drawn, 1 whole, 0 gone.
    float size{1.0f};
    /// The island collides only with what is not small debris of this object.
    bool is_small{false};
    /// The island's body exists in the running world.
    bool has_body{false};

    /// Puts the island at @p at_position and @p at_rotation for both steps, so it shows there without moving from
    /// anywhere.
    void place(const math::vec3& at_position, const math::quat& at_rotation)
    {
        position = at_position;
        previous_position = at_position;
        rotation = at_rotation;
        previous_rotation = at_rotation;
    }
};

/**
 * @struct destructible_drawn_island
 * @brief How the pieces of one island were last drawn: the island's frame at the object's scale and the size its
 *        pieces are drawn at, 0 for gone (then the frame is all zeros).
 */
struct destructible_drawn_island
{
    math::mat4 frame{0.0f};
    float size{0.0f};

    auto operator==(const destructible_drawn_island& other) const -> bool
    {
        return size == other.size && frame == other.frame;
    }
};

/**
 * @struct destructible_part_count
 * @brief The parts that broke off an object and are still there, and the pieces they hold.
 */
struct destructible_part_count
{
    std::uint32_t parts{0};
    std::uint32_t pieces{0};
};

/**
 * @struct destructible_break
 * @brief An island that broke off, for scripts (OnBreak) and the break effect.
 */
struct destructible_break
{
    /// Where its mass is centred, in world space.
    math::vec3 position{0.0f};
    /// Meters per second it starts moving with.
    math::vec3 velocity{0.0f};
    /// Kilograms.
    float mass{0.0f};
    /// Cubic meters, at the object's scale.
    float volume{0.0f};
    std::uint32_t piece_count{0};
};

/**
 * @struct destructible_runtime
 * @brief What a destructible keeps while it is damaged in play: never saved, dropped when play ends or the object is
 *        repaired. An object that was never damaged has none.
 */
struct destructible_runtime
{
    /// The asset the pieces come from, kept while the object is broken.
    std::shared_ptr<destructible> asset;
    destruction_graph graph;
    /// Per graph island.
    std::vector<destructible_island_state> islands;
    /// The object's scale when the run-time state was made: shapes and pieces keep it.
    math::vec3 scale{1.0f};
    /// Kilograms per cubic meter of the object's own volume (at scale 1).
    float density{0.0f};
    /// Breaks that happened since scripts last heard of them.
    std::vector<destructible_break> breaks;
    /// The pieces are drawn in place of the model.
    bool is_drawn_broken{false};
    /// The islands as the pieces were last drawn, and the island version then: while every island shows as it did,
    /// the pieces are not placed again.
    std::vector<destructible_drawn_island> drawn_islands;
    std::uint32_t drawn_version{0};
    /// Where the entity of a whole object that falls as one body was last placed: a script that moves it elsewhere
    /// moves the body.
    math::vec3 shown_position{0.0f};
    math::quat shown_rotation{1.0f, 0.0f, 0.0f, 0.0f};
    /// Counts changes to islands, so the backend knows to look at them.
    std::uint32_t version{0};
    /// The version the backend built bodies for.
    std::uint32_t built_version{0};
    /// Bonds broke since the weight the held part carries was last weighed against its material's Load Strength.
    bool needs_load_check{false};

    /// The island of every piece.
    auto get_island_of(std::uint32_t piece) const -> std::uint32_t
    {
        return graph.get_island_of(piece);
    }

    /// Whether island @p index holds pieces that are still there: it was not cleared away.
    auto is_live(std::size_t index) const -> bool
    {
        const auto& all = graph.get_islands();
        return index < all.size() && !all[index].removed;
    }

    /// Whether island @p index is being cleared away: it shrinks and has no body.
    auto is_clearing(std::size_t index) const -> bool
    {
        const auto& all = graph.get_islands();
        return index < all.size() && all[index].removed;
    }

    /// Whether island @p index broke off the object and is still there.
    auto is_broken_off(std::size_t index) const -> bool
    {
        const auto& all = graph.get_islands();
        return is_live(index) && all[index].parent != destruction_graph::npos;
    }

    /// The parts that broke off and are still there.
    auto count_broken_off() const -> destructible_part_count
    {
        destructible_part_count count;
        const auto& all = graph.get_islands();
        for(std::size_t i = 0; i < all.size(); ++i)
        {
            if(is_broken_off(i))
            {
                ++count.parts;
                count.pieces += static_cast<std::uint32_t>(all[i].pieces.size());
            }
        }
        return count;
    }

    /// Kilograms island @p index weighs.
    auto get_island_mass(std::size_t index) const -> float
    {
        const auto& all = graph.get_islands();
        return index < all.size() ? density * all[index].volume : 0.0f;
    }

    /// How much larger than at scale 1 the object's volumes are: what volumes in its own space are multiplied by.
    auto get_volume_scale() const -> float
    {
        return std::abs(scale.x * scale.y * scale.z);
    }

    /// The volume of island @p index at the object's scale, in cubic meters.
    auto get_island_volume(std::size_t index) const -> float
    {
        const auto& all = graph.get_islands();
        return index < all.size() ? all[index].volume * get_volume_scale() : 0.0f;
    }

    /// Where island @p index is now: its body's frame, or @p object's for an island that stands with the object.
    auto get_island_frame(std::size_t index, const destructible_frame& object) const -> destructible_frame
    {
        destructible_frame frame = object;
        frame.scale = scale;
        const auto& all = graph.get_islands();
        if(index < all.size() && index < islands.size() && !all[index].anchored)
        {
            frame.position = islands[index].position;
            frame.rotation = islands[index].rotation;
        }
        return frame;
    }

    /// Whether island @p index is a part that broke off, which clears away in time: it moves by physics and is not
    /// the object itself. The first island is the object while it keeps half the pieces or more, and a part like the
    /// others once a split leaves it fewer.
    auto is_debris(std::size_t index) const -> bool
    {
        const auto& all = graph.get_islands();
        if(index >= all.size() || all[index].anchored || all[index].removed)
        {
            return false;
        }
        if(index != 0)
        {
            return true;
        }
        const std::size_t piece_count = asset ? asset->pieces.size() : 0;
        return all.size() > 1 && all[0].pieces.size() * 2 < piece_count;
    }
};

} // namespace unravel
