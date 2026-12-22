#include "ray_list.h"

#include <engine/assets/asset_manager.h>
#include <engine/rendering/gpu_resource_utils.h>

#include <graphics/graphics.h>

namespace unravel
{
namespace
{
/// The stages of cs_rt_ray_list_args.eshader.
constexpr uint8_t ARGUMENTS_LIST_STAGE = 0;
constexpr uint8_t ARGUMENTS_OUTPUT_STAGE = 1;
} // namespace

ray_list::~ray_list()
{
    release();
}

void ray_list::release()
{
    gpu_resource::destroy_handle(entries_);
    gpu_resource::destroy_handle(arguments_);
    capacity_ = 0;
}

void ray_list::reserve(uint32_t entries, uint32_t stride)
{
    if(!bgfx::isValid(arguments_))
    {
        arguments_ = bgfx::createIndirectBuffer(1);
    }
    const uint32_t required = 1u + entries * stride;
    if(bgfx::isValid(entries_) && capacity_ >= required)
    {
        return;
    }
    gpu_resource::destroy_handle(entries_);
    entries_ = gpu_resource::make_uint_buffer(required);
    capacity_ = required;
}

void ray_list::bind(uint8_t stage, bgfx::Access::Enum access) const
{
    bgfx::setBuffer(stage, entries_, access);
}

void ray_list::dispatch(uint16_t view_id, const gpu_program& program) const
{
    gfx::dispatch_indirect(view_id, program.native_handle(), arguments_, 0, 1);
}

void ray_list_kernels::init(rtti::context& ctx)
{
    auto& am = ctx.get_cached<asset_manager>();
    clear_.init(ctx);
    auto shader = am.get_asset<gfx::shader>("engine:/data/shaders/tracing/cs_rt_ray_list_args.eshader");
    arguments_program_ = std::make_shared<gpu_program>(shader);
}

auto ray_list_kernels::is_ready() const -> bool
{
    return clear_.is_ready() && arguments_program_ && arguments_program_->is_valid();
}

void ray_list_kernels::clear(uint16_t view_id, const ray_list& list) const
{
    // The count alone: the entries behind it are only read up to it.
    clear_.dispatch(view_id, list.entries_, 0, 1);
}

void ray_list_kernels::write_arguments(uint16_t view_id, const ray_list& list) const
{
    arguments_program_->begin();
    list.bind(ARGUMENTS_LIST_STAGE, bgfx::Access::Read);
    bgfx::setBuffer(ARGUMENTS_OUTPUT_STAGE, list.arguments_, bgfx::Access::ReadWrite);
    gfx::dispatch(view_id, arguments_program_->native_handle(), 1, 1, 1);
    arguments_program_->end();
}

} // namespace unravel
