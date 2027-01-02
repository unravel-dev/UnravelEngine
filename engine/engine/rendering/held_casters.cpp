#include "held_casters.h"

#include <base/hash.hpp>

#include <algorithm>
#include <iterator>
#include <utility>

namespace unravel
{
namespace shadow
{

void held_casters::clear()
{
    models_.clear();
    sources_.clear();
    touched_.clear();
    arrivals_.clear();
    pass_ = 0;
    count_ = 0;
}

void held_casters::note_arrival(const mesh* shape)
{
    arrivals_.push_back(shape);
}

void held_casters::begin(std::uint8_t kept_views)
{
    ++pass_;
    kept_views_ = kept_views;
    left_count_ = std::exchange(count_, 0);
    touched_.clear();
}

void held_casters::note(std::uint32_t slot, const held_caster& caster)
{
    if(slot >= models_.size())
    {
        models_.resize(size_t(slot) + 1);
    }
    take(models_[slot], caster);
}

void held_casters::note_source(const held_caster& caster)
{
    size_t key = caster.content;
    for(int axis = 0; axis < 3; ++axis)
    {
        utils::hash_combine(key, caster.bounds.min[axis]);
        utils::hash_combine(key, caster.bounds.max[axis]);
    }
    auto& held = sources_[key];
    if(held.pass == pass_)
    {
        // Two that are the same show as one, in the maps of both.
        touch(held, std::uint8_t(caster.view_mask & ~std::exchange(held.view_mask, std::uint8_t(held.view_mask | caster.view_mask))));
        return;
    }
    take(held, caster);
}

auto held_casters::is_left(const entry& held) const -> bool
{
    return held.pass != 0 && held.pass + 1 == pass_;
}

auto held_casters::is_same(const entry& held, const held_caster& caster) const -> bool
{
    const bool has_arrived =
        held.awaited != nullptr && std::find(arrivals_.begin(), arrivals_.end(), held.awaited) != arrivals_.end();
    return held.content == caster.content && (held.lod_index == caster.lod_index || !held.reads_lod) && !has_arrived;
}

void held_casters::take(entry& held, const held_caster& caster)
{
    ++count_;
    const bool is_known = is_left(held);
    left_count_ -= is_known ? 1u : 0u;
    const bool keeps = is_known && is_same(held, caster);
    held.pass = pass_;
    held.lod_index = caster.lod_index;
    const std::uint8_t last_views = std::exchange(held.view_mask, caster.view_mask);
    if(keeps)
    {
        touch(held, last_views ^ caster.view_mask);
        return;
    }
    if(is_known)
    {
        touch(held, last_views);
    }
    held.content = caster.content;
    for(int axis = 0; axis < 3; ++axis)
    {
        held.box_min[axis] = caster.bounds.min[axis];
        held.box_max[axis] = caster.bounds.max[axis];
    }
    // Both are known once it is drawn, which it is in all its maps.
    held.reads_lod = false;
    held.awaited = nullptr;
    touch(held, caster.view_mask);
}

void held_casters::finish()
{
    arrivals_.clear();
    if(left_count_ == 0)
    {
        return;
    }
    for(const auto& held : models_)
    {
        if(is_left(held))
        {
            touch(held, held.view_mask);
        }
    }
    for(auto source = sources_.begin(); source != sources_.end();)
    {
        if(is_left(source->second))
        {
            touch(source->second, source->second.view_mask);
        }
        source = source->second.pass != pass_ ? sources_.erase(source) : std::next(source);
    }
}

void held_casters::note_drawn(std::uint32_t slot, const caster_draw_info& info)
{
    if(slot >= models_.size())
    {
        return;
    }
    auto& held = models_[slot];
    held.reads_lod = held.reads_lod || info.reads_lod;
    held.awaited = info.awaited != nullptr ? info.awaited : held.awaited;
    if(info.is_cut)
    {
        // No caster has this content, so the next pass draws it again.
        held.content = 0;
    }
}

void held_casters::touch(const entry& held, std::uint8_t view_mask)
{
    const auto kept = std::uint8_t(view_mask & kept_views_);
    if(kept == 0)
    {
        return;
    }
    const math::vec3 box_min(held.box_min[0], held.box_min[1], held.box_min[2]);
    const math::vec3 box_max(held.box_max[0], held.box_max[1], held.box_max[2]);
    touched_.push_back({math::bbox(box_min, box_max), kept});
}

} // namespace shadow
} // namespace unravel
