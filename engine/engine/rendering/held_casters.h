#pragma once

#include <engine/engine_export.h>

#include <math/math.h>

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace unravel
{
class mesh;

namespace shadow
{

/// What the maps of a light are to hold of a caster.
struct held_caster
{
    /// Differs when its shadow does.
    std::uint64_t content = 0;
    math::bbox bounds;
    /// The maps it is in, a bit each.
    std::uint8_t view_mask = 0;
    /// Its level of detail.
    std::uint32_t lod_index = 0;
};

/// How a caster's shadow was drawn.
struct caster_draw_info
{
    /// The mesh whose clusters it is to be drawn from once they are ready; null for none.
    const mesh* awaited = nullptr;
    /// It depends on the caster's level of detail.
    bool reads_lod = false;
    /// Some of it found no room.
    bool is_cut = false;
};

/**
 * @brief What a light's maps hold of each of its casters, by which a frame finds where they no longer show what they are to.
 *
 * Each frame that may have changed something gives all the casters: begin(), then note() or note_source() for each of them, then
 * finish(). Those that changed, came or went are then in get_touched(), with where they were and where they are.
 */
class ENGINE_EXPORT held_casters
{
public:
    /// Where a caster that changed is or was, and in which maps, a bit each.
    struct touched_box
    {
        math::bbox bounds;
        std::uint8_t view_mask = 0;
    };

    /// Forgets them all: nothing is known of the maps.
    void clear();
    /// Whether the maps hold what the last pass over the casters gave.
    auto is_known() const -> bool
    {
        return pass_ != 0;
    }

    /// Notes that the clusters of @p shape are ready: in the next pass what waited for them changed.
    void note_arrival(const mesh* shape);

    /// Starts a pass over the casters.
    /// @param kept_views The maps that are not drawn anew whole, a bit each: what changed is only asked of these.
    void begin(std::uint8_t kept_views);
    /// Takes the model at @p slot, a small number of its own. One the maps are to hold nothing of need not be given.
    void note(std::uint32_t slot, const held_caster& caster);
    /// Takes a caster that is no model. Nothing names one from frame to frame, so it is known by what it is: when that changes,
    /// one is gone and another came.
    void note_source(const held_caster& caster);
    /// Ends the pass: what was not given is gone.
    void finish();

    /// Where the last pass found changes.
    auto get_touched() const -> const std::vector<touched_box>&
    {
        return touched_;
    }

    /// Notes how the model at @p slot was drawn into some of its maps.
    void note_drawn(std::uint32_t slot, const caster_draw_info& info);

private:
    /// Small, as there is one for each model of a scene, so the box takes no more than its six numbers.
    struct entry
    {
        std::uint64_t content = 0;
        /// caster_draw_info::awaited.
        const mesh* awaited = nullptr;
        float box_min[3] = {};
        float box_max[3] = {};
        std::uint32_t lod_index = 0;
        /// The pass that gave it last.
        std::uint32_t pass = 0;
        std::uint8_t view_mask = 0;
        bool reads_lod = false;
    };

    void take(entry& held, const held_caster& caster);
    /// Whether the pass before this one gave @p held, and this one did not yet.
    auto is_left(const entry& held) const -> bool;
    /// Whether what the maps hold of a caster in @p held is what they are to hold of @p caster, but for which maps those are.
    auto is_same(const entry& held, const held_caster& caster) const -> bool;
    /// Notes that the maps @p view_mask no longer show what they are to where @p held is.
    void touch(const entry& held, std::uint8_t view_mask);

    /// By slot.
    std::vector<entry> models_;
    /// By a hash of their content and their box.
    std::unordered_map<std::uint64_t, entry> sources_;
    std::vector<touched_box> touched_;
    /// What note_arrival took since the last pass.
    std::vector<const mesh*> arrivals_;
    /// The pass under way or the last one; 0 before the first.
    std::uint32_t pass_ = 0;
    std::uint8_t kept_views_ = 0;
    /// How many casters this pass gave, and how many of those before it did that it has not.
    std::uint32_t count_ = 0;
    std::uint32_t left_count_ = 0;
};

} // namespace shadow
} // namespace unravel
