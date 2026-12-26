#pragma once
#include "frame_buffer.h"
#include <string>
#include <unordered_map>
#include <vector>

namespace gfx
{
struct render_pass
{
    static void push_scope(const char* name);
    static void pop_scope();

    struct scope
    {
        scope(const char* name)
        {
            push_scope(name);
        }
        ~scope()
        {
            pop_scope();
        }
    };

    /**
     * @brief Records one run (gfx::begin_run_recording) for as long as it lives.
     *
     * A frame that runs out of render pass ids is submitted part-way. The outermost run submits it first when
     * fewer ids are left than the largest run of this frame and the last took (512 at least), so the split falls
     * between two runs, not inside one. It then counts the ids the run takes. Nested runs do neither.
     */
    class run_scope
    {
    public:
        run_scope();
        ~run_scope();
        run_scope(const run_scope&) = delete;
        auto operator=(const run_scope&) -> run_scope& = delete;
        run_scope(run_scope&&) = delete;
        auto operator=(run_scope&&) -> run_scope& = delete;

    private:
        /// Whether no other run was recording when this one started.
        bool outermost_{false};
        /// The pass count and the frame when the run started.
        bgfx::ViewId first_pass_{0};
        uint32_t first_frame_{0};
    };

    //-----------------------------------------------------------------------------
    //  Name : render_pass ()
    /// <summary>
    ///
    ///
    ///
    /// </summary>
    //-----------------------------------------------------------------------------
    render_pass(const char* name);
    render_pass(bgfx::ViewId id, const char* name);


    //-----------------------------------------------------------------------------
    //  Name : bind ()
    /// <summary>
    ///
    ///
    ///
    /// </summary>
    //-----------------------------------------------------------------------------
    void bind(const frame_buffer* fb = nullptr) const;
    void touch() const;
    //-----------------------------------------------------------------------------
    //  Name : clear ()
    /// <summary>
    /// Clears the pass's targets. The default depth, 1, is the far plane of a standard-depth view (shadow maps); a
    /// camera view stores reversed depth and clears to gfx::camera_far_depth.
    /// </summary>
    //-----------------------------------------------------------------------------
    void clear(uint16_t _flags, uint32_t _rgba = 0x000000ff, float _depth = 1.0f, uint8_t _stencil = 0) const;

    //-----------------------------------------------------------------------------
    //  Name : clear ()
    /// <summary>
    ///
    ///
    ///
    /// </summary>
    //-----------------------------------------------------------------------------
    void clear() const;

    //-----------------------------------------------------------------------------
    //  Name : set_view_proj ()
    /// <summary>
    ///
    ///
    ///
    /// </summary>
    //-----------------------------------------------------------------------------
    void set_view_proj(const float* v, const float* p);

    /// Sets the view matrices @p v and @p p, which take positions as offsets from the world position @p origin (three
    /// floats), and that origin (gfx::set_view_origin).
    void set_view_proj(const float* v, const float* p, const float* origin);

    //-----------------------------------------------------------------------------
    //  Name : set_view_scissor ()
    /// <summary>
    ///
    ///
    ///
    /// </summary>
    //-----------------------------------------------------------------------------
    void set_view_scissor(uint16_t _x, uint16_t _y, uint16_t _width, uint16_t _height);
    void set_view_rect(uint16_t _x, uint16_t _y, uint16_t _width, uint16_t _height);
    /// Starts the next frame: ids are handed out from the first again, and the run sizes of the frame that
    /// ended become the last frame's.
    static void reset();

    //-----------------------------------------------------------------------------
    //  Name : get_pass ()
    /// <summary>
    ///
    ///
    ///
    /// </summary>
    //-----------------------------------------------------------------------------
    static auto get_max_pass_id() -> bgfx::ViewId;

    static auto get_last_frame_max_pass_id() -> bgfx::ViewId;

    /// The render pass ids this frame may still hand out before it runs out of them and is flushed part-way.
    static auto get_passes_left() -> bgfx::ViewId;

    /// Whether the frame can give @p count ids to work a run can go without (a light's shadow maps) and still has the
    /// ones a run is assumed to take at least.
    static auto can_spare_passes(bgfx::ViewId count) -> bool;

    /// The render pass ids this frame has handed out so far.
    static auto get_pass_count() -> bgfx::ViewId;
    ///
    bgfx::ViewId id;
};
} // namespace gfx
