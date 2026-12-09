#include "foliage_gpu_cull.h"

#include <engine/assets/asset_manager.h>
#include <engine/foliage/foliage_gpu_store.h>
#include <engine/foliage/foliage_interaction.h>
#include <engine/foliage/foliage_renderer.h>
#include <engine/rendering/default_textures.h>
#include <engine/rendering/gpu_resource_utils.h>
#include <engine/rendering/pipeline/passes/pass_helpers.h>
#include <engine/rendering/render_feature_support.h>

#include <graphics/device_caps.h>
#include <graphics/graphics.h>
#include <graphics/utils/bgfx_utils.h>
#include <logging/logging.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <mutex>

namespace unravel
{

namespace
{
using gpu_resource::destroy_handle;
using gpu_resource::grow_capacity;

/// The stages cs_foliage_cull.eshader and cs_foliage_occlusion.eshader bind their buffers at.
constexpr uint8_t CULL_STORE_STAGE = 0;
constexpr uint8_t CULL_CHUNKS_STAGE = 1;
constexpr uint8_t CULL_TYPES_STAGE = 2;
constexpr uint8_t CULL_RUNS_STAGE = 3;
constexpr uint8_t CULL_COUNTERS_STAGE = 4;
constexpr uint8_t CULL_RECORDS_STAGE = 5;
constexpr uint8_t CULL_HIDDEN_STAGE = 6;
constexpr uint8_t CULL_OCCLUSION_STAGE = 7;
/// The stages cs_foliage_draw_args.eshader binds its buffers at, and its total variant.
constexpr uint8_t ARGS_DRAWS_STAGE = 0;
constexpr uint8_t ARGS_COUNTERS_STAGE = 1;
constexpr uint8_t ARGS_RUNS_STAGE = 2;
constexpr uint8_t ARGS_OUTPUT_STAGE = 3;
constexpr uint8_t TOTAL_COUNTERS_STAGE = 0;
constexpr uint8_t TOTAL_IMAGE_STAGE = 1;
/// Threads a group of cs_foliage_draw_args.eshader.
constexpr uint32_t ARGS_GROUP_SIZE = 64;
/// The least a buffer is made for: a few chunks, draws or records.
constexpr uint32_t MIN_CAPACITY = 64;
/// Frames over which the pool keeps the most sets a frame used.
constexpr uint32_t POOL_TRIM_FRAMES = 600;

/// The last render frame request_foliage_gpu_counts asked counts for.
std::atomic<uint32_t> counts_requested_until{0};
/// Frames a request keeps the views counting: enough for a statistics view that asks once a frame to see a count.
constexpr uint32_t COUNT_REQUEST_FRAMES = 3;

/// The triangles the views' GPU-culled plants drew, by render frame: the frame being added to, and the one before.
struct frame_triangles
{
    std::mutex mutex;
    uint32_t frame = 0;
    uint32_t total = 0;
    uint32_t previous_total = 0;
};

auto get_frame_triangles() -> frame_triangles&
{
    static frame_triangles triangles;
    return triangles;
}

/// Makes @p handle hold at least @p wanted uints, for the kernels to read (@p access).
void reserve_uints(bgfx::DynamicIndexBufferHandle& handle, uint32_t& capacity, uint32_t wanted, uint16_t access)
{
    if(bgfx::isValid(handle) && capacity >= wanted)
    {
        return;
    }
    destroy_handle(handle);
    capacity = grow_capacity(capacity, wanted, MIN_CAPACITY);
    handle = bgfx::createDynamicIndexBuffer(capacity, access | BGFX_BUFFER_INDEX32);
}

/// Writes @p data (structs of whole uints) into @p handle from its start.
template<typename T>
void upload_uints(bgfx::DynamicIndexBufferHandle handle, const std::vector<T>& data)
{
    static_assert(sizeof(T) % sizeof(uint32_t) == 0, "the kernels read whole uints");
    if(!data.empty())
    {
        bgfx::update(handle, 0, bgfx::copy(data.data(), uint32_t(data.size() * sizeof(T))));
    }
}

/// The planes a dispatch tests: FOLIAGE_CULL_FACE_PLANES a face, for every face of @p view; a face with no frustum
/// holds everything.
auto make_cull_planes(const foliage_gpu_culler::cull_view& view)
    -> std::array<math::vec4, FOLIAGE_CULL_MAX_FACES * FOLIAGE_CULL_FACE_PLANES>
{
    std::array<math::vec4, FOLIAGE_CULL_MAX_FACES * FOLIAGE_CULL_FACE_PLANES> planes{};
    // A plane every sphere lies wholly inside of.
    planes.fill(math::vec4(0.0f, 0.0f, 0.0f, -1.0e30f));
    const uint32_t faces = std::min<uint32_t>(view.faces.count, FOLIAGE_CULL_MAX_FACES);
    for(uint32_t f = 0; f < faces && view.faces.frustums != nullptr; ++f)
    {
        for(uint32_t p = 0; p < FOLIAGE_CULL_FACE_PLANES; ++p)
        {
            planes[f * FOLIAGE_CULL_FACE_PLANES + p] = view.faces.frustums[f].planes[p].data;
        }
    }
    return planes;
}

/// Whether @p view brings a pyramid to test occlusion against: a camera's view whose last frame left one.
auto has_occlusion_input(const foliage_gpu_culler::cull_view& view) -> bool
{
    return !view.is_shadow && view.occlusion != nullptr && view.occlusion->pyramid;
}

/// Whether @p draw's plants are in its GPU store, ready for a kernel to read.
auto is_store_ready(const foliage_view_draw& draw) -> bool
{
    return draw.gpu != nullptr && draw.gpu->is_ready();
}
} // namespace

void request_foliage_gpu_counts()
{
    counts_requested_until.store(gfx::get_render_frame() + COUNT_REQUEST_FRAMES, std::memory_order_relaxed);
}

auto are_foliage_gpu_counts_requested() -> bool
{
    const uint32_t until = counts_requested_until.load(std::memory_order_relaxed);
    return until != 0 && gfx::get_render_frame() <= until;
}

void add_foliage_gpu_triangles(uint32_t triangles)
{
    auto& counts = get_frame_triangles();
    const uint32_t frame = gfx::get_render_frame();
    std::lock_guard<std::mutex> lock(counts.mutex);
    if(counts.frame != frame)
    {
        // The frame added to before is complete: this frame's previous one when no frame without views came between.
        counts.previous_total = counts.frame + 1 == frame ? counts.total : 0;
        counts.frame = frame;
        counts.total = 0;
    }
    counts.total += triangles;
}

auto get_foliage_gpu_triangles() -> uint32_t
{
    auto& counts = get_frame_triangles();
    const uint32_t frame = gfx::get_render_frame();
    std::lock_guard<std::mutex> lock(counts.mutex);
    if(counts.frame == frame)
    {
        return counts.previous_total;
    }
    // Nothing was added this frame yet: the last frame's total, unless no view drew plants then.
    return counts.frame + 1 == frame ? counts.total : 0;
}

foliage_gpu_culler::buffers::~buffers()
{
    destroy_handle(chunks);
    destroy_handle(types);
    destroy_handle(runs);
    destroy_handle(draws);
    destroy_handle(counters);
    destroy_handle(records);
    destroy_handle(args);
    destroy_handle(hidden);
    destroy_handle(drawn);
}

void foliage_gpu_culler::programs::cache_uniforms()
{
    cache_uniform(nullptr, u_foliage_cull_view, "u_foliage_cull_view", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, u_foliage_cull_params, "u_foliage_cull_params", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, u_foliage_cull_store, "u_foliage_cull_store", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, u_foliage_cull_nesting, "u_foliage_cull_nesting", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, u_foliage_cull_world, "u_foliage_cull_world", bgfx::UniformType::Mat4);
    cache_uniform(nullptr,
                  u_foliage_cull_planes,
                  "u_foliage_cull_planes",
                  bgfx::UniformType::Vec4,
                  uint16_t(FOLIAGE_CULL_MAX_FACES * FOLIAGE_CULL_FACE_PLANES));
    cache_uniform(nullptr, u_foliage_cull_interaction, "u_foliage_cull_interaction", bgfx::UniformType::Vec4, 2);
    cache_uniform(nullptr,
                  u_foliage_cull_stamps,
                  "u_foliage_cull_stamps",
                  bgfx::UniformType::Vec4,
                  uint16_t(FOLIAGE_INTERACTION_STAMPS * 2));
    cache_uniform(nullptr, u_foliage_cull_pass, "u_foliage_cull_pass", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, u_foliage_cull_occlusion, "u_foliage_cull_occlusion", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, u_foliage_cull_occlusion_eye, "u_foliage_cull_occlusion_eye", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, u_foliage_cull_occlusion_view_proj, "u_foliage_cull_occlusion_view_proj", bgfx::UniformType::Mat4);
    cache_uniform(nullptr, s_foliage_occlusion, "s_foliage_occlusion", bgfx::UniformType::Sampler);
    cache_uniform(nullptr, u_foliage_draw_args, "u_foliage_draw_args", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, u_foliage_draw_reveal, "u_foliage_draw_reveal", bgfx::UniformType::Vec4);
}

foliage_gpu_culler::foliage_gpu_culler() = default;

foliage_gpu_culler::~foliage_gpu_culler()
{
    release();
}

auto foliage_gpu_culler::init(rtti::context& ctx) -> bool
{
    is_supported_ = get_render_feature_support().is_available(render_feature::gpu_foliage_culling);
    if(!is_supported_)
    {
        return true;
    }
    auto& am = ctx.get_cached<asset_manager>();
    // Uniforms before programs: the OpenGL renderer wires a program's uniforms at link time.
    programs_.cache_uniforms();
    const auto cull = am.get_asset<gfx::shader>("engine:/data/shaders/foliage/cs_foliage_cull.eshader");
    const auto draw_args = am.get_asset<gfx::shader>("engine:/data/shaders/foliage/cs_foliage_draw_args.eshader");
    programs_.cull = std::make_unique<gpu_program>(cull);
    programs_.cull_shadow = std::make_unique<gpu_program>(cull, "shadow");
    programs_.draw_args = std::make_unique<gpu_program>(draw_args);
    programs_.draw_total = std::make_unique<gpu_program>(draw_args, "total");
    if(get_render_feature_support().is_available(render_feature::foliage_occlusion))
    {
        const auto occlusion = am.get_asset<gfx::shader>("engine:/data/shaders/foliage/cs_foliage_occlusion.eshader");
        programs_.cull_occlusion = std::make_unique<gpu_program>(occlusion);
        programs_.cull_revealed = std::make_unique<gpu_program>(occlusion, "revealed");
        programs_.draw_args_reveal = std::make_unique<gpu_program>(draw_args, "reveal");
    }
    clear_.init(ctx);
    if(!can_cull())
    {
        APPLOG_WARNING("The foliage culling compute programs failed to load, so foliage is culled on the CPU.");
        is_supported_ = false;
    }
    return true;
}

void foliage_gpu_culler::release()
{
    pool_.clear();
    pool_used_ = 0;
    programs_.cull.reset();
    programs_.cull_shadow.reset();
    programs_.cull_occlusion.reset();
    programs_.cull_revealed.reset();
    programs_.draw_args.reset();
    programs_.draw_args_reveal.reset();
    programs_.draw_total.reset();
    clear_.release();
    is_supported_ = false;
}

auto foliage_gpu_culler::can_cull() const -> bool
{
    return is_supported_ && begin_program(programs_.cull) && begin_program(programs_.cull_shadow) &&
           begin_program(programs_.draw_args) && clear_.begin();
}

auto foliage_gpu_culler::can_test_occlusion() const -> bool
{
    return can_cull() && begin_program(programs_.cull_occlusion) && begin_program(programs_.cull_revealed) &&
           begin_program(programs_.draw_args_reveal);
}

auto foliage_gpu_culler::acquire() -> buffers&
{
    const uint32_t frame = gfx::get_render_frame();
    if(frame != pool_frame_)
    {
        // The sets no frame of the last window used are released: a view that drew many components once keeps none.
        pool_peak_ = std::max(pool_peak_, pool_used_);
        if(frame - pool_window_start_ >= POOL_TRIM_FRAMES)
        {
            pool_.resize(std::min(pool_.size(), pool_peak_));
            pool_peak_ = 0;
            pool_window_start_ = frame;
        }
        pool_frame_ = frame;
        pool_used_ = 0;
    }
    if(pool_used_ == pool_.size())
    {
        pool_.push_back(std::make_unique<buffers>());
    }
    return *pool_[pool_used_++];
}

void foliage_gpu_culler::fill_buffers(buffers& set, const foliage_gpu_cull_plan& plan, const std::vector<foliage_cull_draw>& draws) const
{
    constexpr uint32_t uints_per_chunk = sizeof(foliage_cull_chunk) / sizeof(uint32_t);
    constexpr uint32_t uints_per_type = sizeof(foliage_cull_type_row) / sizeof(uint32_t);
    constexpr uint32_t uints_per_run = sizeof(foliage_cull_run) / sizeof(uint32_t);
    constexpr uint32_t uints_per_draw = sizeof(foliage_cull_draw) / sizeof(uint32_t);
    const auto& layout = set.layout;
    reserve_uints(set.chunks, set.chunk_capacity, uint32_t(plan.chunks.size()) * uints_per_chunk, BGFX_BUFFER_COMPUTE_READ);
    reserve_uints(set.types, set.type_capacity, uint32_t(plan.types.size()) * uints_per_type, BGFX_BUFFER_COMPUTE_READ);
    reserve_uints(set.runs, set.run_capacity, layout.key_count * uints_per_run, BGFX_BUFFER_COMPUTE_READ);
    reserve_uints(set.draws, set.draw_capacity, layout.draw_count * uints_per_draw, BGFX_BUFFER_COMPUTE_READ);
    reserve_uints(set.counters, set.counter_capacity, layout.get_counter_count(), BGFX_BUFFER_COMPUTE_READ_WRITE);
    if(layout.has_occlusion)
    {
        // Every plant tested can be put aside once.
        reserve_uints(set.hidden, set.hidden_capacity, plan.tested_instances, BGFX_BUFFER_COMPUTE_READ_WRITE);
    }
    if(!bgfx::isValid(set.records) || set.record_capacity < layout.get_record_capacity())
    {
        destroy_handle(set.records);
        set.record_capacity = grow_capacity(set.record_capacity, layout.get_record_capacity(), MIN_CAPACITY);
        set.records = bgfx::createDynamicVertexBuffer(set.record_capacity, gpu_resource::get_vec4_layout(), BGFX_BUFFER_COMPUTE_WRITE);
    }
    if(!bgfx::isValid(set.args) || set.args_capacity < layout.get_args_capacity())
    {
        destroy_handle(set.args);
        set.args_capacity = grow_capacity(set.args_capacity, layout.get_args_capacity(), MIN_CAPACITY);
        set.args = bgfx::createIndirectBuffer(set.args_capacity);
    }
    upload_uints(set.chunks, plan.chunks);
    upload_uints(set.types, plan.types);
    upload_uints(set.runs, plan.runs);
    upload_uints(set.draws, draws);
}

void foliage_gpu_culler::bind_cull(const buffers& set,
                                   const foliage_view_draw& draw,
                                   const foliage_gpu_cull_plan& plan,
                                   const cull_view& view) const
{
    draw.gpu->get_buffer().bind_compute(CULL_STORE_STAGE, bgfx::Access::Read);
    bgfx::setBuffer(CULL_CHUNKS_STAGE, set.chunks, bgfx::Access::Read);
    bgfx::setBuffer(CULL_TYPES_STAGE, set.types, bgfx::Access::Read);
    bgfx::setBuffer(CULL_RUNS_STAGE, set.runs, bgfx::Access::Read);
    bgfx::setBuffer(CULL_COUNTERS_STAGE, set.counters, bgfx::Access::ReadWrite);
    bgfx::setBuffer(CULL_RECORDS_STAGE, set.records, bgfx::Access::Write);
    gfx::set_uniform(programs_.u_foliage_cull_view, math::vec4(view.camera.eye, view.camera.focal));
    gfx::set_uniform(programs_.u_foliage_cull_params,
                     math::vec4(draw.input.density, draw.input.distance_scale, float(plan.types.size()), float(plan.chunks.size())));
    gfx::set_uniform(programs_.u_foliage_cull_store,
                     math::vec4(float(draw.gpu->get_instance_base()),
                                float(view.faces.count),
                                view.faces.nesting != nullptr ? 1.0f : 0.0f,
                                float(view.faces.lod_bias)));
    // A nested face's margins: how far in from its sides a plant must sit for the farther faces to leave it out.
    math::vec4 nesting_margins(0.0f);
    if(view.faces.nesting_margins != nullptr)
    {
        for(uint32_t f = 0; f < std::min<uint32_t>(view.faces.count, 4u); ++f)
        {
            nesting_margins[int(f)] = view.faces.nesting_margins[f];
        }
    }
    gfx::set_uniform(programs_.u_foliage_cull_nesting, nesting_margins);
    gfx::set_uniform(programs_.u_foliage_cull_world, draw.input.world);
    const auto planes = make_cull_planes(view);
    gfx::set_uniform(programs_.u_foliage_cull_planes, planes.data(), uint16_t(planes.size()));
    bind_interaction(draw.input.interaction);
}

void foliage_gpu_culler::bind_interaction(const foliage_interaction* interaction) const
{
    // The stamps the bodies lay this frame; none bends no plant, and the kernel reads no stamp.
    std::array<math::vec4, 2> box{};
    std::array<math::vec4, FOLIAGE_INTERACTION_STAMPS * 2> stamps{};
    const uint32_t count = interaction != nullptr ? write_foliage_interaction_stamps(*interaction, stamps.data()) : 0u;
    if(count > 0)
    {
        box = {math::vec4(interaction->box.min, float(count)), math::vec4(interaction->box.max, 0.0f)};
        gfx::set_uniform(programs_.u_foliage_cull_stamps, stamps.data(), uint16_t(count * 2));
    }
    gfx::set_uniform(programs_.u_foliage_cull_interaction, box.data(), uint16_t(box.size()));
}

void foliage_gpu_culler::bind_occlusion(const buffers& set, const foliage_occlusion* occlusion, uint32_t counter_base, uint32_t record_base) const
{
    bgfx::setBuffer(CULL_HIDDEN_STAGE, set.hidden, bgfx::Access::ReadWrite);
    gfx::set_uniform(programs_.u_foliage_cull_pass,
                     math::vec4(float(counter_base), float(record_base), float(set.layout.get_hidden_counter()), float(set.hidden_capacity)));
    if(occlusion == nullptr || !occlusion->pyramid)
    {
        // A pyramid without mips hides nothing.
        gfx::set_texture(programs_.s_foliage_occlusion, CULL_OCCLUSION_STAGE, default_textures::get().black_texture());
        gfx::set_uniform(programs_.u_foliage_cull_occlusion, math::vec4(1.0f, 1.0f, 0.0f, 0.0f));
        return;
    }
    const auto& info = occlusion->pyramid->info;
    gfx::set_texture(programs_.s_foliage_occlusion, CULL_OCCLUSION_STAGE, occlusion->pyramid);
    gfx::set_uniform(programs_.u_foliage_cull_occlusion, math::vec4(float(info.width), float(info.height), float(info.numMips), 0.0f));
    gfx::set_uniform(programs_.u_foliage_cull_occlusion_eye, math::vec4(occlusion->eye, 0.0f));
    gfx::set_uniform(programs_.u_foliage_cull_occlusion_view_proj, occlusion->view_proj);
}

void foliage_gpu_culler::dispatch_cull(uint16_t view_id,
                                       const buffers& set,
                                       const foliage_view_draw& draw,
                                       const foliage_gpu_cull_plan& plan,
                                       const cull_view& view)
{
    const bool tests_occlusion = set.layout.has_occlusion;
    auto& cull = tests_occlusion ? programs_.cull_occlusion : (view.is_shadow ? programs_.cull_shadow : programs_.cull);
    bind_cull(set, draw, plan, view);
    if(tests_occlusion)
    {
        bind_occlusion(set, view.occlusion, 0, 0);
    }
    // A group a chunk, folded into rows; the last row's groups past the last chunk test nothing.
    dispatch_folded_groups(view_id, cull->native_handle(), uint32_t(plan.chunks.size()));
    cull->end();
}

void foliage_gpu_culler::dispatch_draw_args(uint16_t view_id, const buffers& set, uint32_t counter_base, uint32_t draw_base)
{
    const auto& layout = set.layout;
    // The first of two passes writes the second's dispatch too.
    const bool writes_reveal = layout.has_occlusion && draw_base == 0;
    auto& program = writes_reveal ? programs_.draw_args_reveal : programs_.draw_args;
    bgfx::setBuffer(ARGS_DRAWS_STAGE, set.draws, bgfx::Access::Read);
    // Read for the runs' counts, written for the total.
    bgfx::setBuffer(ARGS_COUNTERS_STAGE, set.counters, bgfx::Access::ReadWrite);
    bgfx::setBuffer(ARGS_RUNS_STAGE, set.runs, bgfx::Access::Read);
    bgfx::setBuffer(ARGS_OUTPUT_STAGE, set.args, bgfx::Access::Write);
    gfx::set_uniform(programs_.u_foliage_draw_args,
                     math::vec4(float(layout.draw_count), float(layout.get_drawn_counter()), float(counter_base), float(draw_base)));
    if(writes_reveal)
    {
        gfx::set_uniform(programs_.u_foliage_draw_reveal,
                         math::vec4(float(layout.get_hidden_counter()), float(layout.get_reveal_dispatch()), float(layout.get_revealed_draw_base()), 0.0f));
    }
    gfx::dispatch(view_id, program->native_handle(), compute_group_count(layout.draw_count, ARGS_GROUP_SIZE), 1, 1);
    program->end();
}

void foliage_gpu_culler::dispatch_drawn_count(uint16_t view_id, const buffers& set)
{
    if(!bgfx::isValid(set.drawn))
    {
        return;
    }
    bgfx::setBuffer(TOTAL_COUNTERS_STAGE, set.counters, bgfx::Access::Read);
    bgfx::setImage(TOTAL_IMAGE_STAGE, set.drawn, 0, bgfx::Access::Write, bgfx::TextureFormat::RGBA8);
    gfx::set_uniform(programs_.u_foliage_draw_args, math::vec4(0.0f, float(set.layout.get_drawn_counter()), 0.0f, 0.0f));
    gfx::dispatch(view_id, programs_.draw_total->native_handle(), 1, 1, 1);
    programs_.draw_total->end();
}

auto foliage_gpu_culler::dispatch(uint16_t view_id,
                                  const foliage_view_draw& draw,
                                  const foliage_gpu_cull_plan& plan,
                                  const std::vector<foliage_cull_draw>& draws,
                                  const cull_view& view) -> const buffers*
{
    const bool has_work = !plan.chunks.empty() && plan.record_count > 0 && !draws.empty();
    if(!has_work || !is_store_ready(draw) || !can_cull())
    {
        return nullptr;
    }
    auto& set = acquire();
    set.layout = {uint32_t(plan.runs.size()), plan.record_count, uint32_t(draws.size()), false};
    set.layout.has_occlusion = has_occlusion_input(view) && can_test_occlusion();
    fill_buffers(set, plan, draws);
    // The counters start over, then the cull appends, then the arguments read the counts.
    clear_.dispatch(view_id, set.counters, 0, set.layout.get_counter_count());
    dispatch_cull(view_id, set, draw, plan, view);
    dispatch_draw_args(view_id, set, 0, 0);
    // A count of two passes is read after the second.
    const bool can_count = begin_program(programs_.draw_total) && gfx::get_device_caps().can_write_image(bgfx::TextureFormat::RGBA8);
    if(view.counts_drawn && can_count && !bgfx::isValid(set.drawn))
    {
        set.drawn = bgfx::createTexture2D(2, 1, false, 1, bgfx::TextureFormat::RGBA8, BGFX_TEXTURE_COMPUTE_WRITE | BGFX_SAMPLER_POINT);
    }
    if(view.counts_drawn && can_count && !set.layout.has_occlusion)
    {
        dispatch_drawn_count(view_id, set);
    }
    return &set;
}

void foliage_gpu_culler::dispatch_revealed(uint16_t view_id,
                                           const buffers& set,
                                           const foliage_view_draw& draw,
                                           const foliage_gpu_cull_plan& plan,
                                           const cull_view& view,
                                           const foliage_occlusion* occlusion)
{
    const auto& layout = set.layout;
    // Decided with the first pass (dispatch), which emptied the twins this fills: no other test may skip it.
    if(!layout.has_occlusion || !begin_program(programs_.cull_revealed) || !begin_program(programs_.draw_args))
    {
        return;
    }
    // The plants put aside, a thread each in as many groups as the first pass's arguments wrote.
    bind_cull(set, draw, plan, view);
    bind_occlusion(set, occlusion, layout.get_revealed_counter_base(), layout.get_revealed_record_base());
    gfx::dispatch_indirect(view_id, programs_.cull_revealed->native_handle(), set.args, layout.get_reveal_dispatch(), 1);
    programs_.cull_revealed->end();
    dispatch_draw_args(view_id, set, layout.get_revealed_counter_base(), layout.get_revealed_draw_base());
    if(view.counts_drawn && begin_program(programs_.draw_total))
    {
        dispatch_drawn_count(view_id, set);
    }
}

auto foliage_gpu_culler::read_drawn(uint16_t view_id, const buffers& set, std::function<void(const foliage_gpu_drawn&)> on_landed)
    -> bool
{
    if(!bgfx::isValid(set.drawn))
    {
        return false;
    }
    return readTexture(view_id,
                       set.drawn,
                       2,
                       1,
                       [on_landed = std::move(on_landed)](ReadbackImage&& image)
                       {
                           if(image.pixels.size() < 8 || !on_landed)
                           {
                               return;
                           }
                           const auto read_texel = [&bytes = image.pixels](size_t texel)
                           {
                               const uint8_t* texel_bytes = bytes.data() + 4 * texel;
                               return uint32_t(texel_bytes[0]) | (uint32_t(texel_bytes[1]) << 8u) | (uint32_t(texel_bytes[2]) << 16u) |
                                      (uint32_t(texel_bytes[3]) << 24u);
                           };
                           on_landed({read_texel(0), read_texel(1)});
                       });
}

} // namespace unravel
