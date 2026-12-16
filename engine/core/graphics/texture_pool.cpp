#include "texture_pool.h"
#include "graphics.h"
#include <algorithm>

namespace gfx
{
namespace
{

/// Whether @p fbo is attached to exactly @p attachments, in order.
auto has_attachments(const frame_buffer& fbo, const std::vector<fbo_attachment>& attachments) -> bool
{
    const auto& own = fbo.get_attachments();
    return std::equal(own.begin(),
                      own.end(),
                      attachments.begin(),
                      attachments.end(),
                      [](const fbo_attachment& lhs, const fbo_attachment& rhs)
                      {
                          return lhs.texture == rhs.texture && lhs.mip == rhs.mip && lhs.layer == rhs.layer &&
                                 lhs.generate_mips == rhs.generate_mips;
                      });
}

} // namespace

auto texture_pool::is_free(const texture::ptr& tex) const -> bool
{
    // Attachments of a cached frame buffer that only the pool holds are the pool's own references.
    long pool_references = 1;
    for(const auto& cached : frame_buffers_)
    {
        if(cached.fbo.use_count() != 1)
        {
            continue;
        }
        for(const auto& attachment : cached.fbo->get_attachments())
        {
            if(attachment.texture == tex)
            {
                ++pool_references;
            }
        }
    }
    return tex.use_count() == pool_references;
}

auto texture_pool::acquire(const texture_desc& desc) -> texture::ptr
{
    const uint32_t frame = get_render_frame();
    const auto it = std::find_if(entries_.begin(),
                                 entries_.end(),
                                 [&](const entry& candidate)
                                 {
                                     return candidate.tex->get_desc() == desc && is_free(candidate.tex);
                                 });
    if(it != entries_.end())
    {
        it->last_used_frame = frame;
        return it->tex;
    }
    auto tex = std::make_shared<texture>(desc);
    if(tex->is_valid())
    {
        entries_.push_back({tex, frame});
    }
    return tex;
}

auto texture_pool::acquire_frame_buffer(const std::vector<fbo_attachment>& attachments) -> frame_buffer::ptr
{
    const uint32_t frame = get_render_frame();
    const auto it = std::find_if(frame_buffers_.begin(),
                                 frame_buffers_.end(),
                                 [&](const cached_frame_buffer& candidate)
                                 {
                                     return has_attachments(*candidate.fbo, attachments);
                                 });
    if(it != frame_buffers_.end())
    {
        it->last_used_frame = frame;
        return it->fbo;
    }
    auto fbo = std::make_shared<frame_buffer>(attachments);
    if(fbo->is_valid())
    {
        frame_buffers_.push_back({fbo, frame});
    }
    return fbo;
}

void texture_pool::release_unused(uint32_t current_frame, uint32_t max_idle_frames)
{
    // Frame buffers first: an expired one lets go of its attachments, which may then expire in the same call.
    const auto is_expired_frame_buffer = [&](const cached_frame_buffer& candidate)
    {
        return candidate.fbo.use_count() == 1 && current_frame - candidate.last_used_frame > max_idle_frames;
    };
    frame_buffers_.erase(std::remove_if(frame_buffers_.begin(), frame_buffers_.end(), is_expired_frame_buffer),
                         frame_buffers_.end());

    const auto is_expired = [&](const entry& candidate)
    {
        return current_frame - candidate.last_used_frame > max_idle_frames && is_free(candidate.tex);
    };
    entries_.erase(std::remove_if(entries_.begin(), entries_.end(), is_expired), entries_.end());
}

void texture_pool::clear()
{
    frame_buffers_.clear();
    entries_.clear();
}

auto texture_pool::get_entry_count() const -> std::size_t
{
    return entries_.size();
}

auto texture_pool::get_frame_buffer_count() const -> std::size_t
{
    return frame_buffers_.size();
}

auto get_transient_pool() -> texture_pool&
{
    static texture_pool pool;
    return pool;
}

} // namespace gfx
