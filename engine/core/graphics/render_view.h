#pragma once

#include "frame_buffer.h"
#include "texture_pool.h"
#include <base/basetypes.hpp>
#include <base/hash.hpp>
#include <context/context.hpp>
#include <functional>
#include <hpp/string_view.hpp>
#include <map>
#include <vector>

namespace gfx
{


class render_view
{
public:
    /// Frames an entry may go unaccessed before release_unused() drops it. Generous on
    /// purpose: a feature in use touches its entries every frame, so only targets of a
    /// disabled or idle feature ever reach the window.
    static constexpr uint32_t default_max_idle_frames = 240;

    /// Runs right after tex_acquire(id, desc, ...) (re)builds a texture.
    using texture_created_callback = std::function<void(const texture::ptr&)>;

    /**
     * @brief Returns the (possibly null) entry slot for @p id, creating the slot when absent.
     *
     * @param auto_collect Whether release_unused() may drop the entry once it goes
     * unaccessed for the idle window (the default). Pass false for resources whose
     * absence their consumers cannot detect or regenerate -- a reflection probe's
     * product cubemaps go unaccessed for as long as the probe is frustum-culled, and
     * the bake bookkeeping would not know to rebuild them. The flag is part of the
     * entry's description and is applied on every call: owning call sites for a key
     * must agree on it, the same way they must agree on size and format.
     */
    auto tex_acquire(const hpp::string_view& id, bool auto_collect = true) -> texture::ptr&;

    /**
     * @brief Returns the texture named @p id, built from @p desc when it is missing or was built
     * from a different desc.
     *
     * The desc is the whole description of the texture: owning call sites for a key must agree
     * on it, and a change rebuilds the texture (contents lost). A framebuffer holding the old
     * texture keeps rendering into it until rebuilt; compare its attachments with the returned
     * texture.
     *
     * @param on_create Runs only after a (re)build, with the new texture: seed its contents,
     * reset per-view state that describes them.
     * @param auto_collect See tex_acquire(id, auto_collect).
     */
    auto tex_acquire(const hpp::string_view& id,
                     const texture_desc& desc,
                     const texture_created_callback& on_create = {},
                     bool auto_collect = true) -> const texture::ptr&;

    /**
     * @brief Returns the texture named @p id for the current run of this view, borrowed from the shared
     * transient pool (get_transient_pool()).
     *
     * For targets written and read within one run. The entry ends with the run (end_run()) and its texture
     * goes back to the pool, where the next run of any view may borrow it. A repeat call in the run returns
     * the same texture; a call with another desc borrows another, and the first stays the run's until the run
     * ends. Contents are undefined, often another view's image: write or clear every texel that is read.
     * A transient and a kept entry never share a name (asserted).
     */
    auto tex_acquire_transient(const hpp::string_view& id, const texture_desc& desc) -> const texture::ptr&;

    /**
     * @brief Names @p tex @p id for the current run: lookups find it until the run ends.
     *
     * For a result a later pass picks up by name: its presence then means it was made this run. @p tex may be
     * any texture, kept or transient. A null @p tex drops the name.
     */
    void tex_publish(const hpp::string_view& id, const texture::ptr& tex);

    /// Returns the texture named @p id, or null when there is none. Counts as an access.
    auto tex_find(const hpp::string_view& id) const -> const texture::ptr&;

    /// Returns the texture named @p id, which must exist (asserted). Counts as an access.
    auto tex_get(const hpp::string_view& id) const -> const texture::ptr&;

    /**
     * @brief Returns the (possibly null) entry slot for @p id, creating the slot when absent.
     *
     * @param auto_collect See tex_acquire(id, auto_collect).
     */
    auto fbo_acquire(const hpp::string_view& id, bool auto_collect = true) -> frame_buffer::ptr&;

    /**
     * @brief Returns the framebuffer named @p id for the current run, attached to exactly @p attachments.
     *
     * The frame buffer comes from the shared transient pool's cache, so a run that attaches the same textures
     * each frame gets the same frame buffer. Attachments may mix transient and kept textures. The entry ends
     * with the run like a transient texture.
     */
    auto fbo_acquire_transient(const hpp::string_view& id, const std::vector<texture::ptr>& attachments)
        -> const frame_buffer::ptr&;
    auto fbo_acquire_transient(const hpp::string_view& id, const std::vector<fbo_attachment>& attachments)
        -> const frame_buffer::ptr&;

    /// Returns the framebuffer named @p id, or null when there is none. Counts as an access.
    auto fbo_find(const hpp::string_view& id) const -> const frame_buffer::ptr&;

    /// Returns the framebuffer named @p id, which must exist (asserted). Counts as an access.
    auto fbo_get(const hpp::string_view& id) const -> const frame_buffer::ptr&;

    /// Drops the framebuffer named @p id, if any. A transient one stays the run's until the run ends.
    void fbo_remove(const hpp::string_view& id);

    /// Drops the texture named @p id, if any. A transient one stays the run's until the run ends.
    void tex_remove(const hpp::string_view& id);

    /**
     * @brief Ends the current run of this view: every transient entry and publication goes, and their
     * textures and frame buffers return to the shared pool.
     *
     * The owner of the run calls it once the run's last pass has recorded.
     */
    void end_run();

    /**
     * @brief Drops every texture/framebuffer entry that has not been accessed for
     * @p max_idle_frames, releasing the GPU resources with it.
     *
     * Every accessor above counts as an access, the const gets included, and using a
     * framebuffer counts as using its attachment textures: a texture entry referenced
     * by a live fbo inherits that fbo entry's stamp, so a texture reached only through
     * its fbo (created once, attached, then always bound via the fbo) ages IN LOCKSTEP
     * with the fbo and the pair expires in the same call. It can neither die before
     * the fbo -- which would not free it (the fbo's strong attachment reference keeps
     * it alive) but WOULD desync the name, handing the next tex_acquire a second
     * texture while the fbo still renders into the old one -- nor outlive it, which
     * would open a window where a creation site keyed on the texture's validity finds
     * a healthy texture next to a null fbo slot and hands its caller the null.
     *
     * Entries created with auto_collect = false are never dropped here, and their fbo
     * attachments stay permanently refreshed. The OWNER of the view decides whether
     * and when to call this (typically its component's per-frame update): lifetime is
     * a per-view concern. Transient entries end with their run instead (end_run()).
     */
    void release_unused(uint32_t current_frame, uint32_t max_idle_frames = default_max_idle_frames);

    /**
     * @brief Counts every texture and framebuffer entry whose id starts with @p prefix as
     * accessed this frame.
     *
     * For a feature that keeps its targets across frames without binding them (a held
     * result): without the stamp, release_unused() drops them once the hold outlasts the
     * idle window, and the feature resumes on fresh targets with no history.
     */
    void touch_prefixed(const hpp::string_view& prefix);

    /**
     * @brief Arbitrary per-view state, keyed by name.
     *
     * Textures and framebuffers live per view because they are sized to the viewport. The same
     * argument applies to anything else a pass must not share between cameras -- a camera-centred
     * cascade, a history index, an accumulation counter -- but those are not textures, and several
     * cameras need instances of IDENTICAL type, which a type-keyed store cannot express.
     *
     * Untyped from this library's point of view, on purpose. A render view has no business knowing
     * what an engine feature parks in it, and moving engine types into the graphics library to give
     * them a home would invert the dependency. The name is the whole contract.
     */
    auto data() -> rtti::named_context&
    {
        return data_;
    }

    auto data() const -> const rtti::named_context&
    {
        return data_;
    }

private:
    /// Moves the run's transient texture named @p id, if any, to the retired ones.
    void retire_transient_texture(const hpp::string_view& id);

    template<typename T>
    struct slot
    {
        T ptr{};
        /// Mutable: the const gets are logically reads of the resource and must still
        /// count as an access for release_unused().
        mutable uint32_t last_used_frame{0};
        /// Whether release_unused() may drop this entry once it idles past the window.
        bool auto_collect{true};
    };

    std::map<std::string, slot<texture::ptr>, std::less<>> textures_;
    std::map<std::string, slot<frame_buffer::ptr>, std::less<>> fbos_;
    /// Entries of the current run (tex_acquire_transient, tex_publish, fbo_acquire_transient).
    std::map<std::string, texture::ptr, std::less<>> transient_textures_;
    std::map<std::string, frame_buffer::ptr, std::less<>> transient_fbos_;
    /// What the run replaced or removed: held until the run ends, so nothing it recorded is lent again within it.
    std::vector<texture::ptr> retired_textures_;
    std::vector<frame_buffer::ptr> retired_fbos_;
    rtti::named_context data_;
};

} // namespace gfx
