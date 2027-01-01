#pragma once

#include "format.h"
#include "vertex_decl.h"
#include <bgfx/bgfx.h>
#include <bgfx/embedded_shader.h>
#include <bx/allocator.h>
#include <bx/bounds.h>
#include <bx/string.h>
#include <hpp/optional.hpp>
#include <cstdint>
#include <functional>
#include <string>
#include <set>
#include <vector>

namespace gfx
{
/**/
bool init(bgfx::Init init_data);

/**/
void shutdown();

/**
 * @brief Whether the backend reported the graphics device lost since @ref init.
 *
 * bgfx renders with its Noop renderer from the end of that frame: the program runs on, keeps its state and draws
 * nothing until it starts the backend again. Set on the render thread; any thread may read it. The engine raises
 * events::on_graphics_device_lost from it.
 */
auto is_device_lost() -> bool;

/// Policy when @ref eviction::reclaim_for reports insufficient headroom before a GPU texture
/// allocation (render targets / compute-write surfaces).
enum class allocation_failure_policy : std::uint8_t
{
    warn_and_try,      ///< Log a warning and attempt the allocation anyway (default).
    skip_with_fallback ///< Skip the allocation; @ref texture::native_handle binds the fallback texture.
};

void set_allocation_failure_policy(allocation_failure_policy policy);
auto get_allocation_failure_policy() -> allocation_failure_policy;

/// Valid magenta 4x4 RGBA8 texture created during @ref init and destroyed in @ref shutdown. Returned
/// from @ref texture::native_handle when the resource has no live GPU handle.
auto fallback_texture() -> bgfx::TextureHandle;

/// Submits the frame (bgfx::frame) and returns its number, then does the graphics layer's per-frame
/// work: releasing the transient textures no run has borrowed lately (get_transient_pool), eviction
/// bookkeeping and delivering the texture readbacks that have landed. Logs an error when
/// a run is recording (@ref is_recording_run).
uint32_t frame(uint8_t _flags = BGFX_FRAME_NONE);

/**
 * @brief Marks the start of a run: one camera's render passes, with the probe faces it renders, its debug
 * shapes and its UI.
 *
 * Resources bgfx allocates for one frame (transient buffers and textures) end at the next frame, so nothing
 * submits a frame while a run records. Runs nest; each begin has one @ref end_run_recording. Use
 * render_pass::run_scope, which also keeps a run from running out of render pass ids.
 */
void begin_run_recording();

/// Marks the end of the run @ref begin_run_recording started.
void end_run_recording();

/// Whether a run is recording render passes now.
auto is_recording_run() -> bool;

/**
 * Directory for the renderer's binary cache (driver-compiled pipeline state, Vulkan pipeline
 * cache). Set BEFORE init. Empty (the default) disables caching. Without it, backends that
 * compile pipelines at first use (D3D12 especially) re-pay the full driver compilation of
 * every heavy shader on every launch - seconds of a single frame for a large compute chain.
 */
void set_cache_directory(const std::string& directory);

/**
 * Compute dispatch checked against the device the engine renders as (get_device_caps, a simulated one
 * included). bgfx checks its capabilities in debug builds only; on a device without compute this skips the
 * dispatch, discards the bindings set for it and logs the first skip of each program as an error: a pass
 * that submits without checking its render_feature.
 */
void dispatch(bgfx::ViewId _id,
              bgfx::ProgramHandle _handle,
              uint32_t _numX = 1,
              uint32_t _numY = 1,
              uint32_t _numZ = 1,
              uint8_t _flags = BGFX_DISCARD_ALL);

/// Indirect compute dispatch, skipped like @ref dispatch on a device without compute or indirect dispatch.
void dispatch_indirect(bgfx::ViewId _id,
                       bgfx::ProgramHandle _handle,
                       bgfx::IndirectBufferHandle _indirectHandle,
                       uint32_t _start = 0,
                       uint32_t _num = 1,
                       uint8_t _flags = BGFX_DISCARD_ALL);

/// Indirect draw @p _start of the buffer, skipped like @ref dispatch on a device without them. A call takes one: Intel's
/// Vulkan driver on Linux prepares several ahead with a shader of its own, which reads arguments that compute wrote in the same
/// frame at the wrong time, so draws go missing and the GPU can hang.
void submit_indirect(bgfx::ViewId _id,
                     bgfx::ProgramHandle _program,
                     bgfx::IndirectBufferHandle _indirectHandle,
                     uint32_t _start = 0,
                     uint32_t _depth = 0,
                     uint8_t _flags = BGFX_DISCARD_ALL);

//---------------------------------------------------------------------------
//---------------------------------------------------------------------------
//---------------------------------------------------------------------------
void set_trace_logger(const std::function<void(const std::string&, const char* _filePath, uint16_t _line)>& logger);
void set_info_logger(const std::function<void(const std::string&, const char* _filePath, uint16_t _line)>& logger);
void set_warning_logger(const std::function<void(const std::string&, const char* _filePath, uint16_t _line)>& logger);
void set_error_logger(const std::function<void(const std::string&, const char* _filePath, uint16_t _line)>& logger);
void set_debug_logger(const std::function<void(const std::string&, const char* _filePath, uint16_t _line)>& logger);

/// Emit a message through the logger callback registered for @p category ("trace", "debug",
/// "info", "warning", "error"). No-op when the host has not installed a callback for that
/// category. Used by the graphics layer (e.g. the eviction system) to surface messages through
/// the same channel bgfx uses, so the user only has to wire one logger up to the engine.
void log(const std::string& category,
         const std::string& log_msg,
         const char* _filePath = nullptr,
         uint16_t _line = 0);

/// Hooks for bgfx::CallbackI::profilerBegin / profilerBeginLiteral / profilerEnd. The graphics layer
/// only forwards events; pair nested begin/end and any token stack in the code that installs hooks.
using gfx_profiler_begin_hook =
    std::function<void(const char* name, uint32_t abgr, const char* file_path, uint16_t line)>;
using gfx_profiler_begin_literal_hook = gfx_profiler_begin_hook;
using gfx_profiler_end_hook = std::function<void()>;

void set_profiler_hooks(gfx_profiler_begin_hook on_begin,
                        gfx_profiler_begin_literal_hook on_begin_literal,
                        gfx_profiler_end_hook on_end);
void clear_profiler_hooks();

void frames(int _count, int32_t _flags = BGFX_FRAME_NONE);

/// One view's work in a frame: bgfx times a view's blits, compute dispatches and draws apart
/// (bgfx::ViewStatsType); these are their sums.
struct view_stats
{
    bgfx::ViewId view{};
    std::string name;
    /// CPU submit and GPU execute time, in milliseconds.
    double cpu_ms{};
    double gpu_ms{};
};

/// The views of @p stats in the order bgfx reports them, one entry per view whatever kinds of work it ran. A timer
/// whose frequency bgfx does not report gives 0.
auto get_view_stats(const bgfx::Stats& stats) -> std::vector<view_stats>;

/// The GPU time of the frame @p stats describe, in milliseconds; 0 where bgfx reports no GPU timer frequency.
auto get_frame_gpu_ms(const bgfx::Stats& stats) -> double;

/// True when the backend measures its GPU memory by type (bgfx::MemoryType): Direct3D 12, Vulkan and Metal do.
/// Elsewhere the texture and render target numbers are bgfx's estimates and the other types are not reported.
auto is_memory_measured_by_type(const bgfx::Stats& stats) -> bool;

/// The GPU memory of one type in @p stats, in bytes, or nothing when the backend does not report that type.
auto get_memory_used(const bgfx::Stats& stats, bgfx::MemoryType::Enum type) -> hpp::optional<std::uint64_t>;

/// The GPU memory bgfx keeps free in its pools for new resources, in bytes, or nothing when the backend does not
/// report it: Direct3D 12 and Vulkan do. It is part of gpuMemoryUsed and of the by-type numbers.
auto get_memory_pool_free(const bgfx::Stats& stats) -> hpp::optional<std::uint64_t>;

/// Camera views store reversed depth: the near plane at device depth 1, the far plane at 0, cleared to 0 and
/// tested nearer-is-greater. Shadow maps and GI card captures keep standard depth. Mirrored by DEPTH_NEAR / DEPTH_FAR
/// in engine_data/data/shaders/shaderlib.sh (suite "depth convention").
/// Device depth of a camera view's near plane.
constexpr float camera_near_depth = 1.0f;
/// Device depth of a camera view's far plane: what a camera's depth clears to, the depth of nothing drawn.
constexpr float camera_far_depth = 0.0f;
/// Camera-view depth test passing a fragment in front of the stored depth.
constexpr uint64_t depth_test_nearer = BGFX_STATE_DEPTH_TEST_GREATER;
/// Camera-view depth test passing a fragment in front of the stored depth or at it.
constexpr uint64_t depth_test_nearer_or_equal = BGFX_STATE_DEPTH_TEST_GEQUAL;
/// Camera-view depth test passing a fragment behind the stored depth or at it.
constexpr uint64_t depth_test_farther_or_equal = BGFX_STATE_DEPTH_TEST_LEQUAL;

float get_half_texel();
uint32_t get_max_blend_transforms();

uint64_t screen_quad(float dest_width, float dest_height, float depth = 0.0f, float width = 1.0f, float height = 1.0f);
uint64_t clip_quad(float depth = 0.0f, float width = 1.0f, float height = 1.0f);

/// Single large triangle covering the clip rect (same UV convention as @ref clip_quad).
/// Use for fullscreen passes that must not have a quad diagonal (e.g. SSIL half-res trace).
/// Returns 0 if transient VB allocation failed - fall back to @ref clip_quad in that case.
uint64_t clip_fullscreen_triangle(float depth = 0.0f, float width = 1.0f, float height = 1.0f);

struct clip_quad_def
{
    float depth = 0.0f;
    float width = 1.0f;
    float height = 1.0f;
    float offset_x = 0.0f;
    float offset_y = 0.0f;
    float uv_offset_x = 0.0f;
    float uv_offset_y = 0.0f;
    float uv_scaling_x = 1.0f;
    float uv_scaling_y = 1.0f;
};

uint64_t clip_quad_ex(const clip_quad_def& def);

void get_size_from_ratio(bgfx::BackbufferRatio::Enum _ratio, uint16_t& _width, uint16_t& _height);


const std::string& get_renderer_filename_extension(bgfx::RendererType::Enum _type);
const std::string& get_current_renderer_filename_extension();
const std::set<std::string>& get_renderer_platform_supported_filename_extensions();
bgfx::RendererType::Enum get_renderer_based_on_filename_extension(const std::string& _type);

bool check_avail_transient_buffers(uint32_t _numVertices,
                                   const bgfx::VertexLayout& _layout,
                                   uint32_t _numIndices,
                                   bool _index32 = false);
uint32_t get_render_frame();

/// Sets the draw's world matrix (uniform @c u_world). Skinned draws bind their bone palettes instead
/// (skinning_palette_buffer::bind).
void set_world_transform(const void* _mtx);

/// Previous-frame counterpart of @ref set_world_transform (uniform @c u_prev_world), consumed by
/// the velocity (motion vector) pass.
void set_prev_world_transform(const void* _mtx);

/// Sets the world position view @p _id draws around (@p _origin, three floats; the per-view uniform
/// @c u_view_origin). The view's matrices then hold no translation of their own: shaders subtract the
/// origin from absolute world positions before they meet the matrices, so the GPU works with offsets
/// from it and keeps their precision anywhere in the world. Every render_pass starts at the world
/// origin (0).
void set_view_origin(bgfx::ViewId _id, const float* _origin);

/// Sets the pixel view @p _id counts its dither patterns from (@p _pixel, two floats, whole pixels in [0, 16); the
/// per-view uniform @c u_view_dither_origin, read by @c viewIgn16x16 in shaderlib.sh). A shadow cascade that moves
/// over a fixed texel grid by whole texels sets where that grid starts in its map, so its casters' dither stays on the
/// world. Every render_pass starts at 0.
void set_view_dither_origin(bgfx::ViewId _id, const float* _pixel);

/// Estimate of GPU memory a texture occupies for eviction accounting. Matches bgfx's own texture
/// memory estimate (@ref texture_info::storageSize), with row-pitch uplift for
/// uncompressed formats (256-byte alignment) and a 4 KiB minimum for committed image allocations.
/// MSAA sample count from @p _flags is applied for render targets. True device occupancy comes from
/// @ref get_stats (gpuMemoryUsed / gpuMemoryMax); the eviction budget also carries a safety margin.
uint64_t estimate_texture_gpu_size(const bgfx::TextureInfo& _info, uint64_t _flags);


} // namespace gfx
