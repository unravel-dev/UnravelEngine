#pragma once

#include "frame_buffer.h"
#include "texture.h"
#include <cstddef>
#include <cstdint>
#include <vector>

namespace gfx
{

/**
 * @brief Textures lent out by desc, and frame buffers over them, shared by every render view.
 *
 * A texture is free when nothing outside the pool holds it: a borrower keeps the texture::ptr it got for as long
 * as it records uses of the texture, and the next acquire of an equal desc, from any view, gets the texture back
 * once every copy outside the pool is gone. A frame buffer the pool caches over a texture does not hold it while
 * nothing outside the pool holds that frame buffer. Holding a texture too long only costs memory (the pool creates
 * another one); it never hands one texture to two borrowers at once.
 *
 * Reuse within a frame is safe because runs record one after another, passes record in view order, and no frame
 * is submitted while a run records (gfx::is_recording_run): a texture dropped after its last recorded use is only
 * lent to work recorded, and therefore executed, after that use. A blit into a borrowed texture must not share a
 * view with the previous borrower's reads, since bgfx runs a view's blits before its draws.
 *
 * Contents are undefined on acquire: a borrower writes every texel it reads. Not thread safe: the pool is used on
 * the thread that records render passes.
 */
class texture_pool
{
public:
    /// Frames a free texture or frame buffer may go unacquired before release_unused() destroys it. Short on
    /// purpose: a resize creates a new size every frame, and each stale size lingers this long.
    static constexpr uint32_t default_max_idle_frames = 2;

    /**
     * @brief Lends a free texture equal to @p desc, creating one when none is free.
     *
     * Free textures are searched in the order they were created, so a run that borrows the same descs in the same
     * order each frame gets the same textures back. A texture whose creation failed is returned without being
     * pooled, so a later acquire tries again.
     */
    auto acquire(const texture_desc& desc) -> texture::ptr;

    /**
     * @brief Returns a frame buffer over exactly @p attachments, creating it when the pool has none.
     *
     * Frame buffers are cached by their attachments, so a run that borrows the same textures each frame finds the
     * same frame buffer. Attachments may be any textures, borrowed or not; a cached frame buffer keeps them alive
     * until it expires, so a kept texture rebuilt on a resize lives on for the idle window. A frame buffer whose
     * creation failed is returned without being cached.
     */
    auto acquire_frame_buffer(const std::vector<fbo_attachment>& attachments) -> frame_buffer::ptr;

    /// Destroys every free texture and every frame buffer nothing outside the pool holds, when not acquired for
    /// more than @p max_idle_frames.
    void release_unused(uint32_t current_frame, uint32_t max_idle_frames = default_max_idle_frames);

    /// Drops everything the pool holds. Borrowers keep what they hold.
    void clear();

    /// Textures the pool owns, lent out or free.
    [[nodiscard]] auto get_entry_count() const -> std::size_t;

    /// Frame buffers the pool caches.
    [[nodiscard]] auto get_frame_buffer_count() const -> std::size_t;

private:
    struct entry
    {
        texture::ptr tex;
        uint32_t last_used_frame{0};
    };

    struct cached_frame_buffer
    {
        frame_buffer::ptr fbo;
        uint32_t last_used_frame{0};
    };

    /// Whether nothing outside the pool holds @p tex.
    [[nodiscard]] auto is_free(const texture::ptr& tex) const -> bool;

    std::vector<entry> entries_;
    std::vector<cached_frame_buffer> frame_buffers_;
};

/// The pool every render view borrows its transient textures and frame buffers from. gfx::frame() releases what
/// it no longer needs and gfx::shutdown() clears it.
auto get_transient_pool() -> texture_pool&;

} // namespace gfx
