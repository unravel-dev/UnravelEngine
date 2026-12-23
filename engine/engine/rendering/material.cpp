#include "material.h"

#include <graphics/graphics.h>
#include <graphics/texture.h>
#include <graphics/uniform.h>

#include <algorithm>
#include <cmath>

namespace unravel
{

auto material::clone() const -> material::sptr
{
    auto mat = std::make_shared<material>(*this);
    return mat;
}

auto material::default_color_map() -> asset_handle<gfx::texture>&
{
    static asset_handle<gfx::texture> texture;
    return texture;
}

auto material::default_normal_map() -> asset_handle<gfx::texture>&
{
    static asset_handle<gfx::texture> texture;
    return texture;
}

auto material::get_cull_type() const -> cull_type
{
    return cull_type_;
}

void material::set_cull_type(cull_type val)
{
    if(cull_type_ == val)
    {
        return;
    }
    cull_type_ = val;
    mark_changed(material_property_id::cull_type);
}

auto material::get_content_version(render_change::mask changes) const -> uint64_t
{
    render_change_values versions{};
    add_content_versions(versions);
    uint64_t version = 0;
    for_each_aspect(changes,
                    [&](uint32_t i)
                    {
                        version += versions[i];
                    });
    return version;
}

void material::add_change_keys(render_change_values& keys) const
{
    const auto& state = state_revisions_.get_each();
    const auto& instance_values = instance_values_revisions_.get_each();
    for(uint32_t i = 0; i < render_change::count; ++i)
    {
        keys[i] += state[i] + instance_values[i];
    }
    add_content_versions(keys);
}

void material::add_content_versions(render_change_values& /*keys*/) const
{
}

void material::copy_unreflected_values(const material& /*source*/)
{
}

auto get_cull_state(cull_type cull, bool is_mirrored) -> uint64_t
{
    switch(get_drawn_cull(cull, is_mirrored))
    {
        case cull_type::counter_clockwise:
            return BGFX_STATE_CULL_CCW;
        case cull_type::clockwise:
            return BGFX_STATE_CULL_CW;
        default:
            return 0;
    }
}

auto material::get_cull_state(bool is_mirrored) const -> uint64_t
{
    return unravel::get_cull_state(get_cull_type(), is_mirrored);
}

auto material::get_render_states(bool is_mirrored) const -> uint64_t
{
    return BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_WRITE_Z | BGFX_STATE_MSAA | gfx::depth_test_nearer |
           get_cull_state(is_mirrored);
}


auto material::write_instance_constants(math::vec4* out) const -> uint32_t
{
    return 0;
}

} // namespace unravel
