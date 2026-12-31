#include "graphics.h"
#include "bgfx/bgfx.h"
#include "device_caps.h"
#include "eviction.h"
#include "texture_pool.h"
#include "uniform.h"
#include "utils/bgfx_utils.h"
#include <bimg/bimg.h>
#include <bx/file.h>
#include <concurrency/threading_mode.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cstdarg>
#include <mutex>
#include <cstdio>
#include <hpp/filesystem.hpp>
#include <map>
namespace gfx
{
namespace
{
auto get_loggers() -> std::map<std::string, std::function<void(const std::string&, const char*, uint16_t)>>&
{
    static std::map<std::string, std::function<void(const std::string&, const char*, uint16_t)>> loggers;
    return loggers;
}

auto get_cache_directory() -> std::string&
{
    static std::string dir;
    return dir;
}

/// One file per cache id inside the configured directory; empty path when caching is off.
auto make_cache_path(uint64_t id) -> fs::path
{
    const auto& dir = get_cache_directory();
    if(dir.empty())
    {
        return {};
    }
    char name[32]{};
    std::snprintf(name, sizeof(name), "%016llx.bin", static_cast<unsigned long long>(id));
    return fs::path(dir) / name;
}

struct context_data
{
    bool initted = false;
    uint32_t frame{};
    /// Runs recording now, nested ones included.
    int run_recording_depth{0};

    bgfx::UniformHandle u_world{bgfx::kInvalidHandle};
    bgfx::UniformHandle u_prev_world{bgfx::kInvalidHandle};
    bgfx::UniformHandle u_view_origin{bgfx::kInvalidHandle};
    bgfx::UniformHandle u_view_dither_origin{bgfx::kInvalidHandle};
    bgfx::TextureHandle fallback_texture{bgfx::kInvalidHandle};
    allocation_failure_policy allocation_policy = allocation_failure_policy::skip_with_fallback;

} s_context;

/// Set by the backend's fatal callback, which runs on the render thread.
std::atomic<bool> s_device_lost{false};

auto create_fallback_texture() -> bgfx::TextureHandle
{
    constexpr std::uint16_t dim = 4;
    std::array<std::uint8_t, dim * dim * 4> pixels{};
    for(std::size_t i = 0; i < dim * dim; ++i)
    {
        pixels[i * 4 + 0] = 255;
        pixels[i * 4 + 1] = 0;
        pixels[i * 4 + 2] = 255;
        pixels[i * 4 + 3] = 255;
    }
    const bgfx::Memory* mem = bgfx::copy(pixels.data(), static_cast<std::uint32_t>(pixels.size()));
    return bgfx::createTexture2D(dim,
                                 dim,
                                 false,
                                 1,
                                 bgfx::TextureFormat::RGBA8,
                                 BGFX_TEXTURE_NONE | BGFX_SAMPLER_NONE,
                                 mem);
}

} // namespace

void set_trace_logger(const std::function<void(const std::string&, const char*, uint16_t)>& logger)
{
    get_loggers()["trace"] = logger;
}

void set_debug_logger(const std::function<void(const std::string&, const char*, uint16_t)>& logger)
{
    get_loggers()["debug"] = logger;
}

void set_info_logger(const std::function<void(const std::string&, const char*, uint16_t)>& logger)
{
    get_loggers()["info"] = logger;
}
void set_warning_logger(const std::function<void(const std::string&, const char*, uint16_t)>& logger)
{
    get_loggers()["warning"] = logger;
}
void set_error_logger(const std::function<void(const std::string&, const char*, uint16_t)>& logger)
{
    get_loggers()["error"] = logger;
}

void log(const std::string& category, const std::string& log_msg, const char* _filePath, uint16_t _line)
{
    if(get_loggers()[category])
    {
        get_loggers()[category](log_msg, _filePath, _line);
    }
}

namespace
{
struct profiler_hook_state
{
    gfx_profiler_begin_hook on_begin{};
    gfx_profiler_begin_literal_hook on_begin_literal{};
    gfx_profiler_end_hook on_end{};
};

auto profiler_hooks() -> profiler_hook_state&
{
    static profiler_hook_state s{};
    return s;
}

} // namespace

struct gfx_callback final : public bgfx::CallbackI
{
    ~gfx_callback() = default;

    /// bgfx starts every trace with "BGFX " and a BX_WARN with "BGFX WARN " (bgfx_p.h), and ends
    /// each one with a newline.
    static constexpr const char* warning_prefix = "BGFX WARN ";

    void traceVargs(const char* _filePath, uint16_t _line, const char* _format, va_list _argList) final
    {
        char temp[8192];
        const char* out = temp;
        std::string large;
        va_list args_copy;
        va_copy(args_copy, _argList);
        int32_t len = vsnprintf(temp, sizeof(temp), _format, _argList);
        if(len >= int32_t(sizeof(temp)))
        {
            large.resize(size_t(len));
            len = vsnprintf(large.data(), size_t(len) + 1, _format, args_copy);
            out = large.data();
        }
        va_end(args_copy);
        if(len < 0)
        {
            return;
        }
        const bx::StringView message = bx::strRTrimSpace(bx::StringView(out, len));
        if(bx::hasPrefix(message, warning_prefix))
        {
            const bx::StringView text = bx::strTrimPrefix(message, warning_prefix);
            log("warning", "BGFX " + std::string(text.getPtr(), text.getLength()), _filePath, _line);
        }
        else
        {
            log("debug", std::string(message.getPtr(), message.getLength()), _filePath, _line);
        }
    }

    void profilerBegin(const char* _name, uint32_t _abgr, const char* _filePath, uint16_t _line) final
    {
        if(const auto& fn = profiler_hooks().on_begin)
        {
            fn(_name, _abgr, _filePath, _line);
        }
    }

    void profilerBeginLiteral(const char* _name, uint32_t _abgr, const char* _filePath, uint16_t _line) final
    {
        if(const auto& fn = profiler_hooks().on_begin_literal)
        {
            fn(_name, _abgr, _filePath, _line);
        }
    }

    void profilerEnd() final
    {
        if(const auto& fn = profiler_hooks().on_end)
        {
            fn();
        }
    }
    void fatal(const char* _filePath, uint16_t _line, bgfx::Fatal::Enum _code, const char* _str) final
    {
        switch(_code)
        {
            case bgfx::Fatal::InvalidShader:
            {
                std::string error_msg = "[Invalid Shader] " + std::string(_str);
                log("error", error_msg, _filePath, _line);
                break;
            }
            case bgfx::Fatal::UnableToInitialize:
            {
                std::string error_msg = "[Unable To Initialize] " + std::string(_str);
                log("error", error_msg, _filePath, _line);
                break;
            }
            case bgfx::Fatal::UnableToCreateTexture:
            {
                std::string error_msg = "[Unable To Create Texture] " + std::string(_str);
                log("error", error_msg, _filePath, _line);
                break;
            }
            case bgfx::Fatal::DeviceLost:
            {
                s_device_lost = true;
                std::string error_msg = "[Device Lost] " + std::string(_str);
                log("error", error_msg, _filePath, _line);
                break;
            }
            case bgfx::Fatal::DebugCheck:
            {
                std::string error_msg = "[Debug Check] " + std::string(_str);
                log("error", error_msg, _filePath, _line);
                break;
            }
            default:
            {
                log("error", _str, _filePath, _line);
                break;
            }
        }

    }

    // Binary cache for driver-compiled pipeline state. Backends that compile pipelines at
    // first use (D3D12 especially) otherwise re-pay the full driver compilation of every
    // heavy shader on every launch - measured as a single ~30 second frame the first time a
    // large compute chain (GI) ran. A stale or mismatched blob is safe: the backends verify
    // and fall back to a fresh compile, then overwrite the entry.
    uint32_t cacheReadSize(uint64_t _id) final
    {
        const auto path = make_cache_path(_id);
        if(path.empty())
        {
            return 0;
        }
        fs::error_code ec;
        const auto size = fs::file_size(path, ec);
        return ec ? 0u : uint32_t(size);
    }

    bool cacheRead(uint64_t _id, void* _data, uint32_t _size) final
    {
        const auto path = make_cache_path(_id);
        if(path.empty())
        {
            return false;
        }
        std::FILE* file = std::fopen(path.string().c_str(), "rb");
        if(file == nullptr)
        {
            return false;
        }
        const size_t read = std::fread(_data, 1, _size, file);
        std::fclose(file);
        return read == _size;
    }

    void cacheWrite(uint64_t _id, const void* _data, uint32_t _size) final
    {
        const auto path = make_cache_path(_id);
        if(path.empty())
        {
            return;
        }
        std::FILE* file = std::fopen(path.string().c_str(), "wb");
        if(file == nullptr)
        {
            return;
        }
        std::fwrite(_data, 1, _size, file);
        std::fclose(file);
    }

    virtual void screenShot(			  
        const char* _filePath
        , uint32_t _width
        , uint32_t _height
        , uint32_t _pitch
        , bgfx::TextureFormat::Enum _format
        , const void* _data
        , uint32_t _size
        , bool _yflip) override
    {
        const std::string full_path = std::string(_filePath) + ".png";

        bx::FileWriter writer;
        if (bx::open(&writer, full_path.c_str()))
        {
            //if (image_type == ImageType::Png)
            {
                bimg::imageWritePng(&writer,
                                    _width,
                                    _height,
                                    _pitch,
                                    _data,
                                    static_cast<bimg::TextureFormat::Enum>(_format),
                                    _yflip,
                                    nullptr);
            }
            // else
            // {
            //     bimg::imageWriteTga(&writer, _width, _height, _pitch, _data, false, _yflip);
            // }

            bx::close(&writer);
        }
    }

    void captureBegin(uint32_t /*_width*/,
                      uint32_t /*_height*/,
                      uint32_t /*_pitch*/,
                      bgfx::TextureFormat::Enum /*_format*/,
                      bool /*_yflip*/) final
    {
    }

    void captureEnd() final
    {
    }

    void captureFrame(const void* /*_data*/, uint32_t /*_size*/) final
    {
    }
};

void set_profiler_hooks(gfx_profiler_begin_hook on_begin,
                        gfx_profiler_begin_literal_hook on_begin_literal,
                        gfx_profiler_end_hook on_end)
{
    auto& h = profiler_hooks();
    h.on_begin = std::move(on_begin);
    h.on_begin_literal = std::move(on_begin_literal);
    h.on_end = std::move(on_end);
}

void clear_profiler_hooks()
{
    auto& h = profiler_hooks();
    h.on_begin = {};
    h.on_begin_literal = {};
    h.on_end = {};
}

void shutdown()
{
    clear_profiler_hooks();
    if(s_context.initted)
    {
        finishReadbacks();
        get_transient_pool().clear();
        eviction::shutdown();
        if(bgfx::isValid(s_context.fallback_texture))
        {
            bgfx::destroy(s_context.fallback_texture);
            s_context.fallback_texture = {bgfx::kInvalidHandle};
        }
        deinit_uniform_cache();
        bgfx::destroy(s_context.u_world);
        bgfx::destroy(s_context.u_prev_world);
        bgfx::destroy(s_context.u_view_origin);
        bgfx::destroy(s_context.u_view_dither_origin);
        bgfx::shutdown();
    }
    s_context = {};
}

void set_cache_directory(const std::string& directory)
{
    auto& dir = get_cache_directory();
    dir = directory;
    if(!dir.empty())
    {
        fs::error_code ec;
        fs::create_directories(dir, ec);
        if(ec)
        {
            log("warning", "Failed to create the renderer cache directory: " + dir, __FILE__, __LINE__);
            dir.clear();
        }
    }
}

void set_allocation_failure_policy(allocation_failure_policy policy)
{
    s_context.allocation_policy = policy;
}

auto get_allocation_failure_policy() -> allocation_failure_policy
{
    return s_context.allocation_policy;
}

namespace
{
/// Logs the first skipped submission of each program: the pass that submitted it does not check its feature.
void report_skipped_submission(bgfx::ProgramHandle program, const char* submission)
{
    static std::mutex mutex;
    static std::set<uint16_t> reported_programs;
    std::lock_guard<std::mutex> lock(mutex);
    if(!reported_programs.insert(program.idx).second)
    {
        return;
    }
    log("error",
        std::string("A ") + submission + " of program " + std::to_string(program.idx) +
            " was skipped because the device cannot run it. The pass that submitted it does not check its rendering "
            "feature.",
        __FILE__,
        __LINE__);
}
} // namespace

void dispatch(bgfx::ViewId _id,
              bgfx::ProgramHandle _handle,
              uint32_t _numX,
              uint32_t _numY,
              uint32_t _numZ,
              uint8_t _flags)
{
    if(!get_device_caps().has_compute)
    {
        report_skipped_submission(_handle, "compute dispatch");
        bgfx::discard(_flags);
        return;
    }
    bgfx::dispatch(_id, _handle, _numX, _numY, _numZ, _flags);
}

void dispatch_indirect(bgfx::ViewId _id,
                       bgfx::ProgramHandle _handle,
                       bgfx::IndirectBufferHandle _indirectHandle,
                       uint32_t _start,
                       uint32_t _num,
                       uint8_t _flags)
{
    const auto& caps = get_device_caps();
    if(!caps.has_compute || !caps.has_dispatch_indirect)
    {
        report_skipped_submission(_handle, "indirect compute dispatch");
        bgfx::discard(_flags);
        return;
    }
    bgfx::dispatch(_id, _handle, _indirectHandle, _start, _num, _flags);
}

void submit_indirect(bgfx::ViewId _id,
                     bgfx::ProgramHandle _program,
                     bgfx::IndirectBufferHandle _indirectHandle,
                     uint32_t _start,
                     uint32_t _num,
                     uint32_t _depth,
                     uint8_t _flags)
{
    if(!get_device_caps().has_draw_indirect)
    {
        report_skipped_submission(_program, "indirect draw");
        bgfx::discard(_flags);
        return;
    }
    if(!get_device_caps().has_reliable_multi_draw)
    {
        // Every draw but the last keeps what is set for the next.
        for(; _num > 1; --_num, ++_start)
        {
            bgfx::submit(_id, _program, _indirectHandle, _start, 1, _depth, BGFX_DISCARD_NONE);
        }
    }
    bgfx::submit(_id, _program, _indirectHandle, _start, _num, _depth, _flags);
}

auto fallback_texture() -> bgfx::TextureHandle
{
    return s_context.fallback_texture;
}

bool init(bgfx::Init init_data)
{
    if(init_data.callback == nullptr)
    {
        static gfx_callback callback;
        init_data.callback = &callback;
    }
    s_context.frame = 0;
#if !UNRAVEL_PLATFORM_EMSCRIPTEN
    // Called before init, renderFrame keeps bgfx from starting its render thread: bgfx::frame then renders on
    // the calling thread, as the single-threaded mode needs. The browser's bgfx is built without a render thread.
    if(unravel::is_single_threaded())
    {
        bgfx::renderFrame();
    }
#endif
    s_device_lost = false;
    s_context.initted = bgfx::init(init_data);
    if(!s_context.initted)
    {
        log("error", "The graphics backend failed to start.", __FILE__, __LINE__);
        return false;
    }
    init_device_caps();
    s_context.u_world = bgfx::createUniform("u_world", bgfx::UniformType::Mat4);
    s_context.u_prev_world = bgfx::createUniform("u_prev_world", bgfx::UniformType::Mat4);
    s_context.u_view_origin = create_uniform("u_view_origin", bgfx::UniformFreq::View, bgfx::UniformType::Vec4);
    s_context.u_view_dither_origin =
        create_uniform("u_view_dither_origin", bgfx::UniformFreq::View, bgfx::UniformType::Vec4);

    bgfx::frame();
    // Initialize after the first frame so the backend has reported its GPU memory budget.
    switch(eviction::init())
    {
        case eviction::init_status::ok:
            log("info", "GPU resource eviction enabled.", __FILE__, __LINE__);
            break;
        case eviction::init_status::unnecessary:
            log("info", "GPU resource eviction disabled: backend does not need eviction.", __FILE__, __LINE__);
            break;
        case eviction::init_status::unsupported:
            log("info",
                "GPU resource eviction disabled: backend does not report a GPU memory budget.",
                __FILE__,
                __LINE__);
            break;
        case eviction::init_status::failed:
            log("warning", "GPU resource eviction failed to initialize.", __FILE__, __LINE__);
            break;
    }
    if(s_context.initted)
    {
        s_context.fallback_texture = create_fallback_texture();
        if(bgfx::isValid(s_context.fallback_texture))
        {
            bgfx::setName(s_context.fallback_texture, "gfx-fallback");
        }
    }
    return s_context.initted;
}

auto is_device_lost() -> bool
{
    return s_device_lost;
}

uint32_t frame(uint8_t _flags)
{
    if(is_recording_run())
    {
        log("error",
            "A frame was submitted while a camera run was recording, so the run is split across two frames.",
            __FILE__,
            __LINE__);
    }
    s_context.frame = bgfx::frame(_flags);
    get_transient_pool().release_unused(s_context.frame);
    eviction::set_frame(s_context.frame);
    eviction::clear_queued_allocations();
    deliverLandedReadbacks(s_context.frame);
    return s_context.frame;
}

void begin_run_recording()
{
    ++s_context.run_recording_depth;
}

void end_run_recording()
{
    assert(s_context.run_recording_depth > 0 && "end_run_recording without a begin");
    --s_context.run_recording_depth;
}

auto is_recording_run() -> bool
{
    return s_context.run_recording_depth > 0;
}

void frames(int _count, int32_t _flags)
{
    for(int i = 0; i < _count; ++i)
    {
        frame(_flags);
    }
}

auto get_view_stats(const bgfx::Stats& stats) -> std::vector<view_stats>
{
    const double cpu_to_ms = stats.cpuTimerFreq > 0 ? 1000.0 / static_cast<double>(stats.cpuTimerFreq) : 0.0;
    const double gpu_to_ms = stats.gpuTimerFreq > 0 ? 1000.0 / static_cast<double>(stats.gpuTimerFreq) : 0.0;
    std::vector<view_stats> views;
    for(uint16_t i = 0; i < stats.numViewStats; ++i)
    {
        const bgfx::ViewStats& work = stats.viewStats[i];
        // A view's kinds of work are usually reported together: its row is most often the last one.
        auto found = !views.empty() && views.back().view == work.view
                         ? std::prev(views.end())
                         : std::find_if(views.begin(),
                                        views.end(),
                                        [&work](const view_stats& view)
                                        {
                                            return view.view == work.view;
                                        });
        if(found == views.end())
        {
            views.push_back({work.view, work.name});
            found = std::prev(views.end());
        }
        found->cpu_ms += static_cast<double>(work.cpuTimeEnd - work.cpuTimeBegin) * cpu_to_ms;
        found->gpu_ms += static_cast<double>(work.gpuTimeEnd - work.gpuTimeBegin) * gpu_to_ms;
    }
    return views;
}

auto get_frame_gpu_ms(const bgfx::Stats& stats) -> double
{
    if(stats.gpuTimerFreq <= 0)
    {
        return 0.0;
    }
    return static_cast<double>(stats.gpuTimeEnd - stats.gpuTimeBegin) * 1000.0 / static_cast<double>(stats.gpuTimerFreq);
}

auto is_memory_measured_by_type(const bgfx::Stats& stats) -> bool
{
    // A renderer that measures its memory reports every type; bgfx alone fills only its texture and render target
    // estimates and marks the rest unreported, Internal among them.
    return get_memory_used(stats, bgfx::MemoryType::Internal).has_value();
}

namespace
{
/// A memory number of bgfx's stats in bytes, or nothing for the -INT64_MAX bgfx marks an unreported number with.
auto get_reported_memory(std::int64_t bytes) -> hpp::optional<std::uint64_t>
{
    if(bytes == -INT64_MAX)
    {
        return hpp::nullopt;
    }
    return static_cast<std::uint64_t>(std::max<std::int64_t>(0, bytes));
}
} // namespace

auto get_memory_used(const bgfx::Stats& stats, bgfx::MemoryType::Enum type) -> hpp::optional<std::uint64_t>
{
    return get_reported_memory(stats.gpuMemoryUsedByType[type]);
}

auto get_memory_pool_free(const bgfx::Stats& stats) -> hpp::optional<std::uint64_t>
{
    return get_reported_memory(stats.gpuMemoryReusable);
}

auto screen_quad(float dest_width, float dest_height, float depth, float width, float height) -> uint64_t
{
    float texture_half = get_half_texel();

    if(3 == getAvailTransientVertexBuffer(3, pos_texcoord0_vertex::get_layout()))
    {
        bgfx::TransientVertexBuffer vb;
        bgfx::allocTransientVertexBuffer(&vb, 3, pos_texcoord0_vertex::get_layout());
        auto vertex = reinterpret_cast<pos_texcoord0_vertex*>(vb.data);

        const float minx = -width;
        const float maxx = width;
        const float miny = 0.0f;
        const float maxy = height * 2.0f;

        const float texel_half_w = texture_half / dest_width;
        const float texel_half_h = texture_half / dest_height;
        const float minu = -1.0f + texel_half_w;
        const float maxu = 1.0f + texel_half_h;

        const float zz = depth;

        const float minv = texel_half_h;
        const float maxv = 2.0f + texel_half_h;

        vertex[0].x = minx;
        vertex[0].y = miny;
        vertex[0].z = zz;
        vertex[0].u = minu;
        vertex[0].v = minv;

        vertex[1].x = maxx;
        vertex[1].y = miny;
        vertex[1].z = zz;
        vertex[1].u = maxu;
        vertex[1].v = minv;

        vertex[2].x = maxx;
        vertex[2].y = maxy;
        vertex[2].z = zz;
        vertex[2].u = maxu;
        vertex[2].v = maxv;

        bgfx::setVertexBuffer(0, &vb);
    }

    return 0;
}

auto clip_fullscreen_triangle(float depth, float width, float height) -> uint64_t
{
    if(3 != getAvailTransientVertexBuffer(3, pos_texcoord0_vertex::get_layout()))
    {
        return 0;
    }

    bgfx::TransientVertexBuffer vb;
    bgfx::allocTransientVertexBuffer(&vb, 3, pos_texcoord0_vertex::get_layout());
    auto vertex = reinterpret_cast<pos_texcoord0_vertex*>(vb.data);

    const float minx = -width;
    const float maxx = width;
    const float miny = -height;
    const float maxy = height;

    const float minu = 0.0f;
    const float maxu = 1.0f;

    const float zz = depth;

    const float minv = 1.0f;
    const float maxv = 0.0f;

    // One triangle covering [-width,width] x [-height,height] with extrapolated UVs (no quad diagonal).
    // v0: BL, v1: bottom edge extrapolated past BR, v2: left edge extrapolated past TL.
    vertex[0].x = minx;
    vertex[0].y = miny;
    vertex[0].z = zz;
    vertex[0].u = minu;
    vertex[0].v = minv;

    vertex[1].x = maxx + 2.0f * width;
    vertex[1].y = miny;
    vertex[1].z = zz;
    vertex[1].u = minu + 2.0f * (maxu - minu);
    vertex[1].v = minv;

    vertex[2].x = minx;
    vertex[2].y = maxy + 2.0f * height;
    vertex[2].z = zz;
    vertex[2].u = minu;
    vertex[2].v = minv + 2.0f * (maxv - minv);

    bgfx::setVertexBuffer(0, &vb);

    return BGFX_STATE_PT_TRISTRIP;
}

auto clip_quad(float depth, float width, float height) -> uint64_t
{
    // float texture_half = get_half_texel();

    if(4 == getAvailTransientVertexBuffer(4, pos_texcoord0_vertex::get_layout()))
    {
        bgfx::TransientVertexBuffer vb;
        bgfx::allocTransientVertexBuffer(&vb, 4, pos_texcoord0_vertex::get_layout());
        auto vertex = reinterpret_cast<pos_texcoord0_vertex*>(vb.data);

        const float minx = -width;
        const float maxx = width;
        const float miny = -height;
        const float maxy = height;

        // const float texel_half_w = texture_half;
        // const float texel_half_h = texture_half;
        const float minu = 0.0f;
        const float maxu = 1.0f;

        const float zz = depth;

        const float minv = 1.0f;
        const float maxv = 0.0f;

        vertex[0].x = minx;
        vertex[0].y = maxy;
        vertex[0].z = zz;
        vertex[0].u = minu;
        vertex[0].v = maxv;

        vertex[1].x = maxx;
        vertex[1].y = maxy;
        vertex[1].z = zz;
        vertex[1].u = maxu;
        vertex[1].v = maxv;

        vertex[2].x = minx;
        vertex[2].y = miny;
        vertex[2].z = zz;
        vertex[2].u = minu;
        vertex[2].v = minv;

        vertex[3].x = maxx;
        vertex[3].y = miny;
        vertex[3].z = zz;
        vertex[3].u = maxu;
        vertex[3].v = minv;

        bgfx::setVertexBuffer(0, &vb);
    }

    return BGFX_STATE_PT_TRISTRIP;
}

uint64_t clip_quad_ex(const clip_quad_def& def)
{
    // float texture_half = get_half_texel();

    if(4 == getAvailTransientVertexBuffer(4, pos_texcoord0_vertex::get_layout()))
    {
        bgfx::TransientVertexBuffer vb;
        bgfx::allocTransientVertexBuffer(&vb, 4, pos_texcoord0_vertex::get_layout());
        auto vertex = reinterpret_cast<pos_texcoord0_vertex*>(vb.data);

        // Apply position offset to the quad geometry
        const float minx = -def.width + def.offset_x;
        const float maxx = def.width + def.offset_x;
        const float miny = -def.height + def.offset_y;
        const float maxy = def.height + def.offset_y;

        // const float texel_half_w = texture_half;
        // const float texel_half_h = texture_half;
        const float minu = 0.0f;
        const float maxu = 1.0f;

        const float zz = def.depth;

        float minv = 1.0f;
        float maxv = 0.0f;

        vertex[0].x = minx;
        vertex[0].y = maxy;
        vertex[0].z = zz;
        vertex[0].u = minu;
        vertex[0].v = maxv;

        vertex[1].x = maxx;
        vertex[1].y = maxy;
        vertex[1].z = zz;
        vertex[1].u = maxu;
        vertex[1].v = maxv;

        vertex[2].x = minx;
        vertex[2].y = miny;
        vertex[2].z = zz;
        vertex[2].u = minu;
        vertex[2].v = minv;

        vertex[3].x = maxx;
        vertex[3].y = miny;
        vertex[3].z = zz;
        vertex[3].u = maxu;
        vertex[3].v = minv;

        // Apply UV offset and scaling
        for(int i = 0; i < 4; i++)
        {
            vertex[i].u = (vertex[i].u * def.uv_scaling_x) + def.uv_offset_x;
            vertex[i].v = (vertex[i].v * def.uv_scaling_y) + def.uv_offset_y;
        }

        bgfx::setVertexBuffer(0, &vb);
    }

    return BGFX_STATE_PT_TRISTRIP;
}

void get_size_from_ratio(bgfx::BackbufferRatio::Enum _ratio, uint16_t& _width, uint16_t& _height)
{
    auto stats = bgfx::getStats();
    _width = stats->width;
    _height = stats->height;
    switch(_ratio)
    {
        case bgfx::BackbufferRatio::Half:
            _width /= 2;
            _height /= 2;
            break;
        case bgfx::BackbufferRatio::Quarter:
            _width /= 4;
            _height /= 4;
            break;
        case bgfx::BackbufferRatio::Eighth:
            _width /= 8;
            _height /= 8;
            break;
        case bgfx::BackbufferRatio::Sixteenth:
            _width /= 16;
            _height /= 16;
            break;
        case bgfx::BackbufferRatio::Double:
            _width *= 2;
            _height *= 2;
            break;

        default:
            break;
    }

    _width = std::max<uint16_t>(1, _width);
    _height = std::max<uint16_t>(1, _height);
}

auto get_renderer_filename_extension(bgfx::RendererType::Enum _type) -> const std::string&
{
    static const std::map<bgfx::RendererType::Enum, std::string> types = {{bgfx::RendererType::Direct3D11, ".dxbc"},
                                                                          {bgfx::RendererType::Direct3D12, ".dxil"},
                                                                          {bgfx::RendererType::Gnm, ".pssl"},
                                                                          {bgfx::RendererType::Metal, ".metal"},
                                                                          {bgfx::RendererType::Nvn, ".nvn"},

                                                                          {bgfx::RendererType::OpenGL, ".gl"},
                                                                          {bgfx::RendererType::OpenGLES, ".essl"},
                                                                          {bgfx::RendererType::Vulkan, ".spirv"},
                                                                          {bgfx::RendererType::WebGPU, ".wgsl"}};

    const auto it = types.find(_type);
    if(it != types.cend())
    {
        return it->second;
    }
    static std::string unknown = ".unknown";
    return unknown;
}



auto get_current_renderer_filename_extension() -> const std::string&
{
    return get_renderer_filename_extension(bgfx::getRendererType());
}

auto get_renderer_platform_supported_filename_extensions() -> const std::set<std::string>&
{
#if BX_PLATFORM_WINDOWS
    static const std::set<std::string> supported = {get_renderer_filename_extension(bgfx::RendererType::Direct3D11),
                                                       get_renderer_filename_extension(bgfx::RendererType::Direct3D12),
                                                       get_renderer_filename_extension(bgfx::RendererType::OpenGL),
                                                       get_renderer_filename_extension(bgfx::RendererType::Vulkan)};
    return supported;
#else
    static const std::set<std::string> supported = {get_current_renderer_filename_extension()};
    return supported;
#endif
}


auto get_renderer_based_on_filename_extension(const std::string& _type) -> bgfx::RendererType::Enum
{
    for(int i = bgfx::RendererType::Noop; i < bgfx::RendererType::Count; ++i)
    {
        auto rtype = bgfx::RendererType::Enum(i);
        if(get_renderer_filename_extension(rtype) == _type)
        {
            return rtype;
        }
    }

    return bgfx::getRendererType();
}




auto get_max_blend_transforms() -> uint32_t
{
    return 128;
}

auto get_half_texel() -> float
{
    float half_texel = 0.0f;
    return half_texel;
}

bool check_avail_transient_buffers(uint32_t _numVertices,
                                   const bgfx::VertexLayout& _layout,
                                   uint32_t _numIndices,
                                   bool _index32)
{
    return _numVertices == bgfx::getAvailTransientVertexBuffer(_numVertices, _layout) &&
           (0 == _numIndices || _numIndices == bgfx::getAvailTransientIndexBuffer(_numIndices, _index32));
}

uint32_t get_render_frame()
{
    return s_context.frame;
}

void set_world_transform(const void* _mtx)
{
    bgfx::setUniform(s_context.u_world, _mtx);
}

void set_view_origin(bgfx::ViewId _id, const float* _origin)
{
    if(!bgfx::isValid(s_context.u_view_origin))
    {
        return;
    }
    const float origin[4] = {_origin[0], _origin[1], _origin[2], 0.0f};
    bgfx::setViewUniform(_id, s_context.u_view_origin, origin);
}

void set_view_dither_origin(bgfx::ViewId _id, const float* _pixel)
{
    if(!bgfx::isValid(s_context.u_view_dither_origin))
    {
        return;
    }
    const float pixel[4] = {_pixel[0], _pixel[1], 0.0f, 0.0f};
    bgfx::setViewUniform(_id, s_context.u_view_dither_origin, pixel);
}

void set_prev_world_transform(const void* _mtx)
{
    bgfx::setUniform(s_context.u_prev_world, _mtx);
}


namespace
{
constexpr uint64_t k_gpu_row_pitch_alignment = 256;
/// Minimum committed image allocation on most Vulkan/D3D12 drivers (typical imageMemReq alignment).
constexpr uint64_t k_gpu_min_image_allocation = 4096;

auto align_up_u64(uint64_t value, uint64_t alignment) -> uint64_t
{
    if(alignment == 0)
    {
        return value;
    }
    return (value + alignment - 1) & ~(alignment - 1);
}

/// Tiled/uncompressed footprint with API row-pitch rules (D3D12 uses 256-byte pitch alignment).
auto estimate_row_pitch_layout_size(const bgfx::TextureInfo& info) -> uint64_t
{
    const auto format = static_cast<bimg::TextureFormat::Enum>(info.format);
    if(info.bitsPerPixel == 0 || bimg::isCompressed(format) || bimg::isDepth(format))
    {
        return info.storageSize;
    }

    const uint64_t bytes_per_pixel = (static_cast<uint64_t>(info.bitsPerPixel) + 7) / 8;
    const uint32_t faces = static_cast<uint32_t>(info.numLayers) * (info.cubeMap ? 6u : 1u);

    uint32_t width = info.width;
    uint32_t height = info.height;
    uint32_t depth = info.depth > 0 ? info.depth : 1u;

    uint64_t total = 0;
    for(uint32_t mip = 0; mip < info.numMips; ++mip)
    {
        const uint32_t mip_w = bx::max<uint32_t>(1u, width);
        const uint32_t mip_h = bx::max<uint32_t>(1u, height);
        const uint32_t mip_d = bx::max<uint32_t>(1u, depth);

        const uint64_t row_bytes = static_cast<uint64_t>(mip_w) * bytes_per_pixel;
        const uint64_t pitch = align_up_u64(row_bytes, k_gpu_row_pitch_alignment);
        total += pitch * mip_h * mip_d * faces;

        width = bx::max<uint32_t>(1u, width >> 1);
        height = bx::max<uint32_t>(1u, height >> 1);
        depth = bx::max<uint32_t>(1u, depth >> 1);
    }
    return total;
}

} // namespace

uint64_t estimate_texture_gpu_size(const bgfx::TextureInfo& _info, uint64_t _flags)
{
    // bgfx estimates texture memory as the sum of storageSize per texture. For eviction bookkeeping
    // we start there, then uplift uncompressed layouts to row-pitch size (256-byte alignment) which
    // better matches committed image allocations. We do NOT apply D3D12 placement alignment (64 KiB)
    // - bgfx uses committed resources / dedicated Vk allocations, not suballocated heap placement.
    uint64_t size = std::max<uint64_t>(_info.storageSize, estimate_row_pitch_layout_size(_info));

    // MSAA render targets allocate sample_count x the single-sample surface.
    const uint64_t msaa_field = (_flags & BGFX_TEXTURE_RT_MSAA_MASK) >> BGFX_TEXTURE_RT_MSAA_SHIFT;
    if(msaa_field >= 2)
    {
        size *= (uint64_t(1) << (msaa_field - 1));
    }

    // Committed image allocations are typically rounded to at least one page (4 KiB) on device-local
    // heaps; cap the uplift so tiny textures are not reported as 64 KiB each.
    if(size > 0 && size < k_gpu_min_image_allocation)
    {
        size = k_gpu_min_image_allocation;
    }
    return size;
}


} // namespace gfx
