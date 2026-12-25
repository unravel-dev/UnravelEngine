#include "gpu_light_buffer.h"

#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/ecs.h>
#include <engine/profiler/profiler.h>
#include <engine/rendering/ecs/components/camera_component.h>
#include <engine/rendering/ecs/components/light_component.h>

#include <algorithm>

namespace unravel
{
namespace
{
namespace ANONYMOUS
{
/// Layout of the light buffer: a flat array of vec4, matching BUFFER_RO(_, vec4, _).
auto get_vec4_buffer_layout() -> const bgfx::VertexLayout&
{
    static const bgfx::VertexLayout layout = []()
    {
        bgfx::VertexLayout decl;
        decl.begin().add(bgfx::Attrib::TexCoord0, 4, bgfx::AttribType::Float).end();
        return decl;
    }();
    return layout;
}
}

/// How much of @p l, at @p position, the camera of @p eyes that is nearest to it sees (light::compute_draw_fade).
auto compute_nearest_draw_fade(const light& l, const math::vec3& position, hpp::span<const math::vec3> eyes) -> float
{
    float fade = eyes.empty() ? 1.0f : 0.0f;
    for(size_t i = 0; i < eyes.size() && fade < 1.0f; ++i)
    {
        fade = math::max(fade, l.compute_draw_fade(position, eyes[i]));
    }
    return fade;
}

auto to_gpu_light_type(light_type type) -> gpu_light_buffer::gpu_light_type
{
    switch(type)
    {
        case light_type::point:
            return gpu_light_buffer::gpu_light_type::point;
        case light_type::directional:
            return gpu_light_buffer::gpu_light_type::directional;
        case light_type::spot:
        default:
            return gpu_light_buffer::gpu_light_type::spot;
    }
}

} // namespace

auto gpu_light_buffer::init() -> bool
{
    shutdown();
    // One light's worth up front so the handle is always valid to bind, even with no lights.
    ensure_capacity(light_vec4_stride);
    return is_valid();
}

void gpu_light_buffer::shutdown()
{
    if(bgfx::isValid(buffer_))
    {
        bgfx::destroy(buffer_);
        buffer_ = {bgfx::kInvalidHandle};
    }
    capacity_vec4_ = 0;
    light_count_ = 0;
    data_.clear();
}

namespace
{
/// FNV-1a 64-bit offset basis and prime.
constexpr uint64_t fnv_offset_basis = 1469598103934665603ull;
constexpr uint64_t fnv_prime = 1099511628211ull;
} // namespace

void light_eyes::ask(const void* viewer, const math::vec3& eye, uint64_t frame)
{
    const auto known = std::find_if(viewers_.begin(),
                                    viewers_.end(),
                                    [&](const viewer_eye& entry)
                                    {
                                        return entry.viewer == viewer;
                                    });
    if(known == viewers_.end())
    {
        viewers_.push_back({viewer, eye, frame, 1});
        return;
    }
    if(known->frame != frame)
    {
        known->interval = frame - known->frame;
        known->frame = frame;
    }
    known->eye = eye;
}

auto light_eyes::collect(uint64_t frame) -> hpp::span<const math::vec3>
{
    // A camera that does not count yet stays known for as long as one may wait between two renders: its next ask tells
    // how far apart they are.
    constexpr uint64_t forgotten_after = uint64_t(camera_component::MAX_RENDER_EVERY) * 2u;
    viewers_.erase(std::remove_if(viewers_.begin(),
                                  viewers_.end(),
                                  [&](const viewer_eye& entry)
                                  {
                                      return frame - entry.frame > forgotten_after;
                                  }),
                   viewers_.end());
    eyes_.clear();
    for(const auto& entry : viewers_)
    {
        if(frame - entry.frame <= entry.interval * 2u)
        {
            eyes_.push_back(entry.eye);
        }
    }
    return eyes_;
}

void light_eyes::clear()
{
    viewers_.clear();
    eyes_.clear();
}

void gpu_light_buffer::ensure_capacity(uint32_t required_vec4)
{
    if(bgfx::isValid(buffer_) && required_vec4 <= capacity_vec4_)
    {
        return;
    }
    if(bgfx::isValid(buffer_))
    {
        bgfx::destroy(buffer_);
    }
    // Dynamic buffers cannot grow through update() -- a write past the allocated size is
    // silently dropped and the shader reads zeros -- so capacity is tracked and the buffer
    // recreated, with slack so a scene gaining lights does not recreate it every frame.
    capacity_vec4_ = required_vec4 + required_vec4 / 2u + light_vec4_stride * 16u;
    buffer_ = bgfx::createDynamicVertexBuffer(capacity_vec4_, ANONYMOUS::get_vec4_buffer_layout(),
                                              BGFX_BUFFER_COMPUTE_READ);
    // A fresh buffer holds nothing yet, whatever the content hash says.
    buffer_uploaded_ = false;
}

void gpu_light_buffer::update(scene& scn, intensity_kind kind, hpp::span<const math::vec3> eyes)
{
    APP_SCOPE_PERF("Rendering/GPU Light Buffer");
    data_.clear();
    entities_.clear();
    light_count_ = 0;
    scn.registry->view<transform_component, light_component, active_component>().each(
        [&](auto entity, auto&& transform_comp, auto&& light_comp, auto&& /*active*/)
        {
            entities_.push_back(entity);
            const auto& light = light_comp.get_light();
            // A light that adds nothing (disabled, or for the GI an indirect intensity of 0) keeps a record
            // with zero intensity and no shadows: the record order and count stay stable, so turning
            // a light on or off relights only its own reach instead of the whole scene.
            const auto world_transform = light_component::get_light_frame(transform_comp.get_transform_global());
            const auto position = world_transform.get_position();
            float fade = compute_nearest_draw_fade(light, position, eyes);
            float intensity = light.intensity;
            if(kind == intensity_kind::indirect)
            {
                intensity *= light.indirect_intensity;
                fade = math::round(fade * indirect_fade_steps) / indirect_fade_steps;
            }
            intensity *= fade;
            const bool contributes = light_comp.is_enabled() && intensity > 0.0f;
            const auto direction = world_transform.z_unit_axis();
            const auto source_axis = light.compute_source_axis(world_transform.y_unit_axis());
            const auto type = to_gpu_light_type(light.type);
            float range = 0.0f;
            float cos_inner = 0.0f;
            float cos_outer = 0.0f;
            if(light.type == light_type::point)
            {
                range = light.point_data.range;
            }
            else if(light.type == light_type::spot)
            {
                range = light.spot_data.get_range();
                // Half angles, matching what the per-light direct shaders are given.
                cos_inner = math::cos(math::radians(light.spot_data.get_inner_angle() * 0.5f));
                cos_outer = math::cos(math::radians(light.spot_data.get_outer_angle() * 0.5f));
            }
            const size_t base = data_.size();
            data_.resize(base + size_t(light_vec4_stride) * 4u, 0.0f);
            float* dst = data_.data() + base;
            dst[0] = position.x;
            dst[1] = position.y;
            dst[2] = position.z;
            dst[3] = float(static_cast<uint32_t>(type));
            dst[4] = direction.x;
            dst[5] = direction.y;
            dst[6] = direction.z;
            dst[7] = range;
            // Same color as the deferred direct-lighting pass: the surface cache's lighting and directly-lit
            // pixels must agree on the light's color (atmosphere transmittance included).
            const auto light_color_linear = light_comp.get_linear_color();
            dst[8] = light_color_linear.x;
            dst[9] = light_color_linear.y;
            dst[10] = light_color_linear.z;
            dst[11] = contributes ? intensity : 0.0f;
            dst[12] = cos_inner;
            dst[13] = cos_outer;
            // The emitter, as the direct pass gets it in u_light_source.
            dst[14] = light.type == light_type::directional ? 0.0f : light.source_radius;
            // The share of the light its shadows take away, 0 for a light that casts none: GI traces their visibility,
            // as the direct lighting pass shadows them.
            dst[15] = contributes && light.casts_shadows ? light.shadow_params.strength : 0.0f;
            dst[16] = source_axis.x;
            dst[17] = source_axis.y;
            dst[18] = source_axis.z;
            ++light_count_;
        });
    // FNV-1a over the exact bytes the GPU receives gates the upload: re-staging an unchanged
    // light set every frame is, on Vulkan, continuous staging-allocator churn for identical bytes.
    uint64_t hash = fnv_offset_basis;
    const auto* bytes = reinterpret_cast<const uint8_t*>(data_.data());
    for(size_t i = 0; i < data_.size() * sizeof(float); ++i)
    {
        hash = (hash ^ bytes[i]) * fnv_prime;
    }
    if(hash != content_hash_)
    {
        ++revision_;
    }
    if(data_.empty())
    {
        // Nothing to upload; the next populated frame's hash differs and uploads whatever it holds.
        content_hash_ = hash;
        return;
    }
    ensure_capacity(uint32_t(data_.size() / 4u));
    if(hash == content_hash_ && buffer_uploaded_)
    {
        return;
    }
    content_hash_ = hash;
    buffer_uploaded_ = true;
    bgfx::update(buffer_, 0, bgfx::copy(data_.data(), uint32_t(data_.size() * sizeof(float))));
}

} // namespace unravel
