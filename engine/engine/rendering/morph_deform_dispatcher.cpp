#include "morph_deform_dispatcher.h"

#include <engine/assets/asset_manager.h>
#include <engine/rendering/gpu_resource_utils.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/pipeline/passes/pass_helpers.h>

#include <graphics/graphics.h>
#include <graphics/vertex_buffer.h>

#include <algorithm>

namespace unravel
{
namespace
{
/// The fewest blocks the buffer of the models is made for.
constexpr uint32_t MIN_MORPH_BLOCKS = 64;

static_assert(morph_deform_plan::MAX_GROUPS == MAX_DISPATCH_GROUPS_PER_AXIS, "a batch fills one dispatch at most");

/// The mesh's vertex buffer on the GPU; not valid while there is none to read.
auto find_mesh_vertices(const mesh& deformed) -> bgfx::VertexBufferHandle
{
    const auto vb = deformed.get_hardware_vb();
    return vb && vb->is_valid() ? vb->native_handle() : bgfx::VertexBufferHandle(BGFX_INVALID_HANDLE);
}

/// The stride of the vertices of @p deformed as the shaders read them.
auto get_stride_uints(const mesh& deformed) -> float
{
    return float(deformed.get_vertex_format().getStride() / sizeof(uint32_t));
}
} // namespace

void morph_deform_dispatcher::compute_programs::cache_uniforms()
{
    cache_uniform(nullptr, u_morph_step, "u_morph_step", bgfx::UniformType::Vec4);
}

auto morph_deform_dispatcher::init(rtti::context& ctx) -> bool
{
    auto& am = ctx.get_cached<asset_manager>();
    // Uniforms before programs: the OpenGL renderer wires a program's uniforms at link time.
    programs_.cache_uniforms();
    const auto load = [&](const char* key)
    {
        return std::make_unique<gpu_program>(am.get_asset<gfx::shader>(key));
    };
    programs_.rest = load("engine:/data/shaders/morph/cs_morph_rest.eshader");
    programs_.deform = load("engine:/data/shaders/morph/cs_morph_deform.eshader");
    return programs_.rest->is_valid() && programs_.deform->is_valid();
}

void morph_deform_dispatcher::release()
{
    gpu_resource::destroy_handle(models_);
    block_capacity_ = 0;
    programs_ = {};
    is_ready_ = false;
}

void morph_deform_dispatcher::begin()
{
    is_ready_ = begin_program(programs_.rest) && begin_program(programs_.deform);
}

auto morph_deform_dispatcher::find_or_add_batch(morph_mesh_streams& streams, uint32_t page) -> uint32_t
{
    const auto [found, is_new] = page_batches_.try_emplace(streams.get_page(page).idx, uint32_t(pages_.size()));
    if(is_new)
    {
        pages_.push_back({&streams, page, streams.take_needs_rest(page)});
        plan_.add_batch(streams.get_targets().targets.size());
    }
    return found->second;
}

auto morph_deform_dispatcher::add_model(morph_mesh_streams& streams,
                                        const morph_stream_slot& at,
                                        uint32_t stream,
                                        hpp::span<const float> weights) -> bool
{
    if(!is_ready_ || !bgfx::isValid(find_mesh_vertices(streams.get_mesh())))
    {
        return false;
    }
    plan_.add_model(find_or_add_batch(streams, at.page), streams.get_stream(at, stream).first_vertex, weights);
    return true;
}

void morph_deform_dispatcher::upload_models()
{
    if(const uint32_t frame = gfx::get_render_frame(); models_frame_ != frame)
    {
        models_frame_ = frame;
        used_blocks_ = 0;
    }
    const uint32_t blocks = plan_.place(used_blocks_);
    if(blocks > block_capacity_ - used_blocks_)
    {
        // The dispatches of this frame that read the old one still do: bgfx keeps it until they ran.
        gpu_resource::destroy_handle(models_);
        block_capacity_ = gpu_resource::grow_capacity(block_capacity_, blocks, MIN_MORPH_BLOCKS);
        models_ = bgfx::createDynamicIndexBuffer(block_capacity_ * morph_deform_plan::BLOCK_UINTS,
                                                 BGFX_BUFFER_COMPUTE_READ | BGFX_BUFFER_INDEX32);
        used_blocks_ = 0;
        plan_.place(used_blocks_);
    }
    const bgfx::Memory* memory = bgfx::alloc(blocks * morph_deform_plan::BLOCK_UINTS * uint32_t(sizeof(uint32_t)));
    plan_.write_models({reinterpret_cast<uint32_t*>(memory->data), blocks * morph_deform_plan::BLOCK_UINTS});
    bgfx::update(models_, used_blocks_ * morph_deform_plan::BLOCK_UINTS, memory);
    used_blocks_ += blocks;
}

void morph_deform_dispatcher::fill_with_rest(uint16_t view, const written_page& filled)
{
    const auto& deformed = filled.streams->get_mesh();
    const uint32_t vertex_count = deformed.get_vertex_count();
    bgfx::setBuffer(0, filled.streams->get_page(filled.page), bgfx::Access::Write);
    bgfx::setBuffer(1, find_mesh_vertices(deformed), bgfx::Access::Read);
    gfx::set_uniform(programs_.u_morph_step, math::vec4(float(vertex_count), get_stride_uints(deformed), 0.0f, 0.0f));
    gfx::dispatch(view,
                  programs_.rest->native_handle(),
                  compute_group_count(vertex_count, morph_deform_plan::GROUP_SIZE),
                  filled.streams->get_page_stream_count(filled.page),
                  1);
}

void morph_deform_dispatcher::write_shapes(uint16_t view, const written_page& written, const morph_deform_plan::batch& models)
{
    const auto& deformed = written.streams->get_mesh();
    const auto slot_count = uint32_t(written.streams->get_targets().morphed_vertices.size());
    bgfx::setBuffer(0, written.streams->get_delta_table(), bgfx::Access::Read);
    bgfx::setBuffer(1, models_, bgfx::Access::Read);
    bgfx::setBuffer(2, find_mesh_vertices(deformed), bgfx::Access::Read);
    bgfx::setBuffer(3, written.streams->get_page(written.page), bgfx::Access::Write);
    gfx::set_uniform(
        programs_.u_morph_step,
        math::vec4(float(slot_count), get_stride_uints(deformed), float(models.first_block), float(models.model_uints)));
    gfx::dispatch(view,
                  programs_.deform->native_handle(),
                  compute_group_count(slot_count, morph_deform_plan::GROUP_SIZE),
                  models.model_count,
                  1);
}

void morph_deform_dispatcher::dispatch(uint16_t view)
{
    is_ready_ = false;
    if(plan_.is_empty())
    {
        return;
    }
    upload_models();
    for(const auto& written : pages_)
    {
        if(written.needs_rest)
        {
            fill_with_rest(view, written);
        }
    }
    for(size_t i = 0; i < pages_.size(); ++i)
    {
        write_shapes(view, pages_[i], plan_.get_batches()[i]);
    }
    plan_.clear();
    pages_.clear();
    page_batches_.clear();
}

} // namespace unravel
