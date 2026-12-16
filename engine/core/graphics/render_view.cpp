#include "render_view.h"
#include "graphics.h"
#include <algorithm>
#include <cassert>

namespace gfx
{

auto render_view::tex_acquire(const hpp::string_view& id, bool auto_collect) -> texture::ptr&
{
    assert(transient_textures_.find(id) == transient_textures_.end() && "A transient and a kept texture share a name");
    auto it = textures_.find(id);
    if(it == textures_.end())
    {
        it = textures_.emplace(std::string(id), slot<texture::ptr>{}).first;
    }
    it->second.last_used_frame = get_render_frame();
    it->second.auto_collect = auto_collect;
    return it->second.ptr;
}

auto render_view::tex_acquire(const hpp::string_view& id,
                              const texture_desc& desc,
                              const texture_created_callback& on_create,
                              bool auto_collect) -> const texture::ptr&
{
    auto& tex = tex_acquire(id, auto_collect);
    if(!needs_recreate(tex, desc))
    {
        return tex;
    }
    // Drop the slot's reference first: a texture nothing else holds is released before its
    // replacement is counted against the GPU memory budget.
    tex.reset();
    tex = std::make_shared<texture>(desc);
    if(on_create)
    {
        on_create(tex);
    }
    return tex;
}

auto render_view::tex_acquire_transient(const hpp::string_view& id, const texture_desc& desc) -> const texture::ptr&
{
    assert(textures_.find(id) == textures_.end() && "A transient and a kept texture share a name");
    auto it = transient_textures_.find(id);
    if(it == transient_textures_.end())
    {
        it = transient_textures_.emplace(std::string(id), texture::ptr{}).first;
    }
    auto& tex = it->second;
    if(tex && tex->get_desc() == desc)
    {
        return tex;
    }
    if(tex)
    {
        retired_textures_.push_back(std::move(tex));
    }
    tex = get_transient_pool().acquire(desc);
    return tex;
}

void render_view::tex_publish(const hpp::string_view& id, const texture::ptr& tex)
{
    assert(textures_.find(id) == textures_.end() && "A transient and a kept texture share a name");
    retire_transient_texture(id);
    if(tex)
    {
        transient_textures_.emplace(std::string(id), tex);
    }
}

auto render_view::tex_find(const hpp::string_view& id) const -> const texture::ptr&
{
    const auto transient = transient_textures_.find(id);
    if(transient != transient_textures_.end())
    {
        return transient->second;
    }
    auto it = textures_.find(id);
    if(it != textures_.end())
    {
        it->second.last_used_frame = get_render_frame();
        return it->second.ptr;
    }
    static const texture::ptr empty;
    return empty;
}

auto render_view::tex_get(const hpp::string_view& id) const -> const texture::ptr&
{
    const auto& tex = tex_find(id);
    assert(tex != nullptr && "Trying to get non existent element");
    return tex;
}

void render_view::retire_transient_texture(const hpp::string_view& id)
{
    auto it = transient_textures_.find(id);
    if(it != transient_textures_.end())
    {
        retired_textures_.push_back(std::move(it->second));
        transient_textures_.erase(it);
    }
}

void render_view::tex_remove(const hpp::string_view& id)
{
    retire_transient_texture(id);
    auto it = textures_.find(id);
    if(it != textures_.end())
    {
        textures_.erase(it);
    }
}

auto render_view::fbo_acquire(const hpp::string_view& id, bool auto_collect) -> frame_buffer::ptr&
{
    assert(transient_fbos_.find(id) == transient_fbos_.end() && "A transient and a kept frame buffer share a name");
    auto it = fbos_.find(id);
    if(it == fbos_.end())
    {
        it = fbos_.emplace(std::string(id), slot<frame_buffer::ptr>{}).first;
    }
    it->second.last_used_frame = get_render_frame();
    it->second.auto_collect = auto_collect;
    return it->second.ptr;
}

auto render_view::fbo_acquire_transient(const hpp::string_view& id, const std::vector<texture::ptr>& attachments)
    -> const frame_buffer::ptr&
{
    std::vector<fbo_attachment> full;
    full.reserve(attachments.size());
    for(const auto& tex : attachments)
    {
        // As frame_buffer::populate attaches a list of textures: mips are generated for color targets.
        full.push_back({.texture = tex, .generate_mips = tex && tex->info.format < bgfx::TextureFormat::UnknownDepth});
    }
    return fbo_acquire_transient(id, full);
}

auto render_view::fbo_acquire_transient(const hpp::string_view& id, const std::vector<fbo_attachment>& attachments)
    -> const frame_buffer::ptr&
{
    assert(fbos_.find(id) == fbos_.end() && "A transient and a kept frame buffer share a name");
    auto it = transient_fbos_.find(id);
    if(it == transient_fbos_.end())
    {
        it = transient_fbos_.emplace(std::string(id), frame_buffer::ptr{}).first;
    }
    auto& fbo = it->second;
    if(fbo)
    {
        const auto& own = fbo->get_attachments();
        const bool same = std::equal(own.begin(),
                                     own.end(),
                                     attachments.begin(),
                                     attachments.end(),
                                     [](const fbo_attachment& lhs, const fbo_attachment& rhs)
                                     {
                                         return lhs.texture == rhs.texture && lhs.mip == rhs.mip &&
                                                lhs.layer == rhs.layer && lhs.generate_mips == rhs.generate_mips;
                                     });
        if(same)
        {
            return fbo;
        }
        retired_fbos_.push_back(std::move(fbo));
    }
    fbo = get_transient_pool().acquire_frame_buffer(attachments);
    return fbo;
}

auto render_view::fbo_find(const hpp::string_view& id) const -> const frame_buffer::ptr&
{
    const auto transient = transient_fbos_.find(id);
    if(transient != transient_fbos_.end())
    {
        return transient->second;
    }
    auto it = fbos_.find(id);
    if(it != fbos_.end())
    {
        it->second.last_used_frame = get_render_frame();
        return it->second.ptr;
    }
    static const frame_buffer::ptr empty;
    return empty;
}

auto render_view::fbo_get(const hpp::string_view& id) const -> const frame_buffer::ptr&
{
    const auto& fbo = fbo_find(id);
    assert(fbo != nullptr && "Trying to get non existent element");
    return fbo;
}

void render_view::fbo_remove(const hpp::string_view& id)
{
    const auto transient = transient_fbos_.find(id);
    if(transient != transient_fbos_.end())
    {
        retired_fbos_.push_back(std::move(transient->second));
        transient_fbos_.erase(transient);
    }
    auto it = fbos_.find(id);
    if(it != fbos_.end())
    {
        fbos_.erase(it);
    }
}

void render_view::end_run()
{
    // Frame buffers first, so the pool sees their attachments free once the textures go too.
    transient_fbos_.clear();
    retired_fbos_.clear();
    transient_textures_.clear();
    retired_textures_.clear();
}

void render_view::touch_prefixed(const hpp::string_view& prefix)
{
    const uint32_t frame = get_render_frame();
    const auto stamp = [&](auto& entries)
    {
        // Ids sort lexicographically, so the prefixed ones are one contiguous run.
        for(auto it = entries.lower_bound(prefix);
            it != entries.end() && it->first.compare(0, prefix.size(), prefix.data(), prefix.size()) == 0;
            ++it)
        {
            it->second.last_used_frame = frame;
        }
    };
    stamp(textures_);
    stamp(fbos_);
}

void render_view::release_unused(uint32_t current_frame, uint32_t max_idle_frames)
{
    // Framebuffers first, so an expired fbo+texture pair cascades in one call: the fbo
    // entry goes, its strong attachment references drop, and the texture entry below no
    // longer counts as referenced.
    for(auto it = fbos_.begin(); it != fbos_.end();)
    {
        if(it->second.auto_collect && current_frame - it->second.last_used_frame > max_idle_frames)
        {
            it = fbos_.erase(it);
        }
        else
        {
            ++it;
        }
    }
    // Using an fbo is using its attachments (see the header for the desync this
    // prevents): a texture entry a surviving fbo references inherits the fbo's own
    // stamp, NOT current_frame. Stamping "now" would keep the texture fresh for as
    // long as the fbo entry exists, so the texture would outlive its fbo by one full
    // idle window after the fbo expires -- and a creation site re-entered in that gap
    // finds a valid texture next to a null fbo. Inheriting the stamp makes the pair
    // age in lockstep and expire in the same call. Permanent (auto_collect = false)
    // fbos keep the old guarantee: their attachments never age out.
    for(const auto& [fbo_name, fbo_slot] : fbos_)
    {
        if(!fbo_slot.ptr)
        {
            continue;
        }
        const uint32_t fbo_stamp = fbo_slot.auto_collect ? fbo_slot.last_used_frame : current_frame;
        for(const auto& att : fbo_slot.ptr->get_attachments())
        {
            if(!att.texture)
            {
                continue;
            }
            for(auto& [tex_name, tex_slot] : textures_)
            {
                if(tex_slot.ptr == att.texture)
                {
                    tex_slot.last_used_frame = std::max(tex_slot.last_used_frame, fbo_stamp);
                }
            }
        }
    }
    for(auto it = textures_.begin(); it != textures_.end();)
    {
        if(it->second.auto_collect && current_frame - it->second.last_used_frame > max_idle_frames)
        {
            it = textures_.erase(it);
        }
        else
        {
            ++it;
        }
    }
}

} // namespace gfx
