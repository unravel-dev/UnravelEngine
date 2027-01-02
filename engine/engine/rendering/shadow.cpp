#include "shadow.h"
#include "bgfx/bgfx.h"

#include <engine/rendering/pipeline/deferred/pipeline.h>
#include <engine/defaults/defaults.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/engine.h>
#include <engine/events.h>
#include <engine/profiler/profiler.h>
#include <engine/rendering/camera.h>
#include <engine/rendering/cascade_placement.h>
#include <engine/rendering/ecs/components/camera_component.h>
#include <engine/rendering/ecs/components/model_component.h>
#include <engine/rendering/ecs/components/particle_emitter_component.h>
#include <engine/rendering/ecs/systems/rendering_system.h>
#include <engine/rendering/material.h>
#include <engine/rendering/material_graph/graph_material.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/model.h>
#include <engine/rendering/render_feature_support.h>
#include <engine/rendering/renderer.h>
#include <engine/rendering/skinning_palette_buffer.h>

#include <graphics/index_buffer.h>
#include <graphics/render_pass.h>
#include <graphics/render_view.h>
#include <graphics/texture.h>
#include <graphics/vertex_buffer.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <iterator>
#include <utility>

namespace unravel
{
namespace shadow
{

namespace
{

/// ESM's depth multiplier is set as for a map that holds depths from 0.5 to 1; the maps hold them from 0 to 1.
constexpr float ESM_DEPTH_MULTIPLIER_SCALE = 0.5f;

/// What every caster draws with, but for the sides it culls (apply_shadow_cull) and the color of a map that has one.
constexpr uint64_t SHADOW_CASTER_STATE = BGFX_STATE_WRITE_Z | BGFX_STATE_DEPTH_TEST_LESS | BGFX_STATE_MSAA;

/// Draws where the stencil mask of a stencil-packed point light (submit_stencil_mask) holds the reference it is
/// combined with: 1 for the faces that lie across the map, 0 for the ones that lie along it.
constexpr uint32_t SHADOW_FACE_STENCIL = BGFX_STENCIL_TEST_EQUAL | BGFX_STENCIL_FUNC_RMASK(0xff) |
                                         BGFX_STENCIL_OP_FAIL_S_KEEP | BGFX_STENCIL_OP_FAIL_Z_KEEP |
                                         BGFX_STENCIL_OP_PASS_Z_KEEP;

/// The error a cluster may have in a shadow map, in texels of the map. With a larger one leaves and twigs get thinner, which shows
/// in their shadows.
constexpr float SHADOW_CLUSTER_ALLOWED_TEXELS = 1.0f / 3.0f;
/// That of the last of several cascades: it is seen from afar, holds the most casters, and moves an edge by as much itself.
constexpr float SHADOW_CLUSTER_ALLOWED_FAR_TEXELS = 1.0f;
/// From how many cascades on the last one begins far away.
constexpr uint8_t SHADOW_CLUSTER_FAR_CASCADES = 3;

auto apply_shadow_cull(uint64_t base_state, cull_type cull) -> uint64_t
{
    return base_state | get_cull_state(cull, false);
}

/// Sets the state of a caster that culls @p cull.
void set_caster_state(cull_type cull, const caster_render_state& render_state)
{
    bgfx::setStencil(render_state.stencil);
    bgfx::setState(apply_shadow_cull(render_state.state, cull));
}

/// The edge of a map of resolution @p t, in texels.
auto get_map_size(sm_resolution t) -> uint16_t
{
    switch(t)
    {
        case sm_resolution::low:
            return 256;

        case sm_resolution::medium:
            return 512;

        case sm_resolution::very_high:
            return 2048;

        default:
            return 1024;
    }
}

/// The contrast the Inspector's preview shows @p l's map with: perspective 1 / z depth lies close to 1, the other
/// kinds spread over the whole range.
auto get_preview_power(const light& l) -> float
{
    const bool is_perspective_depth = l.type != light_type::directional && l.get_shadow_map_depth() == sm_depth::invz;
    return is_perspective_depth ? 5.0f : 1.0f;
}

void mtxYawPitchRoll(float* _result, float _yaw, float _pitch, float _roll)
{
    float sroll = bx::sin(_roll);
    float croll = bx::cos(_roll);
    float spitch = bx::sin(_pitch);
    float cpitch = bx::cos(_pitch);
    float syaw = bx::sin(_yaw);
    float cyaw = bx::cos(_yaw);

    _result[0] = sroll * spitch * syaw + croll * cyaw;
    _result[1] = sroll * cpitch;
    _result[2] = sroll * spitch * cyaw - croll * syaw;
    _result[3] = 0.0f;
    _result[4] = croll * spitch * syaw - sroll * cyaw;
    _result[5] = croll * cpitch;
    _result[6] = croll * spitch * cyaw + sroll * syaw;
    _result[7] = 0.0f;
    _result[8] = cpitch * syaw;
    _result[9] = -spitch;
    _result[10] = cpitch * cyaw;
    _result[11] = 0.0f;
    _result[12] = 0.0f;
    _result[13] = 0.0f;
    _result[14] = 0.0f;
    _result[15] = 1.0f;
}

/// Sets a triangle that covers the view of set_quad_view on the next draw.
void set_screen_triangle()
{
    if(3 != bgfx::getAvailTransientVertexBuffer(3, PosColorTexCoord0Vertex::get_layout()))
    {
        return;
    }
    bgfx::TransientVertexBuffer vb;
    bgfx::allocTransientVertexBuffer(&vb, 3, PosColorTexCoord0Vertex::get_layout());
    auto* vertices = reinterpret_cast<PosColorTexCoord0Vertex*>(vb.data);
    constexpr float corners[3][2] = {{-1.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 2.0f}};
    for(uint32_t corner = 0; corner < 3; ++corner)
    {
        auto& vertex = vertices[corner];
        vertex.m_x = corners[corner][0];
        vertex.m_y = corners[corner][1];
        vertex.m_z = 0.0f;
        vertex.m_rgba = 0xffffffff;
        vertex.m_u = corners[corner][0];
        vertex.m_v = corners[corner][1];
    }
    bgfx::setVertexBuffer(0, &vb);
}

/// The grid, in metres, the cascades' origin snaps the camera position to (shadowmap_generator::origin_).
constexpr double CASCADE_ORIGIN_STEP = 64.0;
/// Render frames a caster's shadow must hold still before it joins a light's static copy: one that changed recently
/// is expected to change again, and every caster joining or leaving renders the copy again.
constexpr uint64_t MOVER_SETTLE_FRAMES = 30;
/// Casters that hold still a light needs in reach before it draws over a static copy: below that, drawing them again
/// costs less than restoring the whole tile.
constexpr uint32_t STATIC_COPY_MIN_CASTERS = 4;

/// The most render passes one light's maps take: four cascades, each with the three views that leave out hidden clusters
/// (shadow_map_occlusion). A blurred cascade takes three, a point light ten at most: its static copy and its map with a view
/// ahead and four faces each.
constexpr bgfx::ViewId SHADOW_MAX_LIGHT_PASSES = 16;
/// Those of a directional light, whose cascades take one more each where only a part of them is drawn again.
constexpr bgfx::ViewId SHADOW_MAX_SUN_PASSES = SHADOW_MAX_LIGHT_PASSES + ShadowMapRenderTargets::Count;

/// What the maps clear to: the blur fails on completely white regions.
constexpr uint32_t SHADOW_CLEAR_COLOR = 0xfefefefe;
constexpr float SHADOW_CLEAR_DEPTH = 1.0f;
constexpr uint8_t SHADOW_CLEAR_STENCIL = 0;

/// How many clusters a cascade lists at least where it leaves out the hidden ones (shadow_map_occlusion): with fewer, building the
/// depth pyramids takes longer than drawing what they hide. The pyramids cost as much as the map has texels, its casters only about
/// as much as it is wide, so a map twice as wide needs twice the clusters.
constexpr auto get_least_tested_clusters(uint32_t map_size) -> uint32_t
{
    constexpr uint32_t CLUSTERS_PER_TEXEL_OF_WIDTH = 88;
    constexpr uint32_t LEAST_WIDTH = 1024;
    return CLUSTERS_PER_TEXEL_OF_WIDTH * std::max(map_size, LEAST_WIDTH);
}

/// Where a view lies in the texture it is read from, in uv.
struct map_placement
{
    float size[2] = {1.0f, 1.0f};
    float center[2] = {0.5f, 0.5f};
};

/// Where a point light's faces lie in its map: a quarter each, or stencil-packed a half each, in which two lie across
/// the map and two along it, over one another (set_local_light_views).
constexpr map_placement QUARTER_FACES[TetrahedronFaces::Count] = {{{0.5f, 0.5f}, {0.25f, 0.25f}},
                                                                  {{0.5f, 0.5f}, {0.75f, 0.25f}},
                                                                  {{0.5f, 0.5f}, {0.25f, 0.75f}},
                                                                  {{0.5f, 0.5f}, {0.75f, 0.75f}}};
constexpr map_placement PACKED_FACES[TetrahedronFaces::Count] = {{{1.0f, 0.5f}, {0.5f, 0.25f}},
                                                                 {{1.0f, 0.5f}, {0.5f, 0.75f}},
                                                                 {{0.5f, 1.0f}, {0.25f, 0.5f}},
                                                                 {{0.5f, 1.0f}, {0.75f, 0.5f}}};

/// Yaw and pitch of a point light's faces, and the roll that lays a stencil-packed one across the map or along it, in
/// degrees.
constexpr float TETRAHEDRON_ANGLES[TetrahedronFaces::Count][3] = {{0.0f, 27.36780516f, 180.0f},
                                                                  {180.0f, 27.36780516f, 0.0f},
                                                                  {-90.0f, -27.36780516f, 90.0f},
                                                                  {90.0f, -27.36780516f, -90.0f}};

/// The directions of a point light's faces (TetrahedronFaces), by which the lighting picks the face of a receiver.
constexpr float TETRAHEDRON_NORMALS[TetrahedronFaces::Count][4] = {{0.0f, -0.57735026f, 0.81649661f, 0.0f},
                                                                    {0.0f, -0.57735026f, -0.81649661f, 0.0f},
                                                                    {-0.81649661f, 0.57735026f, 0.0f, 0.0f},
                                                                    {0.81649661f, 0.57735026f, 0.0f, 0.0f}};

constexpr const char* SHADOW_MAP_PASS_NAMES[ShadowMapRenderTargets::Count] = {
    "Shadowmap Pass 1", "Shadowmap Pass 2", "Shadowmap Pass 3", "Shadowmap Pass 4"};

constexpr const char* SHADOW_PART_CLEAR_PASS_NAMES[ShadowMapRenderTargets::Count] = {
    "Shadowmap Part Clear 1", "Shadowmap Part Clear 2", "Shadowmap Part Clear 3", "Shadowmap Part Clear 4"};

constexpr const char* SHADOW_LAST_DEPTH_PASS_NAMES[ShadowMapRenderTargets::Count] = {
    "Shadowmap Last Depth 1", "Shadowmap Last Depth 2", "Shadowmap Last Depth 3", "Shadowmap Last Depth 4"};
constexpr const char* SHADOW_DRAWN_DEPTH_PASS_NAMES[ShadowMapRenderTargets::Count] = {
    "Shadowmap Drawn Depth 1", "Shadowmap Drawn Depth 2", "Shadowmap Drawn Depth 3", "Shadowmap Drawn Depth 4"};
constexpr const char* SHADOW_REVEALED_PASS_NAMES[ShadowMapRenderTargets::Count] = {
    "Shadowmap Revealed 1", "Shadowmap Revealed 2", "Shadowmap Revealed 3", "Shadowmap Revealed 4"};

constexpr const char* SHADOW_VERTICAL_BLUR_PASS_NAMES[ShadowMapRenderTargets::Count] = {
    "Shadowmap VBlur Pass 0", "Shadowmap VBlur Pass 1", "Shadowmap VBlur Pass 2", "Shadowmap VBlur Pass 3"};

constexpr const char* SHADOW_HORIZONTAL_BLUR_PASS_NAMES[ShadowMapRenderTargets::Count] = {
    "Shadowmap HBlur Pass 0", "Shadowmap HBlur Pass 1", "Shadowmap HBlur Pass 2", "Shadowmap HBlur Pass 3"};

/// Sets @p view up to draw set_screen_triangle over the square of @p size texels at @p x, @p y of @p target.
void set_quad_view(bgfx::ViewId view, uint16_t x, uint16_t y, uint16_t size, bgfx::FrameBufferHandle target)
{
    float quad_view[16];
    float quad_proj[16];
    bx::mtxIdentity(quad_view);
    bx::mtxOrtho(quad_proj, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 100.0f, 0.0f, false);
    bgfx::setViewRect(view, x, y, size, size);
    bgfx::setViewTransform(view, quad_view, quad_proj);
    bgfx::setViewFrameBuffer(view, target);
}

/// Writes the matrix from clip space to the uv of a view placed at @p placement into @p result. The depth stays what the map
/// holds: a cascade's runs from 0 at its light-side plane to 1 at the far one.
void make_map_bias(float (&result)[16], const map_placement& placement = {})
{
    bx::mtxIdentity(result);
    result[0] = 0.5f * placement.size[0];
    // The texture's v runs down the light view's up axis.
    result[5] = -0.5f * placement.size[1];
    result[12] = placement.center[0];
    result[13] = placement.center[1];
}

/// Width over height of a view @p fov_x by @p fov_y degrees wide.
auto get_view_aspect(float fov_x, float fov_y) -> float
{
    return bx::tan(bx::toRad(fov_x * 0.5f)) / bx::tan(bx::toRad(fov_y * 0.5f));
}

/// Mixes @p value into a cached-map key (shadow map caching).
auto mix_key(uint64_t key, uint64_t value) -> uint64_t
{
    return uint64_t(batch_collector_detail::mix_hash(size_t(key ^ (value + 0x9e3779b97f4a7c15ULL + (key << 6) + (key >> 2)))));
}

/// Mixes the exact bits of @p count floats into a cached-map key.
auto mix_floats(uint64_t key, const float* values, size_t count) -> uint64_t
{
    for(size_t index = 0; index < count; ++index)
    {
        uint32_t bits = 0;
        std::memcpy(&bits, &values[index], sizeof(bits));
        key = mix_key(key, bits);
    }
    return key;
}

/// The origin of cascades around @p camera_position that had @p origin: that one until the camera is well past the cell of a grid of
/// CASCADE_ORIGIN_STEP around it, as another draws every cascade again.
auto hold_cascade_origin(const math::vec3& origin, const math::vec3& camera_position) -> math::vec3
{
    const glm::dvec3 position(camera_position);
    const glm::dvec3 offset = glm::abs(position - glm::dvec3(origin));
    const bool is_near = glm::all(glm::lessThan(offset, glm::dvec3(CASCADE_ORIGIN_STEP * 0.75)));
    return is_near ? origin : math::vec3(glm::round(position / CASCADE_ORIGIN_STEP) * CASCADE_ORIGIN_STEP);
}

std::atomic<bool> map_caching_enabled{true};
std::atomic<uint64_t> cached_maps_epoch{1};

/// The world-to-map matrix @p matrix (bx layout), which takes offsets from @p matrix_origin, for offsets from
/// @p view_origin: the move between the two origins folded in, in double, so neither large position is rounded into it.
auto shadow_matrix_for_view_origin(const float* matrix, const math::vec3& matrix_origin, const math::vec3& view_origin)
    -> math::mat4
{
    const glm::dvec3 move = glm::dvec3(view_origin) - glm::dvec3(matrix_origin);
    return math::mat4(glm::dmat4(math::make_mat4(matrix)) * glm::translate(glm::dmat4(1.0), move));
}

/// Whether the shadow of @p caster may lie outside of its world bounds. @p record is the one of a model, null for what is none.
auto is_unbounded_caster(const shadow_visibility_data& caster, const model_cull_record* record) -> bool
{
    if(record != nullptr)
    {
        return record->has_unbounded_shadow;
    }
    return caster.instances != nullptr ? caster.instances->has_unbounded_mesh_shadow() : caster.geometry->has_unbounded_shadow();
}

} // namespace

auto view_depth_axis::of(const camera& cam) -> view_depth_axis
{
    const math::mat4 view = cam.get_view_relative().get_matrix();
    return {{view[0][2], view[1][2], view[2][2]}, cam.get_position()};
}

auto view_depth_axis::make_row(const math::vec3& origin) const -> math::vec4
{
    const double move = glm::dot(glm::dvec3(direction), glm::dvec3(origin) - glm::dvec3(eye));
    return {direction, float(move)};
}

void set_map_caching_enabled(bool enabled)
{
    if(map_caching_enabled.exchange(enabled, std::memory_order_relaxed) != enabled)
    {
        invalidate_cached_maps();
    }
}

auto is_map_caching_enabled() -> bool
{
    return map_caching_enabled.load(std::memory_order_relaxed);
}

void invalidate_cached_maps()
{
    cached_maps_epoch.fetch_add(1, std::memory_order_relaxed);
}

auto get_cached_maps_epoch() -> uint64_t
{
    return cached_maps_epoch.load(std::memory_order_relaxed);
}

auto make_light_projection(float fov_y_degrees, float aspect, float near_plane, float far_plane, bool is_linear_depth)
    -> light_projection
{
    /// Row-major elements that map view z to clip z: the scale and the offset.
    constexpr size_t PROJ_Z_SCALE_INDEX = 10;
    constexpr size_t PROJ_Z_OFFSET_INDEX = 14;
    light_projection result;
    bx::mtxProj(result.cull_proj, fov_y_degrees, aspect, near_plane, far_plane, false);
    bx::memCopy(result.render_proj, result.cull_proj, sizeof(result.render_proj));
    // For linear depth, prevent depth division by variable w-component in shaders and divide
    // here by far plane.
    if(is_linear_depth)
    {
        result.render_proj[PROJ_Z_SCALE_INDEX] /= far_plane;
        result.render_proj[PROJ_Z_OFFSET_INDEX] /= far_plane;
    }
    return result;
}

shadowmap_generator::shadowmap_generator(std::shared_ptr<shadow_resources> resources) : resources_(std::move(resources))
{
}

shadowmap_generator::~shadowmap_generator()
{
    shadow_atlas::get().release(get_atlas_owner());
    destroy_own_maps();
}

void shadowmap_generator::destroy_own_maps()
{
    bool destroyed = false;
    for(int i = 0; i < ShadowMapRenderTargets::Count; ++i)
    {
        if(bgfx::isValid(rt_shadow_map_[i]))
        {
            bgfx::destroy(rt_shadow_map_[i]);
            rt_shadow_map_[i] = {bgfx::kInvalidHandle};
            destroyed = true;
        }
    }

    if(bgfx::isValid(rt_blur_))
    {
        bgfx::destroy(rt_blur_);
        rt_blur_ = {bgfx::kInvalidHandle};
    }
    drawn_cascades_ = {};
    if(destroyed)
    {
        invalidate_view_keys();
    }
}

void shadowmap_generator::invalidate_view_keys()
{
    for(auto& is_valid : view_key_valid_)
    {
        is_valid = false;
    }
    casters_key_valid_ = false;
    static_copy_valid_ = false;
}

auto shadowmap_generator::has_cascades() const -> bool
{
    return settings_.type == light_type::directional;
}

auto shadowmap_generator::get_packing() const -> pack_depth
{
    return settings_.impl == sm_impl::vsm ? pack_depth::vsm : pack_depth::depth;
}

auto shadowmap_generator::has_color_maps() const -> bool
{
    return has_filtered_maps(settings_.impl);
}

auto shadowmap_generator::get_rt_texture(uint8_t split) const -> bgfx::TextureHandle
{
    if(uses_atlas_)
    {
        return split == 0 && atlas_tile_ ? shadow_atlas::get().get_depth_texture() : bgfx::TextureHandle{bgfx::kInvalidHandle};
    }
    if(!bgfx::isValid(rt_shadow_map_[split]))
    {
        return {bgfx::kInvalidHandle};
    }

    return bgfx::getTexture(rt_shadow_map_[split]);
}

auto shadowmap_generator::get_depth_render_program() const -> gpu_program::ptr
{
    const auto& program = resources_->get_programs().draw_depth;
    program->set_wanted(true);
    return program;
}

auto shadowmap_generator::pick_program(const shadow_programs::caster_programs& programs) const -> gpu_program&
{
    return *programs[size_t(settings_.depth)][size_t(get_packing())];
}

auto shadowmap_generator::get_sampling_params() const -> math::vec4
{
    return {0.0f, 0.0f, values_.filter_offset[0], values_.filter_offset[1]};
}

void shadowmap_generator::submit_values(const math::vec3& view_origin) const
{
    const auto& uniforms = resources_->get_uniforms();
    const auto& values = values_;
    gfx::set_uniform(uniforms.u_params0, math::vec4(0.0f, 0.0f, values.strength, float(settings_.cascade_count)));
    gfx::set_uniform(uniforms.u_params1,
                     math::vec4(values.bias, values.normal_offset, values.filter_params[0], values.filter_params[1]));
    gfx::set_uniform(uniforms.u_params2,
                     math::vec4(values.preview_power,
                                values.shows_coverage ? 1.0f : 0.0f,
                                values.texel_size,
                                values.cascade_fade_start));
    gfx::set_uniform(uniforms.u_sm_sampling_params, get_sampling_params());
    gfx::set_uniform(uniforms.u_shadow_bias_params, values.bias_params);
    gfx::set_uniform(uniforms.u_shadow_axis_u, values.axis_u);
    gfx::set_uniform(uniforms.u_shadow_axis_v, values.axis_v);

    // The stored matrices take offsets from origin_; the reading view's are from view_origin.
    if(has_cascades())
    {
        gfx::set_uniform(uniforms.u_csm_far_distances, values.csm_far_distances);
        gfx::set_uniform(uniforms.u_csm_depth_row, values.csm_depth.make_row(view_origin));
        gfx::set_uniform(uniforms.u_csm_texel_world, values.csm_texel_world);
        for(uint8_t ii = 0; ii < ShadowMapRenderTargets::Count; ++ii)
        {
            gfx::set_uniform(uniforms.u_shadow_map_matrices[ii],
                             shadow_matrix_for_view_origin(shadow_map_mtx_[ii], origin_, view_origin));
        }
        return;
    }
    gfx::set_uniform(uniforms.u_persp_texel_params, values.persp_texel_params);
    gfx::set_uniform(uniforms.u_light_mtx, shadow_matrix_for_view_origin(light_mtx_, origin_, view_origin));
    if(settings_.type == light_type::point)
    {
        for(uint8_t ii = 0; ii < TetrahedronFaces::Count; ++ii)
        {
            // Applied after u_lightMtx: a face's matrix holds no position.
            gfx::set_uniform(uniforms.u_shadow_map_matrices[ii], math::make_mat4(shadow_map_mtx_[ii]));
            gfx::set_uniform(uniforms.u_tetra_normals[ii], TETRAHEDRON_NORMALS[ii]);
        }
    }
}

void shadowmap_generator::submit_uniforms(uint8_t stage, uint8_t compare_stage, const math::vec3& view_origin) const
{
    submit_values(view_origin);

    const auto& uniforms = resources_->get_uniforms();
    // Depth is point sampled (interpolated, it is neither of the two surfaces it lies between), with clamped edges. VSM and
    // ESM maps interpolate.
    const uint32_t sampler_flags = (has_color_maps() ? 0u : uint32_t(BGFX_SAMPLER_POINT)) | BGFX_SAMPLER_UVW_CLAMP;
    // Bilinear comparison: each fetch filters the results of the 2x2 texels around it.
    constexpr uint32_t compare_flags = BGFX_SAMPLER_COMPARE_LEQUAL | BGFX_SAMPLER_MIP_POINT | BGFX_SAMPLER_UVW_CLAMP;
    const bool compares = compare_stage != no_compare_stage && settings_.impl == sm_impl::pcf;
    const auto bind_map = [&](uint8_t index, bgfx::TextureHandle map)
    {
        bgfx::setTexture(stage + index, uniforms.s_shadow_maps[index]->native_handle(), map, sampler_flags);
        if(compares)
        {
            bgfx::setTexture(compare_stage + index, uniforms.s_shadow_depths[index]->native_handle(), map, compare_flags);
        }
    };
    if(uses_atlas_)
    {
        if(!atlas_tile_)
        {
            return;
        }
        bind_map(0, shadow_atlas::get().get_depth_texture());
        gfx::set_uniform(uniforms.u_shadow_atlas_rect, atlas_rect_);
        return;
    }
    // Every stage gets a map: the programs sample all of them (the directional ones every cascade), and WebGPU rejects
    // a program whose stage holds no texture. A cascade past the light's split count takes the first one's maps,
    // which the shader never selects.
    if(!bgfx::isValid(rt_shadow_map_[0]))
    {
        return;
    }
    for(uint8_t ii = 0; ii < ShadowMapRenderTargets::Count; ++ii)
    {
        bind_map(ii, bgfx::getTexture(bgfx::isValid(rt_shadow_map_[ii]) ? rt_shadow_map_[ii] : rt_shadow_map_[0]));
    }
}

auto shadowmap_generator::already_resolved() const -> bool
{
    // A tile rendered before the atlas last moved its tiles holds another light's texels, or none.
    const bool is_tile_current = !uses_atlas_ || atlas_generation_ == shadow_atlas::get().get_generation();
    return last_resolve_frame_ == gfx::get_render_frame() && is_tile_current;
}

void shadowmap_generator::mark_resolved()
{
    last_resolve_frame_ = gfx::get_render_frame();
    out_of_passes_frame_ = UINT64_MAX;
    atlas_generation_ = shadow_atlas::get().get_generation();
}

auto shadowmap_generator::needs_clear() const -> bool
{
    // A new or moved tile holds whatever the atlas held there.
    return needs_clear_ || (uses_atlas_ && atlas_generation_ != shadow_atlas::get().get_generation());
}

auto shadowmap_generator::uses_shadow_atlas(const light& l) -> bool
{
    const bool is_local = l.type == light_type::spot || l.type == light_type::point;
    return l.casts_shadows && is_local && !has_filtered_maps(l.shadow_params.type);
}

auto shadowmap_generator::make_atlas_request(const light& l, float importance) const -> shadow_atlas_request
{
    return {get_atlas_owner(), get_map_size(l.shadow_params.resolution), importance};
}

auto shadowmap_generator::has_shadow_map() const -> bool
{
    return !is_out_of_passes() && (uses_atlas_ ? atlas_tile_.has_value() : bgfx::isValid(rt_shadow_map_[0]));
}

auto shadowmap_generator::is_out_of_passes() const -> bool
{
    return out_of_passes_frame_ != UINT64_MAX;
}

auto shadowmap_generator::is_settled_this_frame() const -> bool
{
    return already_resolved() || out_of_passes_frame_ == gfx::get_render_frame();
}

auto shadowmap_generator::get_map_uv_rect() const -> math::vec4
{
    return uses_atlas_ ? math::vec4(atlas_rect_[0], atlas_rect_[1], atlas_rect_[2], atlas_rect_[3]) : math::vec4(0.0f, 0.0f, 1.0f, 1.0f);
}

auto shadowmap_generator::get_atlas_tile() const -> hpp::optional<shadow_atlas_tile>
{
    return uses_atlas_ ? atlas_tile_ : hpp::optional<shadow_atlas_tile>{};
}

auto shadowmap_generator::has_linear_depth() const -> bool
{
    return settings_.depth == sm_depth::linear;
}

auto shadowmap_generator::get_world_to_map(uint8_t face, const math::vec3& view_origin) const -> math::mat4
{
    // The lighting pass: u_lightMtx for a spot light; u_shadowMapMtx<face> after u_lightMtx for a point light.
    const math::mat4 light_matrix = shadow_matrix_for_view_origin(light_mtx_, origin_, view_origin);
    if(settings_.type != light_type::point)
    {
        return light_matrix;
    }
    const uint8_t last_face = uint8_t(TetrahedronFaces::Count - 1);
    return math::make_mat4(shadow_map_mtx_[face < last_face ? face : last_face]) * light_matrix;
}

void shadowmap_generator::update_atlas_tile()
{
    const auto& atlas = shadow_atlas::get();
    const auto tile = atlas.find(get_atlas_owner());
    const uint64_t placement = atlas.find_placement(get_atlas_owner());
    // Placed again, even on the same square: another light may have rendered there in between.
    if(tile != atlas_tile_ || placement != atlas_placement_)
    {
        needs_clear_ = true;
    }
    atlas_tile_ = tile;
    atlas_placement_ = placement;
    if(!tile)
    {
        return;
    }
    const float atlas_size = float(atlas.get_size());
    atlas_rect_[0] = float(tile->x) / atlas_size;
    // View rects count rows from the top, as v does.
    atlas_rect_[1] = float(tile->y) / atlas_size;
    atlas_rect_[2] = float(tile->size) / atlas_size;
    atlas_rect_[3] = float(tile->size) / atlas_size;
}

void shadowmap_generator::read_light(const light& l)
{
    const auto& params = l.shadow_params;
    settings_.type = l.type;
    settings_.impl = params.type;
    settings_.depth = l.get_shadow_map_depth();
    settings_.is_blurred = false;

    values_.strength = params.strength;
    values_.bias = params.bias;
    values_.normal_offset = params.normal_bias;
    values_.bias_params[0] = params.slope_bias;
    values_.preview_power = get_preview_power(l);
    values_.shows_coverage = params.show_coverage;
    settings_.near_plane = params.near_plane;

    switch(l.type)
    {
        case light_type::spot:
            settings_.far_plane = l.spot_data.range;
            break;
        case light_type::point:
            settings_.far_plane = l.point_data.range;
            settings_.is_stencil_packed = l.point_shadow_params.stencil_pack;
            break;
        default:
            settings_.far_plane = params.far_plane;
            // A file may hold any count; the light has a map for each cascade it renders.
            settings_.cascade_count = std::clamp(l.directional_shadow_params.num_splits,
                                                 uint8_t(1),
                                                 uint8_t(ShadowMapRenderTargets::Count));
            break;
    }

    const auto set_filter = [this](float x_offset, float y_offset, float param = 0.0f, float depth_multiplier = 0.0f)
    {
        values_.filter_offset[0] = x_offset;
        values_.filter_offset[1] = y_offset;
        values_.filter_params[0] = param;
        values_.filter_params[1] = depth_multiplier;
    };
    switch(params.type)
    {
        case sm_impl::pcss:
            set_filter(params.pcss.penumbra_x_offset, params.pcss.penumbra_y_offset);
            break;
        case sm_impl::vsm:
            settings_.is_blurred = params.vsm.do_blur;
            set_filter(params.vsm.blur_x_offset,
                       params.vsm.blur_y_offset,
                       params.vsm.min_variance,
                       params.vsm.depth_multiplier);
            break;
        case sm_impl::esm:
            settings_.is_blurred = params.esm.do_blur;
            set_filter(params.esm.blur_x_offset,
                       params.esm.blur_y_offset,
                       params.esm.hardness,
                       params.esm.depth_multiplier * ESM_DEPTH_MULTIPLIER_SCALE);
            break;
        default:
            // Nothing: the programs of a PCF map have its reach (get_pcf_kernel).
            set_filter(0.0f, 0.0f);
            break;
    }
}

void shadowmap_generator::update(const camera& cam, const light& l, const math::transform& ltrans)
{
    direction_ = ltrans.z_unit_axis();
    // A spot or point light's matrices take offsets from the light; the cascades set theirs from the camera.
    origin_ = ltrans.get_position();
    light_bounds_ = l.compute_world_bounds_sphere(origin_, direction_);

    const shadow_map_settings last_settings = settings_;
    read_light(l);
    place_maps(l, last_settings);
    values_.texel_size = 1.0f / float(current_shadow_map_size_);
    switch(settings_.type)
    {
        case light_type::spot:
            fit_spot_map(l);
            break;
        case light_type::point:
            fit_point_map(l);
            break;
        default:
            fit_cascades(l, cam);
            break;
    }
    update_bias_values();
}

void shadowmap_generator::place_maps(const light& l, const shadow_map_settings& last_settings)
{
    const uint16_t size = get_map_size(l.shadow_params.resolution);
    const bool was_in_atlas = uses_atlas_;
    uses_atlas_ = uses_shadow_atlas(l);
    if(uses_atlas_)
    {
        // The map lives in the light's atlas tile, at the tile's edge (the request, or less while the atlas is full).
        destroy_own_maps();
        update_atlas_tile();
        current_shadow_map_size_ = atlas_tile_ ? atlas_tile_->size : size;
        return;
    }
    if(was_in_atlas)
    {
        shadow_atlas::get().release(get_atlas_owner());
        atlas_tile_.reset();
    }
    // Only a light that blurs its maps has a target for it.
    const bool is_blur_target_right = settings_.is_blurred == bgfx::isValid(rt_blur_);
    const bool are_maps_kept = !was_in_atlas && is_blur_target_right && current_shadow_map_size_ == size &&
                               last_settings.impl == settings_.impl && last_settings.type == settings_.type &&
                               last_settings.is_stencil_packed == settings_.is_stencil_packed &&
                               last_settings.cascade_count == settings_.cascade_count;
    if(!are_maps_kept)
    {
        create_own_maps(size);
    }
}

void shadowmap_generator::create_own_maps(uint16_t size)
{
    destroy_own_maps();
    invalidate_view_keys();
    needs_clear_ = true;
    current_shadow_map_size_ = size;

    if(!has_color_maps())
    {
        for(uint8_t ii = 0; ii < get_map_count(); ++ii)
        {
            rt_shadow_map_[ii] = create_shadow_depth_target(size, uses_stencil_mask(), "Shadow Map");
        }
        return;
    }
    // Float color: a packed UNORM8 depth decodes with an error of metres on a deep directional map. The depth beside it only
    // sorts a map's casters while they are drawn, so the maps share one.
    const auto color_format =
        get_packing() == pack_depth::vsm ? bgfx::TextureFormat::RG32F : bgfx::TextureFormat::R32F;
    const auto depth_format = uses_stencil_mask() ? bgfx::TextureFormat::D24S8 : bgfx::TextureFormat::D32F;
    const bgfx::TextureHandle depth =
        bgfx::createTexture2D(size, size, false, 1, depth_format, BGFX_TEXTURE_RT_WRITE_ONLY);
    for(uint8_t ii = 0; ii < get_map_count(); ++ii)
    {
        const bgfx::TextureHandle textures[] = {
            bgfx::createTexture2D(size, size, false, 1, color_format, BGFX_TEXTURE_RT), depth};
        rt_shadow_map_[ii] = bgfx::createFrameBuffer(uint8_t(std::size(textures)), textures, true);
    }
    if(settings_.is_blurred)
    {
        rt_blur_ = bgfx::createFrameBuffer(size, size, color_format);
    }
}

auto shadowmap_generator::get_absolute_view(uint8_t view) const -> math::mat4
{
    return math::make_mat4(light_view_[view]) * glm::translate(math::mat4(1.0f), -origin_);
}

auto shadowmap_generator::get_projection(uint8_t view) const -> ProjType::Enum
{
    return uses_stencil_mask() && view >= TetrahedronFaces::Blue ? ProjType::Vertical : ProjType::Horizontal;
}

auto shadowmap_generator::get_view_transform(uint8_t view) const -> view_transform
{
    return {light_view_[view], light_proj_[has_cascades() ? view : uint8_t(get_projection(view))]};
}

auto shadowmap_generator::get_view_rect(uint8_t view) const -> view_rect
{
    const uint16_t full = current_shadow_map_size_;
    const uint16_t half = current_shadow_map_size_ / 2;
    if(settings_.type != light_type::point)
    {
        return {0, 0, full, full};
    }
    const auto column = uint16_t((view % 2) * half);
    const auto row = uint16_t((view / 2) * half);
    if(!settings_.is_stencil_packed)
    {
        return {column, row, half, half};
    }
    // The first two faces lie across the map, one above the other, the others along it, side by side.
    return view < TetrahedronFaces::Blue ? view_rect{0, column, full, half} : view_rect{column, 0, half, full};
}

void shadowmap_generator::fit_spot_map(const light& l)
{
    const light_projection projection = make_light_projection(l.spot_data.get_outer_angle(),
                                                              1.0f,
                                                              l.shadow_params.near_plane,
                                                              settings_.far_plane,
                                                              has_linear_depth());
    bx::memCopy(light_proj_[ProjType::Horizontal], projection.render_proj, sizeof(projection.render_proj));
    // From the light itself (origin_), along its direction: the view holds no position.
    bx::mtxLookAt(light_view_[0], bx::Vec3{0.0f, 0.0f, 0.0f}, bx::Vec3{direction_.x, direction_.y, direction_.z});
    light_frustums_[0].update(get_absolute_view(0), math::make_mat4(projection.cull_proj));

    float bias[16];
    make_map_bias(bias);
    float clip_to_map[16];
    bx::mtxMul(clip_to_map, light_proj_[ProjType::Horizontal], bias);
    bx::mtxMul(light_mtx_, light_view_[0], clip_to_map);
}

void shadowmap_generator::fit_point_map(const light& l)
{
    const auto& params = l.point_shadow_params;
    light_projection projections[ProjType::Count];
    const auto set_projection = [&](ProjType::Enum type, float fov, float aspect)
    {
        projections[type] = make_light_projection(fov,
                                                  aspect,
                                                  l.shadow_params.near_plane,
                                                  settings_.far_plane,
                                                  has_linear_depth());
        bx::memCopy(light_proj_[type], projections[type].render_proj, sizeof(light_proj_[type]));
    };
    const float fov_x = 143.98570868f + 7.8f + params.fov_x_adjust;
    const float fov_y = 125.26438968f + 3.0f + params.fov_y_adjust;
    set_projection(ProjType::Horizontal, fov_y, get_view_aspect(fov_x, fov_y));
    if(settings_.is_stencil_packed)
    {
        const float packed_fov_x = 143.98570868f + 3.51f + params.fov_x_adjust;
        const float packed_fov_y = 125.26438968f + 9.85f + params.fov_y_adjust;
        set_projection(ProjType::Vertical, packed_fov_x, get_view_aspect(packed_fov_x, packed_fov_y));
    }

    const auto& placements = settings_.is_stencil_packed ? PACKED_FACES : QUARTER_FACES;
    for(uint8_t face = 0; face < TetrahedronFaces::Count; ++face)
    {
        const float* angles = TETRAHEDRON_ANGLES[face];
        const float roll = settings_.is_stencil_packed ? angles[2] : 0.0f;
        float rotation[16];
        mtxYawPitchRoll(rotation, bx::toRad(angles[0]), bx::toRad(angles[1]), bx::toRad(roll));
        // From the light itself (origin_): the face's view holds no position.
        bx::mtxTranspose(light_view_[face], rotation);
        const ProjType::Enum projection = get_projection(face);
        light_frustums_[face].update(get_absolute_view(face), math::make_mat4(projections[projection].cull_proj));

        float bias[16];
        make_map_bias(bias, placements[face]);
        float view_proj[16];
        bx::mtxMul(view_proj, light_view_[face], light_proj_[projection]);
        bx::mtxMul(shadow_map_mtx_[face], view_proj, bias);
    }
    // Receivers arrive as offsets from the light (origin_): the faces' matrices take them as they are.
    bx::mtxIdentity(light_mtx_);
}

void shadowmap_generator::fit_cascades(const light& l, const camera& cam)
{
    const auto& params = l.directional_shadow_params;
    // The cascades take offsets from the camera position on a grid of CASCADE_ORIGIN_STEP (origin_): small numbers
    // anywhere in the world, and a still map keeps its matrices (and its cache key) while the camera moves within a
    // cell.
    cascade_origin_ = hold_cascade_origin(cascade_origin_, cam.get_position());
    origin_ = cascade_origin_;

    values_.cascade_fade_start = get_cascade_fade_start(settings_.far_plane, params.last_border);
    values_.csm_depth = view_depth_axis::of(cam);
    // Fixed sizes placed around the view (held_cascades): edges hold still while the camera moves or turns.
    cascade_settings settings;
    settings.near_plane = l.shadow_params.near_plane;
    settings.far_plane = settings_.far_plane;
    settings.split_ends[0] = params.split_1;
    settings.split_ends[1] = params.split_2;
    settings.split_ends[2] = params.split_3;
    settings.fade_start = values_.cascade_fade_start;
    settings.cascade_count = settings_.cascade_count;
    settings.fov_y_degrees = cam.get_fov();
    settings.aspect = cam.get_aspect_ratio();
    settings.map_size = current_shadow_map_size_;
    settings.stabilize = params.stabilize;
    held_cascades_.update(settings, origin_, direction_, cam, is_map_caching_enabled());

    parts_ = {};
    // The projection the cascades are cropped from.
    float base_proj[16];
    bx::mtxOrtho(base_proj, -1.0f, 1.0f, -1.0f, 1.0f, -settings_.far_plane, settings_.far_plane, 0.0f, false);
    float bias[16];
    make_map_bias(bias);
    for(uint8_t ii = 0; ii < held_cascades_.get_count(); ++ii)
    {
        const held_cascade& cascade = held_cascades_.get(ii);
        const cascade_crop& crop = cascade.crop;
        // The end of the cascade's slice: the shaders scale the filter by it and fade the last cascade toward it.
        values_.csm_far_distances[ii] = crop.split_far;
        // One texel of this cascade in world units, the unit every bias is expressed in.
        values_.csm_texel_world[ii] = crop.texel_world;
        // Where the world's texel grid starts in the map: the casters' dither keeps to the world's texels with it.
        cascade_dither_origins_[ii] = get_cascade_dither_origin(crop, cascade.light.origin, current_shadow_map_size_);

        // Each looks the way the light shone when it was placed, whatever the camera does; what it holds is in its projection.
        std::copy_n(math::value_ptr(cascade.light.view), 16, light_view_[ii]);
        float crop_matrix[16];
        bx::mtxIdentity(crop_matrix);
        crop_matrix[0] = crop.scale;
        crop_matrix[5] = crop.scale;
        crop_matrix[12] = crop.offset[0];
        crop_matrix[13] = crop.offset[1];
        crop_matrix[14] = -crop.depth_center;
        bx::mtxMul(light_proj_[ii], crop_matrix, base_proj);
        const math::mat4 absolute_view = get_absolute_view(ii);
        light_frustums_[ii].update(absolute_view, math::make_mat4(light_proj_[ii]));
        if(ii > 0)
        {
            const math::bbox& box = cascade.left_out;
            float box_proj[16];
            bx::mtxOrtho(box_proj, box.min.x, box.max.x, box.min.y, box.max.y, box.min.z, box.max.z, 0.0f, false);
            left_out_frustums_[ii].update(absolute_view, math::make_mat4(box_proj));
        }

        float clip_to_map[16];
        bx::mtxMul(clip_to_map, light_proj_[ii], bias);
        bx::mtxMul(shadow_map_mtx_[ii], light_view_[ii], clip_to_map);
    }
}

void shadowmap_generator::update_bias_values()
{
    // A map's depth is proj[10] * z + proj[14] for ortho and linear maps and proj[10] + proj[14] / z for perspective 1/z
    // maps; the crop matrices of the cascades do not touch z. The shader turns a world-space bias into the map's depth with
    // these derivatives.
    float* params = values_.bias_params;
    params[1] = params[2] = params[3] = 0.0f;
    std::fill(std::begin(values_.axis_u), std::end(values_.axis_u), 0.0f);
    std::fill(std::begin(values_.axis_v), std::end(values_.axis_v), 0.0f);
    if(has_cascades())
    {
        // The axes stay zero: the shader takes each cascade's receiver plane from its matrix, as they may face different ways.
        params[1] = light_proj_[0][10];
        return;
    }
    const float map_size = float(current_shadow_map_size_);
    const float* proj = light_proj_[ProjType::Horizontal];
    params[1] = proj[10];
    params[2] = -proj[14];
    params[3] = params[2];
    // Map extent per unit distance along the light axis: 2 z / proj[0] wide, 2 z / proj[5] tall.
    float* persp = values_.persp_texel_params;
    persp[1] = 2.0f / proj[0];
    persp[2] = 2.0f / proj[5];
    if(settings_.type == light_type::spot)
    {
        persp[0] = persp[2] / map_size;
        // +v of the map runs down the light view's up axis.
        const float* view = light_view_[0];
        for(int axis = 0; axis < 3; ++axis)
        {
            values_.axis_u[axis] = view[4 * axis];
            values_.axis_v[axis] = -view[4 * axis + 1];
        }
        return;
    }
    // Point light: every tetrahedron face covers half the map height; the stencil-packed
    // vertical faces use their own projection for the depth derivative. The axes stay zero:
    // the shader takes each face's receiver plane from its face matrix (omniPlaneGradient).
    persp[0] = persp[2] / (map_size * 0.5f);
    if(settings_.is_stencil_packed)
    {
        params[3] = -light_proj_[ProjType::Vertical][14];
    }
}

void shadowmap_generator::generate_shadowmaps(const shadow_map_models_t& models,
                                              model_render_records& records,
                                              const camera& cam,
                                              ::unravel::rendering::pipeline_stats* stats)
{
    graph_camera_position_ = cam.get_position();
    if(uses_atlas_ && !atlas_tile_)
    {
        // Not even the smallest tile was free: the light shades unshadowed this frame (has_shadow_map).
        mark_resolved();
        return;
    }

    const bool is_directional = has_cascades();

    // Work out what every view would draw, then render only the views whose content changed (shadow map caching): the
    // others keep last frame's content, untouched (no clear, no draws). Decided before any view is set up: a light
    // that renders nothing takes no views.
    update_asked_clusters();
    shadow_collection collection = prepare_shadow_casters(models, records, cam);
    uint64_t view_keys[ShadowMapRenderTargets::Count] = {};
    uint8_t render_views = 0;
    if(!collection.reuse_all && is_directional)
    {
        render_views = find_stale_cascades(models, collection.unbounded_views, view_keys);
    }
    else if(!collection.reuse_all && find_changed_views(collection.content_hash, view_keys) != 0u)
    {
        // The faces share one clear, and the stencil-packed ones overlap: they render together.
        render_views = uint8_t((1u << get_view_count()) - 1u);
    }
    if(render_views != 0u && !has_passes_for_maps())
    {
        // Not resolved: the maps hold what they held, under the keys they had, until a frame has passes for them.
        out_of_passes_frame_ = gfx::get_render_frame();
        held_casters_.clear();
        return;
    }
    mark_resolved();
    if(stats != nullptr)
    {
        // A local light's map counts once, a cascade once each.
        const uint32_t view_count = get_view_count();
        const uint32_t rendered = is_directional ? uint32_t(bx::countBits(uint32_t(render_views))) : (render_views != 0u ? 1u : 0u);
        const uint32_t regions = is_directional ? view_count : 1u;
        stats->shadow_maps_rendered += rendered;
        stats->shadow_maps_reused += regions - rendered;
    }
    // Every view holds this collection's content once the views below render: the next time the casters key matches,
    // nothing needs collecting.
    if(!collection.reuse_all)
    {
        casters_key_ = collection.casters_key;
        casters_key_valid_ = true;
    }
    if(render_views == 0u)
    {
        return;
    }

    // A local light with casters that move in reach draws only them, over its static copy. The copy renders first, in
    // views of its own, when the casters that hold still changed.
    const bool uses_static_copy = can_use_static_copy(collection);
    if(uses_static_copy)
    {
        refresh_static_copy(models, records, cam, collection, stats);
        collect_shadow_casters(models, records, cam, caster_filter::movers_only, render_views, collection);
        note_asked_clusters(0);
        if(stats != nullptr)
        {
            stats->shadow_maps_restored++;
        }
    }
    else
    {
        collect_shadow_casters(models, records, cam, caster_filter::all, render_views, collection);
        note_asked_clusters(uint8_t(render_views & ~get_part_views()));
    }

    // Views are taken only for what this light renders: a frame has a fixed number of them for all its lights.
    const map_views views = take_map_views(render_views, uses_static_copy);
    if(is_directional)
    {
        begin_cascades(views, render_views);
    }
    else
    {
        // The restore writes every texel of the tile: only the stencil the mask starts from is cleared.
        const uint16_t restored_flags = uses_stencil_mask() ? BGFX_CLEAR_STENCIL : BGFX_CLEAR_NONE;
        begin_local_light_map(views,
                              uses_atlas_ ? shadow_atlas::get().get_frame_buffer() : rt_shadow_map_[0],
                              uses_static_copy ? restored_flags : get_map_clear_flags());
        if(uses_static_copy)
        {
            submit_static_copy_restore(*views.ahead);
        }
    }
    submit_shadow_casters(render_views, views, collection, stats);
    needs_clear_ = collection.has_casters;
    keep_view_keys(render_views, view_keys);

    if(collection.anything_collected && settings_.is_blurred)
    {
        blur_maps(render_views);
    }
}

void shadowmap_generator::keep_view_keys(uint8_t render_views, const uint64_t keys[ShadowMapRenderTargets::Count])
{
    for(uint8_t ii = 0; ii < get_view_count(); ++ii)
    {
        if((render_views & (1u << ii)) != 0u)
        {
            view_keys_[ii] = keys[ii];
            // A view a geometry caster could not be drawn into renders again next frame.
            view_key_valid_[ii] = (missed_geometry_views_ & (1u << ii)) == 0u;
        }
    }
    if(missed_geometry_views_ != 0u)
    {
        casters_key_valid_ = false;
    }
}

auto shadowmap_generator::has_passes_for_maps() const -> bool
{
    if(has_cascades())
    {
        return gfx::render_pass::get_passes_left() >= SHADOW_MAX_SUN_PASSES;
    }
    return gfx::render_pass::can_spare_passes(SHADOW_MAX_LIGHT_PASSES);
}

auto shadowmap_generator::take_map_views(uint8_t render_views, bool is_restored) const -> map_views
{
    map_views views;
    if(is_restored || settings_.type == light_type::point)
    {
        views.ahead = gfx::render_pass("Shadowmap Pass 0").id;
    }
    for(uint8_t ii = 0; ii < get_view_count(); ++ii)
    {
        if((render_views & (1u << ii)) == 0u)
        {
            continue;
        }
        const bool is_tested = tests_occlusion(ii);
        if(is_tested)
        {
            // Before the map is cleared: what hides its casters first is what it still shows.
            const uint32_t size = current_shadow_map_size_;
            shadow_map_occlusion& occlusion = views.occlusion[ii].emplace();
            occlusion.map = {bgfx::getTexture(rt_shadow_map_[ii]), {size, size}};
            occlusion.last = drawn_cascades_[ii]->place;
            occlusion.last_depth = gfx::render_pass(SHADOW_LAST_DEPTH_PASS_NAMES[ii]).id;
        }
        if(parts_[ii])
        {
            views.part_clears[ii] = gfx::render_pass(SHADOW_PART_CLEAR_PASS_NAMES[ii]).id;
        }
        views.maps[ii] = gfx::render_pass(SHADOW_MAP_PASS_NAMES[ii]).id;
        if(is_tested)
        {
            views.occlusion[ii]->drawn_depth = gfx::render_pass(SHADOW_DRAWN_DEPTH_PASS_NAMES[ii]).id;
            views.occlusion[ii]->revealed = gfx::render_pass(SHADOW_REVEALED_PASS_NAMES[ii]).id;
        }
    }
    return views;
}

auto shadowmap_generator::tests_occlusion(uint8_t view) const -> bool
{
    if(!resources_->get_casters().cluster_batches[view].has_batches() || !get_cluster_draws()->can_test_occlusion())
    {
        return false;
    }
    // Color maps share their depth, so none of them holds what hid its casters last.
    const bool keeps_depth = has_cascades() && !has_color_maps() && drawn_cascades_[view].has_value();
    if(!keeps_depth)
    {
        return false;
    }
    // The pyramids are of the whole map, however little of it is drawn.
    const float drawn_share = parts_[view] ? parts_[view]->tiles.get_share() : 1.0f;
    return float(drawn_cascades_[view]->listed_clusters) * drawn_share >= float(get_least_tested_clusters(current_shadow_map_size_));
}

auto shadowmap_generator::holds_clip_depth() const -> bool
{
    // Without perspective the linear depth is that of clip space.
    return !has_color_maps() && (has_cascades() || !has_linear_depth());
}

auto shadowmap_generator::uses_stencil_mask() const -> bool
{
    return settings_.type == light_type::point && settings_.is_stencil_packed;
}

void shadowmap_generator::begin_cascades(const map_views& views, uint8_t render_views) const
{
    for(uint8_t ii = 0; ii < get_view_count(); ++ii)
    {
        if((render_views & (1u << ii)) == 0u)
        {
            continue;
        }
        if(parts_[ii])
        {
            submit_part_clear(views.part_clears[ii], ii);
        }
        begin_cascade_view(views.maps[ii], ii, parts_[ii] ? uint16_t(BGFX_CLEAR_NONE) : get_map_clear_flags());
        if(views.occlusion[ii])
        {
            begin_cascade_view(views.occlusion[ii]->revealed, ii, BGFX_CLEAR_NONE);
        }
    }
}

void shadowmap_generator::submit_part_clear(bgfx::ViewId view, uint8_t cascade) const
{
    bgfx::setViewRect(view, 0, 0, current_shadow_map_size_, current_shadow_map_size_);
    bgfx::setViewTransform(view, nullptr, nullptr);
    bgfx::setViewFrameBuffer(view, rt_shadow_map_[cascade]);
    bgfx::setVertexBuffer(0, &part_quads_[cascade]);
    bgfx::setState(BGFX_STATE_WRITE_Z | BGFX_STATE_DEPTH_TEST_ALWAYS);
    auto& program = *resources_->get_programs().stencil_mask;
    program.begin();
    bgfx::submit(view, program.native_handle());
    program.end();
}

void shadowmap_generator::begin_cascade_view(bgfx::ViewId view, uint8_t cascade, uint16_t clear_flags) const
{
    const view_rect rect = get_view_rect(cascade);
    bgfx::setViewRect(view, rect.x, rect.y, rect.width, rect.height);
    if(parts_[cascade])
    {
        const auto tiles = parts_[cascade]->tiles.get_extent();
        const uint32_t tile_size = current_shadow_map_size_ / raster_tiles::side;
        bgfx::setViewScissor(view,
                             uint16_t(tiles.first_column * tile_size),
                             uint16_t(tiles.first_row * tile_size),
                             uint16_t((tiles.end_column - tiles.first_column) * tile_size),
                             uint16_t((tiles.end_row - tiles.first_row) * tile_size));
    }
    const view_transform transform = get_view_transform(cascade);
    bgfx::setViewTransform(view, transform.view, transform.projection);
    // The cascades' views take offsets from origin_ (gfx::set_view_origin).
    gfx::set_view_origin(view, math::value_ptr(origin_));
    // Their casters' dither counts from where the world's texel grid starts in each map.
    const float dither_origin[2] = {cascade_dither_origins_[cascade].x, cascade_dither_origins_[cascade].y};
    gfx::set_view_dither_origin(view, dither_origin);
    bgfx::setViewFrameBuffer(view, rt_shadow_map_[cascade]);
    bgfx::setViewClear(view, clear_flags, SHADOW_CLEAR_COLOR, SHADOW_CLEAR_DEPTH, SHADOW_CLEAR_STENCIL);
    bgfx::touch(view);
}

void shadowmap_generator::begin_local_light_map(const map_views& views,
                                                bgfx::FrameBufferHandle target,
                                                uint16_t clear_flags) const
{
    set_local_light_views(views, target);
    if(clear_flags != BGFX_CLEAR_NONE)
    {
        // A spot light's map clears in its one draw view, which has the same target and rect: a view of its own for
        // the clear opens one more render pass per light.
        const bgfx::ViewId view = views.ahead.value_or(views.maps[0]);
        bgfx::setViewClear(view, clear_flags, SHADOW_CLEAR_COLOR, SHADOW_CLEAR_DEPTH, SHADOW_CLEAR_STENCIL);
        bgfx::touch(view);
    }
    if(uses_stencil_mask())
    {
        submit_stencil_mask(*views.ahead);
    }
}

void shadowmap_generator::blur_maps(uint8_t render_views) const
{
    const auto& uniforms = resources_->get_uniforms();
    const auto blur =
        [&](const char* name, bgfx::FrameBufferHandle from, bgfx::FrameBufferHandle to, gpu_program& program)
    {
        const gfx::render_pass pass(name);
        set_quad_view(pass.id, 0, 0, current_shadow_map_size_, to);
        bgfx::setTexture(4, uniforms.s_shadow_maps[0]->native_handle(), bgfx::getTexture(from));
        gfx::set_uniform(uniforms.u_sm_sampling_params, get_sampling_params());
        bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A);
        set_screen_triangle();
        program.begin();
        bgfx::submit(pass.id, program.native_handle());
        program.end();
    };

    const auto& programs = resources_->get_programs();
    const auto packing = size_t(get_packing());
    for(uint8_t ii = 0; ii < get_map_count(); ++ii)
    {
        if((render_views & (1u << ii)) != 0u)
        {
            blur(SHADOW_VERTICAL_BLUR_PASS_NAMES[ii],
                 rt_shadow_map_[ii],
                 rt_blur_,
                 *programs.vertical_blur[packing]);
            blur(SHADOW_HORIZONTAL_BLUR_PASS_NAMES[ii],
                 rt_blur_,
                 rt_shadow_map_[ii],
                 *programs.horizontal_blur[packing]);
        }
    }
}

auto shadowmap_generator::make_caster_views() const -> caster_views
{
    caster_views views;
    for(uint8_t ii = 0; ii < get_view_count(); ++ii)
    {
        views[ii].frustum = &light_frustums_[ii];
        views[ii].left_out = has_cascades() && ii > 0 ? &left_out_frustums_[ii] : nullptr;
        views[ii].part = parts_[ii] ? &*parts_[ii] : nullptr;
    }
    return views;
}

auto shadowmap_generator::get_view_count() const -> uint8_t
{
    switch(settings_.type)
    {
        case light_type::spot:
            return 1;
        case light_type::point:
            return TetrahedronFaces::Count;
        default:
            return settings_.cascade_count;
    }
}

auto shadowmap_generator::get_map_count() const -> uint8_t
{
    return has_cascades() ? settings_.cascade_count : uint8_t(1);
}

auto shadowmap_generator::make_caster_test(const camera& cam) const -> caster_test
{
    caster_test test;
    test.views = make_caster_views();
    test.view_count = get_view_count();
    if(!has_cascades())
    {
        test.light_bounds = &light_bounds_;
        return test;
    }
    // A cascade leaves out a caster whose shadow cannot reach the view. Resolved once per pass over the casters - get_frustum()
    // resolves lazily and the caster loops must not be the one to trigger it.
    const math::frustum& camera_view = cam.get_frustum();
    for(uint8_t ii = 0; ii < test.view_count; ++ii)
    {
        const held_cascade& cascade = held_cascades_.get(ii);
        const auto* held = cascade.seen.find();
        test.views[ii].seen = held != nullptr ? held : &camera_view;
        test.views[ii].light_direction = cascade.light.direction;
        test.views[ii].shadow_distance = settings_.far_plane;
    }
    return test;
}

auto shadowmap_generator::is_skinned_batching_enabled() const -> bool
{
    return batch_collector::is_skinned_mesh_batching_enabled() &&
           pick_program(resources_->get_programs().casters_skinned_instanced).is_valid();
}

auto shadowmap_generator::get_cluster_draws() const -> shadow_cluster_draws*
{
    return pick_program(resources_->get_programs().casters_clustered).is_valid() ? resources_->get_cluster_draws() : nullptr;
}

auto shadowmap_generator::is_baked_animation_enabled() const -> bool
{
    return pick_program(resources_->get_programs().casters_baked_instanced).is_valid();
}

auto shadowmap_generator::prepare_shadow_casters(const shadow_map_models_t& models,
                                                 model_render_records& records,
                                                 const camera& cam) -> shadow_collection
{
    shadow_collection collection;
    const uint64_t batching_bits = uint64_t(batch_collector::is_static_mesh_batching_enabled()) |
                                   uint64_t(is_skinned_batching_enabled()) << 1u |
                                   uint64_t(is_baked_animation_enabled()) << 2u;
    compute_caster_facts(models, records, cam, batching_bits, collection);
    if(can_reuse_all_views(collection.casters_key))
    {
        collection.reuse_all = true;
    }
    return collection;
}

void shadowmap_generator::compute_caster_facts(const shadow_map_models_t& models,
                                               model_render_records& records,
                                               const camera& cam,
                                               uint64_t batching_bits,
                                               shadow_collection& collection)
{
    const uint8_t view_count = get_view_count();
    const uint64_t frame = gfx::get_render_frame();
    // held_casters_ tells what changed in which of the cascades. A local light's maps are drawn whole, or over its static copy.
    const bool is_local = !has_cascades();
    uint64_t key = mix_key(mix_key(batching_bits, models.size()), arrived_clusters_);
    uint64_t static_key = 0;
    for(uint8_t ii = 0; ii < view_count; ++ii)
    {
        const uint64_t settings_key = compute_view_settings_key(ii);
        key = mix_key(key, settings_key);
        static_key = mix_key(static_key, settings_key);
    }
    const bool has_unbounded_materials = graph_material::has_unbounded_shadows();
    caster_facts_.resize(models.size());
    for(size_t caster_index = 0; caster_index < models.size(); ++caster_index)
    {
        const auto& element = models[caster_index];
        auto& facts = caster_facts_[caster_index];
        const entt::entity entity = element.entity.entity();
        // The caster test of the pose-aware world AABB. Bind-pose local bounds are never used - they don't track
        // node/bone animation. This is the model-level reject in front of the per-submesh tests, which fall back to
        // "visible" while a model's proxy bounds are stale (model_component::get_submit_extras); the world bounds are
        // always valid. It also carries the nested-cascade rule: a cascade leaves out a model whole in the one before it.
        facts.view_mask = element.view_mask;
        const bool is_model = element.is_model();
        const model_cull_record* record = nullptr;
        float screen_radius_squared = 0.0f;
        if(facts.view_mask != 0u && is_model)
        {
            record = records.find(element.slot);
            screen_radius_squared = compute_bounds_screen_radius_squared(element.world_bounds, cam);
            // A model too small in the camera's view to be drawn casts no shadow either.
            if(record->is_too_small(screen_radius_squared))
            {
                facts.view_mask = 0u;
            }
        }
        facts.lod_index = 0;
        facts.content_hash = 0;
        facts.is_mover = true;
        key = mix_key(key, facts.view_mask);
        if(facts.view_mask == 0u)
        {
            continue;
        }
        collection.has_casters = true;
        if(has_unbounded_materials && is_unbounded_caster(element, record))
        {
            collection.unbounded_views |= facts.view_mask;
        }
        if(!is_model)
        {
            // Playing particles and scripted instances move every frame, as does geometry built for the camera; a
            // paused or frozen emitter, and geometry that holds still, keep their shadow.
            const uint64_t source_key = element.instances != nullptr ? element.instances->get_mesh_shadow_key()
                                                                     : element.geometry->get_shadow_key();
            facts.content_hash = source_key;
            key = mix_key(key, source_key);
            if(is_local)
            {
                collection.content_hash = mix_key(mix_key(collection.content_hash, facts.view_mask), source_key);
            }
            collection.has_movers = true;
            continue;
        }
        // Marked whether or not any of its parts is drawn: the boxes of the parts of a model that nothing marks go out of date, all of
        // them are drawn then, and it would come and go every other frame.
        records.mark_rendered(element.slot, frame);
        facts.lod_index = records.pick_lod(element.slot,
                                           cam,
                                           screen_radius_squared,
                                           ::unravel::rendering::pipeline::get_shadow_lod_bias());
        // When what a shadow reads of it last changed, a mesh that finished loading included: an edit it does not read
        // (an emissive pulse) keeps the map.
        const uint64_t change_frame = record->shadow_change_frame;
        facts.content_hash = mix_key(uint64_t(entt::to_integral(entity)), change_frame);
        key = mix_key(key, facts.lod_index);
        // held_casters_ knows which casters show a level of detail: what is drawn from clusters has none.
        if(is_local)
        {
            facts.content_hash = mix_key(facts.content_hash, facts.lod_index);
        }
        // A mask or an offset that follows the time or the camera changes the shadow every frame without an edit.
        if(record->is_shadow_animated)
        {
            facts.content_hash = mix_key(facts.content_hash, frame);
        }
        key = mix_key(key, facts.content_hash);
        if(!is_local)
        {
            continue;
        }
        collection.content_hash = mix_key(mix_key(collection.content_hash, facts.view_mask), facts.content_hash);
        facts.is_mover = record->is_shadow_animated || is_settling(change_frame, MOVER_SETTLE_FRAMES, frame);
        if(facts.is_mover)
        {
            collection.has_movers = true;
            continue;
        }
        static_key = mix_key(static_key, facts.view_mask);
        static_key = mix_key(static_key, facts.content_hash);
        ++collection.static_caster_count;
    }
    collection.casters_key = key;
    collection.static_key = static_key;
}

namespace
{
/// Adds to the batches of @p casters the shadows @p ways gives them of @p drawn, the model of @p element, at level of
/// detail @p lod_index: those of @p model_views, a bit each, that @p test gives each submesh. Returns the views it was
/// added to.
/// @param cluster_draws What takes the casts that are drawn from clusters; null for none.
/// @param info Takes how they are drawn.
auto collect_model_casts(const drawn_model& drawn,
                         const shadow_visibility_data& element,
                         uint32_t lod_index,
                         const model_draw_ways& ways,
                         const shadow_cluster_draws* cluster_draws,
                         const caster_test& test,
                         uint8_t model_views,
                         gathered_casters& casters,
                         caster_draw_info& info) -> uint8_t
{
    if(!ways.draws_batched())
    {
        return 0;
    }
    skinning_palette_buffer::model_rows palette_rows;
    if(ways.batches_skinned)
    {
        palette_rows = drawn.acquire_palette_rows(false);
    }
    // Every part of such a model casts where the model does.
    const bool is_same = drawn.has_parts() && test.holds(element.world_bounds, model_views);
    const auto get_mask = [&](const math::bbox& bounds)
    {
        return is_same ? model_views : test(bounds, model_views);
    };
    uint8_t collected_views = 0;
    const auto collect = [&](const model_draw& draw, uint8_t view_mask)
    {
        if(view_mask == 0u || !ways.batches(draw))
        {
            return;
        }
        batch_instance instance(draw.world);
        if(draw.is_skinned)
        {
            instance.palette_row = palette_rows.get_current(draw.submesh_index);
            instance.prev_palette_row = palette_rows.get_previous(draw.submesh_index);
            if(instance.palette_row == skinning_palette_rows::INVALID_ROW)
            {
                info.is_cut = true;
                return;
            }
        }
        const bool asks_clusters = cluster_draws != nullptr && draw.takes_clusters();
        const bool is_clustered = asks_clusters && cluster_draws->takes(drawn, draw);
        if(asks_clusters)
        {
            // The parts of a model often follow one another.
            if(casters.asked.empty() || casters.asked.back().shape != draw.shape)
            {
                casters.asked.push_back({draw.shape, 0});
            }
            casters.asked.back().view_mask |= view_mask;
        }
        info.reads_lod = info.reads_lod || !is_clustered;
        info.awaited = asks_clusters && !is_clustered ? draw.shape : info.awaited;
        instance.submesh_index = draw.submesh_index;
        const auto key = is_clustered ? draw.get_cluster_shadow_key() : draw.get_shadow_key();
        const size_t key_hash = shadow_batch_collector::get_key_hash(key);
        auto& collectors = draw.is_skinned ? casters.skinned_batches : is_clustered ? casters.cluster_batches : casters.batches;
        for(uint8_t view = 0; view < test.view_count; ++view)
        {
            if((view_mask & (1u << view)) == 0u)
            {
                continue;
            }
            auto* batch = collectors[view].find_or_add_batch(key,
                                                             key_hash,
                                                             [&]()
                                                             {
                                                                 return drawn.make_shadow_batch_key(draw, key);
                                                             });
            if(batch != nullptr)
            {
                batch->add_instance(instance);
                collected_views |= uint8_t(1u << view);
            }
        }
    };
    drawn.for_each_cast(lod_index, model_views, get_mask, collect);
    return collected_views;
}
} // namespace

void shadowmap_generator::collect_shadow_casters(const shadow_map_models_t& models,
                                                 model_render_records& records,
                                                 const camera& cam,
                                                 caster_filter filter,
                                                 uint8_t render_views,
                                                 shadow_collection& collection)
{
    auto& casters = resources_->get_casters();
    casters.clear();
    collection.anything_collected = false;
    collection.has_static_batches = false;
    collection.has_skinned_batches = false;
    collection.has_runs = false;
    collection.models_by_views = {};

    const bool static_batching_enabled = batch_collector::is_static_mesh_batching_enabled();
    const bool skinned_batching_enabled = is_skinned_batching_enabled();
    // Mesh particles are instanced whatever the project's batching setting: they have no other path.
    bool has_instanced_casters = false;

    // For CSM (directional lights) a caster fully inside what a cascade leaves to the one
    // before it is not drawn into it (held_cascade::left_out). This is exact ONLY because the
    // lighting shader samples the smallest cascade whose crop holds the receiver inside that band
    // (fs_pbr_lighting.sh, CalculateSurfaceShadow): a caster that shadows a receiver
    // shares its light-space xy, so whatever shadows a receiver of crop j lies in column
    // j and is drawn into map j. Selecting cascades by view distance instead would need
    // every caster in every cascade it touches. For point/spot lights, faces cover
    // different directions, so an object must be rendered to ALL faces where it is visible.
    const caster_test test = make_caster_test(cam);
    const uint64_t frame = gfx::get_render_frame();
    const auto* cluster_draws = get_cluster_draws();

    // Culled by compute_caster_facts (the view mask) and given their LODs there.
    const uint8_t part_views = get_part_views();
    for(size_t caster_index = 0; caster_index < models.size(); ++caster_index)
    {
        const auto& facts = caster_facts_[caster_index];
        auto drawn_views = uint8_t(facts.view_mask & render_views);
        for(uint32_t left = drawn_views & part_views; left != 0u; left &= left - 1u)
        {
            const auto view = uint8_t(bx::countTrailingZeros(left));
            if(!parts_[view]->touches(models[caster_index].world_bounds))
            {
                drawn_views &= uint8_t(~(1u << view));
            }
        }
        const bool is_wanted = filter == caster_filter::all || facts.is_mover == (filter == caster_filter::movers_only);
        if(drawn_views != 0u && is_wanted)
        {
            casters.taken.push_back({uint32_t(caster_index), drawn_views});
        }
    }
    const auto get_slot = [&](size_t index)
    {
        return index < casters.taken.size() ? models[casters.taken[index].index].slot : model_render_records::NO_SLOT;
    };
    for(size_t taken_index = 0; taken_index < casters.taken.size(); ++taken_index)
    {
        records.prefetch_draws(get_slot, taken_index);
        const auto [caster_index, view_mask] = casters.taken[taken_index];
        const auto& element = models[caster_index];
        const auto& facts = caster_facts_[caster_index];

        if(element.instances != nullptr)
        {
            bool collected = element.instances->collect_mesh_shadow_instances(casters.batches, view_mask);
            if(element.instances->collect_mesh_shadow_runs(casters.runs, view_mask))
            {
                collected = true;
                collection.has_runs = true;
            }
            // Scripted instance draws belong to no entity.
            auto* emitter = element.entity ? element.entity.try_get<particle_emitter_component>() : nullptr;
            if(collected && emitter != nullptr && emitter == element.instances)
            {
                // A shadow in view keeps renderer-based culling running the emitter, as it does for models.
                emitter->set_last_render_frame(frame);
            }
            has_instanced_casters = has_instanced_casters || collected;
            collection.anything_collected = collection.anything_collected || collected;
            continue;
        }
        if(element.geometry != nullptr)
        {
            // Drawn by submit_shadow_casters, into the views that render.
            casters.geometry.push_back({element.geometry, view_mask});
            collection.anything_collected = true;
            continue;
        }

        const auto drawn = records.open(element.slot, facts.lod_index);
        const auto ways = drawn.pick_ways(static_batching_enabled, skinned_batching_enabled);
        caster_draw_info info;
        // What draws alone draws its level of detail.
        info.reads_lod = ways.draws_alone();
        const uint8_t batched_views =
            collect_model_casts(drawn, element, facts.lod_index, ways, cluster_draws, test, view_mask, casters, info);
        if(has_cascades())
        {
            held_casters_.note_drawn(element.slot, info);
            // What found no room is drawn again, so the next frame has to look.
            casters_key_valid_ = casters_key_valid_ && !info.is_cut;
        }
        if(batched_views != 0u && ways.batches_skinned)
        {
            collection.has_skinned_batches = true;
        }
        if(ways.draws_alone())
        {
            // Drawn by submit_shadow_casters, into the views that render.
            casters.individuals.push_back({&element, facts.lod_index, view_mask, ways});
        }
        const uint8_t drawn_views = batched_views | (ways.draws_alone() ? view_mask : uint8_t(0));
        if(drawn_views != 0u)
        {
            ++collection.models_by_views[drawn_views];
            collection.anything_collected = true;
        }
    }

    collection.has_static_batches = static_batching_enabled || has_instanced_casters;
}

auto shadowmap_generator::count_drawn_casters(const shadow_collection& collection, uint8_t render_views) -> uint32_t
{
    uint32_t count = 0;
    for(size_t views = 0; views < collection.models_by_views.size(); ++views)
    {
        count += (views & render_views) != 0u ? collection.models_by_views[views] : 0u;
    }
    return count;
}

auto shadowmap_generator::count_held_casters(const shadow_map_models_t& models) const -> uint32_t
{
    uint32_t count = 0;
    for(size_t caster_index = 0; caster_index < models.size(); ++caster_index)
    {
        count += caster_facts_[caster_index].view_mask != 0u && models[caster_index].is_model() ? 1u : 0u;
    }
    return count;
}

auto shadowmap_generator::find_changed_views(uint64_t content_hash, uint64_t keys[ShadowMapRenderTargets::Count]) const -> uint8_t
{
    const bool is_caching = is_map_caching_enabled();
    uint8_t views = 0;
    for(uint8_t ii = 0; ii < get_view_count(); ++ii)
    {
        keys[ii] = mix_key(compute_view_settings_key(ii), content_hash);
        if(!is_caching || !view_key_valid_[ii] || view_keys_[ii] != keys[ii])
        {
            views |= uint8_t(1u << ii);
        }
    }
    return views;
}

auto shadowmap_generator::find_stale_cascades(const shadow_map_models_t& models,
                                              uint8_t unbounded_views,
                                              uint64_t keys[ShadowMapRenderTargets::Count]) -> uint8_t
{
    const auto all_views = uint8_t((1u << get_view_count()) - 1u);
    uint8_t views = find_changed_views(0, keys);
    if(!is_map_caching_enabled())
    {
        held_casters_.clear();
        return views;
    }
    views = held_casters_.is_known() ? views : all_views;
    note_held_casters(models, uint8_t(all_views & ~views));

    std::array<raster_placement, ShadowMapRenderTargets::Count> placements;
    for(uint8_t ii = 0; ii < get_view_count(); ++ii)
    {
        placements[ii] = raster_placement::make(shadow_map_mtx_[ii], origin_, values_.texel_size);
    }
    std::array<raster_tiles, ShadowMapRenderTargets::Count> stale;
    for(const auto& touched : held_casters_.get_touched())
    {
        for(uint32_t left = touched.view_mask; left != 0u; left &= left - 1u)
        {
            const auto view = uint8_t(bx::countTrailingZeros(left));
            stale[view].add(placements[view].get_rect(touched.bounds));
        }
    }
    // The maps whose color holds the depth share the one they are sorted by, and are blurred whole.
    const bool can_draw_parts = holds_clip_depth();
    // Of a caster whose shadow may lie anywhere no tiles are known, neither of those the maps hold nor of those they get.
    const auto placeless_views = uint8_t(std::exchange(held_unbounded_views_, unbounded_views) | unbounded_views);
    for(uint8_t ii = 0; ii < get_view_count(); ++ii)
    {
        if(stale[ii].is_empty())
        {
            continue;
        }
        views |= uint8_t(1u << ii);
        const bool is_bounded = (placeless_views & (1u << ii)) == 0u;
        if(can_draw_parts && is_bounded && !stale[ii].is_full())
        {
            narrow_to_part(ii, placements[ii], stale[ii]);
        }
    }
    return views;
}

void shadowmap_generator::note_held_casters(const shadow_map_models_t& models, uint8_t kept_views)
{
    held_casters_.begin(kept_views);
    for(size_t caster_index = 0; caster_index < models.size(); ++caster_index)
    {
        const auto& facts = caster_facts_[caster_index];
        if(facts.view_mask == 0u)
        {
            continue;
        }
        const auto& element = models[caster_index];
        const held_caster caster{facts.content_hash, element.world_bounds, facts.view_mask, facts.lod_index};
        if(element.is_model())
        {
            held_casters_.note(element.slot, caster);
            continue;
        }
        held_casters_.note_source(caster);
    }
    held_casters_.finish();
}

void shadowmap_generator::narrow_to_part(uint8_t view, const raster_placement& placement, const raster_tiles& tiles)
{
    const auto quads = make_tile_quads(tiles, SHADOW_CLEAR_DEPTH);
    if(!quads)
    {
        return;
    }
    part_quads_[view] = *quads;
    parts_[view] = {placement, tiles};
    // A texel more on each side: what ends on the edge of the part draws there.
    const auto extent = tiles.get_extent();
    constexpr auto side = float(raster_tiles::side);
    const math::vec2 first = math::vec2(float(extent.first_column), float(extent.first_row)) / side - placement.margin;
    const math::vec2 end = math::vec2(float(extent.end_column), float(extent.end_row)) / side + placement.margin;
    // The map's v runs down the clip space's y.
    float crop[16];
    bx::mtxOrtho(crop,
                 2.0f * first.x - 1.0f,
                 2.0f * end.x - 1.0f,
                 1.0f - 2.0f * end.y,
                 1.0f - 2.0f * first.y,
                 0.0f,
                 1.0f,
                 0.0f,
                 false);
    float part_proj[16];
    bx::mtxMul(part_proj, light_proj_[view], crop);
    light_frustums_[view].update(get_absolute_view(view), math::make_mat4(part_proj));
}

auto shadowmap_generator::get_part_views() const -> uint8_t
{
    uint8_t views = 0;
    for(uint8_t ii = 0; ii < get_view_count(); ++ii)
    {
        views |= parts_[ii] ? uint8_t(1u << ii) : uint8_t(0);
    }
    return views;
}

auto shadowmap_generator::can_reuse_all_views(uint64_t casters_key) const -> bool
{
    if(!is_map_caching_enabled() || !casters_key_valid_ || casters_key_ != casters_key)
    {
        return false;
    }
    const uint8_t view_count = get_view_count();
    return std::all_of(view_key_valid_, view_key_valid_ + view_count, [](bool is_valid) { return is_valid; });
}

void shadowmap_generator::note_asked_clusters(uint8_t whole_views)
{
    for(auto asked = asked_clusters_.begin(); asked != asked_clusters_.end();)
    {
        asked->second.view_mask &= uint8_t(~whole_views);
        asked = asked->second.view_mask == 0u ? asked_clusters_.erase(asked) : std::next(asked);
    }
    for(const auto& [shape, view_mask] : resources_->get_casters().asked)
    {
        const auto [asked, is_new] = asked_clusters_.try_emplace(shape);
        if(is_new)
        {
            asked->second.is_waiting = !get_cluster_draws()->is_ready(shape);
        }
        asked->second.view_mask |= view_mask;
    }
}

void shadowmap_generator::update_asked_clusters()
{
    auto* cluster_draws = get_cluster_draws();
    if(cluster_draws == nullptr)
    {
        return;
    }
    for(auto& [shape, asked] : asked_clusters_)
    {
        cluster_draws->keep(shape);
        if(asked.is_waiting && cluster_draws->is_ready(shape))
        {
            asked.is_waiting = false;
            ++arrived_clusters_;
            held_casters_.note_arrival(shape);
        }
    }
}

auto shadowmap_generator::compute_view_settings_key(uint8_t view) const -> uint64_t
{
    uint64_t key = mix_key(get_cached_maps_epoch(), current_shadow_map_size_);
    // What the clusters of a caster draw follows from the matrices below, but not whether it is drawn from them. Of a cascade
    // held_casters_ tells that by the caster.
    key = mix_key(key, get_cluster_draws() != nullptr ? 1u : 0u);
    if(!has_cascades())
    {
        key = mix_key(key, arrived_clusters_);
    }
    key = mix_key(key,
                  uint64_t(settings_.type) | uint64_t(settings_.depth) << 8u | uint64_t(settings_.impl) << 16u |
                      uint64_t(settings_.is_stencil_packed) << 24u);
    // VSM and ESM blur the map once it rendered: the blur is part of what the map holds.
    if(settings_.is_blurred)
    {
        key = mix_floats(mix_key(key, 1), values_.filter_offset, 2);
    }
    // The matrices the view renders with.
    const view_transform transform = get_view_transform(view);
    key = mix_floats(key, transform.view, 16);
    key = mix_floats(key, transform.projection, 16);
    // The matrices take offsets from origin_: a light that moves keeps its view and changes its origin.
    const float origin[3] = {origin_.x, origin_.y, origin_.z};
    key = mix_floats(key, origin, 3);
    // What turns submeshes and plants down that the view alone would draw: a cascade's own caster test, or the light's sphere,
    // whose center follows from the origin and the matrices.
    if(has_cascades())
    {
        key = mix_key(key, held_cascades_.get(view).serial);
    }
    else
    {
        key = mix_floats(key, &light_bounds_.radius, 1);
    }
    if(uses_atlas_)
    {
        key = mix_key(key, atlas_placement_);
    }
    return key;
}

auto shadowmap_generator::can_use_static_copy(const shadow_collection& collection) const -> bool
{
    return is_map_caching_enabled() && uses_atlas_ && collection.has_movers &&
           collection.static_caster_count >= STATIC_COPY_MIN_CASTERS;
}

void shadowmap_generator::refresh_static_copy(const shadow_map_models_t& models,
                                              model_render_records& records,
                                              const camera& cam,
                                              shadow_collection& collection,
                                              ::unravel::rendering::pipeline_stats* stats)
{
    auto& atlas = shadow_atlas::get();
    const bgfx::FrameBufferHandle target = atlas.get_static_frame_buffer();
    const uint64_t generation = atlas.get_static_generation();
    if(static_copy_valid_ && static_copy_key_ == collection.static_key && static_copy_generation_ == generation)
    {
        return;
    }

    const gfx::render_pass::scope scope("Shadowmap Static Copy");
    const uint8_t all_views = uint8_t((1u << get_view_count()) - 1u);
    const map_views views = take_map_views(all_views, false);
    begin_local_light_map(views, target, get_map_clear_flags());

    collect_shadow_casters(models, records, cam, caster_filter::static_only, all_views, collection);
    note_asked_clusters(all_views);
    submit_shadow_casters(all_views, views, collection, stats);

    static_copy_key_ = collection.static_key;
    static_copy_generation_ = generation;
    static_copy_valid_ = true;
}

void shadowmap_generator::set_local_light_views(const map_views& views, bgfx::FrameBufferHandle target) const
{
    const uint16_t map_x = uses_atlas_ ? atlas_tile_->x : uint16_t(0);
    const uint16_t map_y = uses_atlas_ ? atlas_tile_->y : uint16_t(0);
    if(views.ahead)
    {
        set_quad_view(*views.ahead, map_x, map_y, current_shadow_map_size_, target);
    }
    const auto& maps = views.maps;
    for(uint8_t ii = 0; ii < get_view_count(); ++ii)
    {
        // The light's views take offsets from the light (origin_, gfx::set_view_origin).
        gfx::set_view_origin(maps[ii], math::value_ptr(origin_));
        bgfx::setViewFrameBuffer(maps[ii], target);
        const view_rect rect = get_view_rect(ii);
        bgfx::setViewRect(maps[ii], uint16_t(map_x + rect.x), uint16_t(map_y + rect.y), rect.width, rect.height);
        const view_transform transform = get_view_transform(ii);
        bgfx::setViewTransform(maps[ii], transform.view, transform.projection);
    }
}

void shadowmap_generator::submit_stencil_mask(bgfx::ViewId view) const
{
    if(6 != bgfx::getAvailTransientVertexBuffer(6, PosVertex::get_layout()))
    {
        return;
    }
    bgfx::TransientVertexBuffer vb;
    bgfx::allocTransientVertexBuffer(&vb, 6, PosVertex::get_layout());
    PosVertex* vertex = (PosVertex*)vb.data;

    const float min = 0.0f;
    const float max = 1.0f;
    const float center = 0.5f;
    const float zz = 0.0f;

    vertex[0].m_x = min;
    vertex[0].m_y = min;
    vertex[0].m_z = zz;

    vertex[1].m_x = max;
    vertex[1].m_y = min;
    vertex[1].m_z = zz;

    vertex[2].m_x = center;
    vertex[2].m_y = center;
    vertex[2].m_z = zz;

    vertex[3].m_x = center;
    vertex[3].m_y = center;
    vertex[3].m_z = zz;

    vertex[4].m_x = max;
    vertex[4].m_y = max;
    vertex[4].m_z = zz;

    vertex[5].m_x = min;
    vertex[5].m_y = max;
    vertex[5].m_z = zz;

    bgfx::setState(0);
    bgfx::setStencil(BGFX_STENCIL_TEST_ALWAYS | BGFX_STENCIL_FUNC_REF(1) | BGFX_STENCIL_FUNC_RMASK(0xff) |
                     BGFX_STENCIL_OP_FAIL_S_REPLACE | BGFX_STENCIL_OP_FAIL_Z_REPLACE |
                     BGFX_STENCIL_OP_PASS_Z_REPLACE);
    bgfx::setVertexBuffer(0, &vb);

    auto& program = *resources_->get_programs().stencil_mask;
    program.begin();
    bgfx::submit(view, program.native_handle());
    program.end();
}

void shadowmap_generator::submit_static_copy_restore(bgfx::ViewId view) const
{
    bgfx::setTexture(0,
                     resources_->get_uniforms().s_static_depth->native_handle(),
                     shadow_atlas::get().get_static_depth_texture(),
                     BGFX_SAMPLER_POINT | BGFX_SAMPLER_UVW_CLAMP);
    bgfx::setState(BGFX_STATE_WRITE_Z | BGFX_STATE_DEPTH_TEST_ALWAYS);
    set_screen_triangle();
    auto& program = *resources_->get_programs().restore;
    program.begin();
    bgfx::submit(view, program.native_handle());
    program.end();
}

auto shadowmap_generator::get_map_clear_flags() const -> uint16_t
{
    return uint16_t(BGFX_CLEAR_DEPTH | (has_color_maps() ? BGFX_CLEAR_COLOR : BGFX_CLEAR_NONE) |
                    (uses_stencil_mask() ? BGFX_CLEAR_STENCIL : BGFX_CLEAR_NONE));
}

auto shadowmap_generator::get_caster_state(uint8_t view) const -> caster_render_state
{
    caster_render_state result;
    result.state = SHADOW_CASTER_STATE | (has_color_maps() ? BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A : 0u);
    if(uses_stencil_mask())
    {
        const uint32_t reference = get_projection(view) == ProjType::Horizontal ? 1u : 0u;
        result.stencil = SHADOW_FACE_STENCIL | BGFX_STENCIL_FUNC_REF(reference);
    }
    return result;
}

void shadowmap_generator::submit_shadow_casters(uint8_t view_mask,
                                                const map_views& views,
                                                const shadow_collection& collection,
                                                ::unravel::rendering::pipeline_stats* stats)
{
    if(stats != nullptr)
    {
        stats->drawn_shadow_casters += count_drawn_casters(collection, view_mask);
    }
    for(uint8_t ii = 0; ii < get_view_count(); ++ii)
    {
        // What a part leaves as it was still hides casters.
        if((view_mask & (1u << ii)) != 0u && !parts_[ii])
        {
            drawn_cascades_[ii].reset();
        }
    }
    auto& casters = resources_->get_casters();
    for(const auto& caster : casters.individuals)
    {
        const uint8_t caster_views = caster.view_mask & view_mask;
        if(caster_views != 0u)
        {
            submit_individual_caster(caster, caster_views, views, stats);
        }
    }
    missed_geometry_views_ = 0;
    for(const auto& caster : casters.geometry)
    {
        const auto drawn_faces = uint8_t(caster.view_mask & view_mask);
        for(uint8_t ii = 0; ii < get_view_count(); ++ii)
        {
            const bool is_drawn_here = (drawn_faces & (1u << ii)) != 0u;
            if(is_drawn_here &&
               !submit_geometry_caster(caster,
                                       drawn_faces,
                                       views.maps[ii],
                                       ii,
                                       get_caster_state(ii),
                                       stats))
            {
                missed_geometry_views_ |= uint8_t(1u << ii);
            }
        }
    }

    // Submit batched geometry for each cascade
    if(!collection.has_static_batches && !collection.has_skinned_batches && !collection.has_runs)
    {
        return;
    }
    const uint8_t view_count = get_view_count();
    for(uint8_t ii = 0; ii < view_count; ++ii)
    {
        if((view_mask & (1u << ii)) == 0u)
        {
            continue;
        }
        const bgfx::ViewId view_id = views.maps[ii];
        const caster_render_state render_state = get_caster_state(ii);
        if(collection.has_static_batches)
        {
            submit_batched_shadow_geometry_cascade(casters.batches[ii], view_id, render_state, false, stats);
        }
        if(get_cluster_draws() != nullptr && casters.cluster_batches[ii].has_batches())
        {
            submit_clustered_casters(ii, views, render_state, stats);
        }
        if(collection.has_skinned_batches)
        {
            submit_batched_shadow_geometry_cascade(casters.skinned_batches[ii], view_id, render_state, true, stats);
        }
        if(collection.has_runs)
        {
            submit_shadow_runs(casters.runs[ii], view_id, render_state, stats);
        }
    }
}

auto shadowmap_generator::submit_geometry_caster(const geometry_caster& caster,
                                                 uint8_t drawn_faces,
                                                 bgfx::ViewId view_id,
                                                 uint8_t face,
                                                 const caster_render_state& render_state,
                                                 ::unravel::rendering::pipeline_stats* stats) -> bool
{
    if(caster.source->draws_own_shadow())
    {
        const caster_views faces = make_caster_views();
        shadow_own_draw draw;
        draw.view = view_id;
        draw.state = apply_shadow_cull(render_state.state, cull_type::none);
        draw.stencil = render_state.stencil;
        draw.linear = has_linear_depth();
        draw.vsm = get_packing() == pack_depth::vsm;
        draw.face = face;
        draw.face_count = get_view_count();
        draw.faces = faces.data();
        draw.light = this;
        draw.drawn_faces = drawn_faces;
        draw.begin_program = [this](const material& mat, const std::string& vertex_variant)
        {
            return begin_own_caster_program(mat, vertex_variant);
        };
        const bool is_drawn = caster.source->submit_own_shadow(draw);
        if(is_drawn && stats != nullptr)
        {
            stats->drawn_submeshes_for_shadows++;
        }
        return is_drawn;
    }
    const material& mat = caster.source->get_shadow_material();
    const auto* graph = mat.safe_cast<graph_material>();
    const bool draws_own = graph != nullptr && graph->draws_own_shadow();
    gpu_program* prog = begin_graph_shadow_program(&mat, gfx::shader::DEFAULT_VARIANT);
    if(prog == nullptr)
    {
        // A material that clips or moves its shadow casts with its own program: the plain one would cast the whole
        // sheet. While its shaders and textures load, the caster waits for them. A material that is loaded and holds
        // no such program casts with the plain one, as a model's does.
        const bool is_on_its_way = draws_own && !graph->is_ready_to_draw();
        if(is_on_its_way)
        {
            return false;
        }
        prog = &pick_program(resources_->get_programs().casters);
        prog->begin();
    }
    const bool is_bound = caster.source->bind_shadow_geometry();
    if(is_bound)
    {
        if(stats != nullptr)
        {
            stats->drawn_submeshes_for_shadows++;
        }
        // A strip is a sheet: it casts from both of its sides, whichever one its material draws.
        set_caster_state(cull_type::none, render_state);
        bgfx::submit(view_id, prog->native_handle(), 0, BGFX_DISCARD_ALL);
    }
    else
    {
        // What the program set for the draw that is not made.
        bgfx::discard();
    }
    prog->end();
    return is_bound;
}

void shadowmap_generator::submit_individual_caster(const individual_caster& caster,
                                                   uint8_t view_mask,
                                                   const map_views& views,
                                                   ::unravel::rendering::pipeline_stats* stats)
{
    const auto& entity = caster.element->entity;
    const auto& transform_comp = entity.get<transform_component>();
    const auto& model_comp = entity.get<model_component>();
    const auto& world_transform = transform_comp.get_transform_global();
    const auto& submesh_transforms = model_comp.get_submesh_transforms();
    const auto& model = model_comp.get_drawn_model();
    const auto extras = model_comp.get_submit_extras(true);

    // The individual path (skinned casters) keeps the MODEL-level reach test only: a
    // skinned model is one character's worth of submeshes around one skeleton, so its
    // bounds are already the granularity the sweep can work at.
    for(uint8_t ii = 0; ii < get_view_count(); ++ii)
    {
        if((view_mask & (1u << ii)) == 0u)
        {
            continue;
        }

        const bgfx::ViewId view_id = views.maps[ii];
        const caster_render_state render_state = get_caster_state(ii);

        // One draw per submesh: the models the batches do not take (skinned without skinned batching, or with
        // batching off).
        model::submit_callbacks callbacks;
        callbacks.setup_params_per_submesh =
            [&](const model::submit_callbacks::params& submit_params, const material& mat)
        {
            const auto traits = get_shadow_batch_traits(&mat, submit_params.mirrored);
            if(!traits.casts_shadow)
            {
                return;
            }

            if(stats != nullptr)
            {
                if(submit_params.skinned)
                {
                    stats->drawn_skinned_submeshes_for_shadows++;
                }
                else
                {
                    stats->drawn_submeshes_for_shadows++;
                }
            }

            const auto& programs = resources_->get_programs();
            gpu_program& prog = begin_caster_program(&mat,
                                                     submit_params.skinned ? "skinned" : gfx::shader::DEFAULT_VARIANT,
                                                     pick_program(submit_params.skinned ? programs.casters_skinned : programs.casters));
            set_caster_state(traits.cull, render_state);
            bgfx::submit(view_id,
                         prog.native_handle(),
                         0,
                         submit_params.preserve_state ? BGFX_DISCARD_NONE : BGFX_DISCARD_ALL);
            prog.end();
        };

        // With skinned batching on, only the model's other submeshes are left: no palettes = no skinned submeshes.
        model.submit(world_transform,
                     submesh_transforms,
                     caster.ways.get_lone_skinning(model_comp),
                     caster.lod_index,
                     callbacks,
                     &light_frustums_[ii],
                     nullptr,
                     extras);
    }
}

void shadowmap_generator::submit_batched_shadow_geometry_cascade(shadow_batch_collector& collector,
                                                                bgfx::ViewId view_id,
                                                                const caster_render_state& render_state,
                                                                bool skinned,
                                                                ::unravel::rendering::pipeline_stats* stats)
{
    // Prepare batches for rendering
    submit_context context;
    context.view_id = view_id;
    context.enable_distance_sorting = false; // Shadow maps don't need distance sorting
    context.max_instances_per_batch = MAX_INSTANCES_PER_BATCH;
    context.enable_profiling = false;

    collector.prepare_batches(context);
    const auto& prepared_batches = collector.get_prepared_batches();

    if (prepared_batches.empty())
    {
        return;
    }

    const auto& programs = resources_->get_programs();
    gpu_program& instanced_prog = pick_program(skinned ? programs.casters_skinned_instanced : programs.casters_instanced);
    const char* const graph_variant = skinned ? "skinned_instanced" : "instanced";
    const auto instance_data_size = static_cast<uint16_t>(skinned ? skinned_instance_vertex_data::packed_size()
                                                                  : instance_vertex_data::packed_size());
    auto* skinning_palettes = skinned ? &engine::context().get_cached<renderer>().get_skinning_palettes() : nullptr;

    // Submit each batch (a graph material that draws its own shadow draws it with its own program)
    for (const auto* batch : prepared_batches)
    {
        if (!batch->is_valid() || batch->instances.empty())
        {
            continue;
        }

        const auto instance_count = static_cast<uint32_t>(batch->instances.size());

        const auto& mesh_ptr = batch->key.mesh_ptr;
        const auto lod_index = batch->key.lod_index;
        const auto submesh_index = batch->key.submesh_index;

        if (!mesh_ptr)
        {
            continue;
        }

        const auto submesh = mesh_ptr->get_submesh(submesh_index, lod_index);
        if(!submesh)
        {
            continue;
        }

        gpu_program& prog = begin_caster_program(batch->key.masked_graph.get(), graph_variant, instanced_prog);

        // bgfx lowers num to what the frame's transient buffer still holds; draw only those.
        bgfx::InstanceDataBuffer instance_buffer;
        bgfx::allocInstanceDataBuffer(&instance_buffer, instance_count, instance_data_size);
        if (!instance_buffer.data || instance_buffer.num == 0)
        {
            prog.end();
            continue;
        }

        if(stats != nullptr)
        {
            (skinned ? stats->drawn_skinned_submeshes_for_shadows : stats->drawn_submeshes_for_shadows) +=
                instance_buffer.num;
        }

        if(skinned)
        {
            auto* buffer_data = reinterpret_cast<skinned_instance_vertex_data*>(instance_buffer.data);
            for(uint32_t i = 0; i < instance_buffer.num; ++i)
            {
                buffer_data[i] = skinned_instance_vertex_data(batch->instances[i]);
            }
            skinning_palettes->bind();
        }
        else
        {
            auto* buffer_data = reinterpret_cast<instance_vertex_data*>(instance_buffer.data);
            for(uint32_t i = 0; i < instance_buffer.num; ++i)
            {
                buffer_data[i] = instance_vertex_data(batch->instances[i]);
            }
        }

        bgfx::setInstanceDataBuffer(&instance_buffer);
        mesh_ptr->bind_render_buffers_for_submesh(submesh, lod_index);
        submit_shadow_instances(prog, batch->key.cull, view_id, render_state);
        prog.end();
    }

    // Update statistics
    if(stats != nullptr)
    {
        const auto& batch_stats = collector.get_stats();
        stats->add_batch_stats(batch_stats);
    }

    collector.clear();
}

void shadowmap_generator::submit_clustered_casters(uint8_t view,
                                                   const map_views& views,
                                                   const caster_render_state& render_state,
                                                   ::unravel::rendering::pipeline_stats* stats)
{
    const bgfx::ViewId view_id = views.maps[view];
    const auto* occlusion = views.occlusion[view] ? &*views.occlusion[view] : nullptr;
    const auto& part = parts_[view];
    const cluster_view seen = make_cluster_view(view);
    if(!drawn_cascades_[view])
    {
        drawn_cascades_[view] = {{seen.raster.view_proj, seen.origin}};
    }
    drawn_cascade& drawn = *drawn_cascades_[view];
    auto fill = shadow_map_fill::never;
    if(part)
    {
        fill = drawn.is_filled ? shadow_map_fill::always : shadow_map_fill::never;
    }
    else if(holds_clip_depth())
    {
        fill = shadow_map_fill::where_it_pays;
    }
    auto& collector = resources_->get_casters().cluster_batches[view];
    collector.prepare_batches({});
    shadow_cluster_draws& draws = *get_cluster_draws();
    const cluster_draw_buffers* buffers = draws.dispatch(view_id, seen, collector, occlusion, fill);
    if(!part)
    {
        drawn.listed_clusters = draws.get_listed_clusters();
        drawn.is_filled = buffers != nullptr && buffers->fill != cluster_fill::nothing;
    }
    if(buffers != nullptr)
    {
        const bgfx::ViewId revealed_view = occlusion != nullptr ? occlusion->revealed : UINT16_MAX;
        draws.submit_filled(view_id,
                            revealed_view,
                            render_state.state,
                            render_state.stencil,
                            *buffers,
                            part ? &part_quads_[view] : nullptr);
        gpu_program& plain = pick_program(resources_->get_programs().casters_clustered);
        for(const auto* batch : collector.get_prepared_batches())
        {
            if(batch->instances.empty())
            {
                continue;
            }
            gpu_program& prog = begin_caster_program(batch->key.masked_graph.get(), "clustered", plain);
            set_caster_state(batch->key.cull, render_state);
            draws.submit(view_id, revealed_view, prog.native_handle(), *batch->key.mesh_ptr, *buffers, batch->draw);
            prog.end();
            if(stats != nullptr)
            {
                stats->drawn_submeshes_for_shadows += uint32_t(batch->instances.size());
            }
        }
        if(stats != nullptr)
        {
            stats->add_batch_stats(collector.get_stats());
        }
    }
    collector.clear();
}

auto shadowmap_generator::make_cluster_view(uint8_t view) const -> cluster_view
{
    // Of a perspective map, a texel's size is that at a distance of one.
    const float texel = has_cascades() ? values_.csm_texel_world[view] : values_.persp_texel_params[0];
    const math::vec4 viewpoint =
        has_cascades() ? math::vec4(-held_cascades_.get(view).light.direction, 0.0f) : math::vec4(0.0f, 0.0f, 0.0f, 1.0f);
    const view_rect rect = get_view_rect(view);
    const view_transform transform = get_view_transform(view);
    const math::mat4 view_proj = math::make_mat4(transform.projection) * math::make_mat4(transform.view);
    const bool is_far = has_cascades() && settings_.cascade_count >= SHADOW_CLUSTER_FAR_CASCADES && view + 1 == settings_.cascade_count;
    const float allowed_texels = is_far ? SHADOW_CLUSTER_ALLOWED_FAR_TEXELS : SHADOW_CLUSTER_ALLOWED_TEXELS;
    cluster_raster raster = cluster_raster::make(view_proj, math::vec2(float(rect.width), float(rect.height)));
    raster.part = parts_[view];
    return cluster_view::make(light_frustums_[view],
                              origin_,
                              viewpoint,
                              1.0f / (texel * allowed_texels),
                              has_cascades() ? 0.0f : settings_.near_plane,
                              raster);
}

void shadowmap_generator::submit_shadow_runs(instanced_run_list& runs,
                                             bgfx::ViewId view_id,
                                             const caster_render_state& render_state,
                                             ::unravel::rendering::pipeline_stats* stats)
{
    if(runs.empty())
    {
        return;
    }
    runs.merge();
    const auto& programs = resources_->get_programs();
    gpu_program* const static_prog = &pick_program(programs.casters_instanced);
    gpu_program* const baked_prog =
        is_baked_animation_enabled() ? &pick_program(programs.casters_baked_instanced) : nullptr;
    auto& baked_animations = engine::context().get_cached<rendering_system>().get_baked_animations();
    for(const auto& run : runs.get_runs())
    {
        const auto& part = *run.part;
        gpu_program* const instanced_prog = part.is_baked ? baked_prog : static_prog;
        const auto submesh = part.mesh_ptr->get_submesh(part.submesh, 0);
        // Runs past the end of the frame's instance memory draw nothing.
        if(instanced_prog == nullptr || !submesh || run.first >= run.buffer->num)
        {
            continue;
        }
        gpu_program& prog = begin_caster_program(part.shadow_key.masked_graph.get(),
                                                 part.is_baked ? "skinned_baked_instanced" : "instanced",
                                                 *instanced_prog);
        const uint32_t instance_count = std::min(run.count, run.buffer->num - run.first);
        bgfx::setInstanceDataBuffer(run.buffer, run.first, instance_count);
        part.mesh_ptr->bind_render_buffers_for_submesh(submesh, 0);
        if(part.is_baked)
        {
            baked_animations.bind(part.palette_offset, part.is_rigid);
        }
        if(stats != nullptr)
        {
            (part.is_baked ? stats->drawn_skinned_submeshes_for_shadows : stats->drawn_submeshes_for_shadows) +=
                instance_count;
        }
        submit_shadow_instances(prog, get_drawn_cull(part.shadow_key.cull, run.is_mirrored), view_id, render_state);
        prog.end();
    }
    runs.clear();
}

void shadowmap_generator::submit_shadow_instances(gpu_program& prog,
                                                  cull_type cull,
                                                  bgfx::ViewId view_id,
                                                  const caster_render_state& render_state)
{
    set_caster_state(cull, render_state);
    bgfx::submit(view_id, prog.native_handle(), 0, BGFX_DISCARD_ALL);
}

auto shadowmap_generator::begin_own_caster_program(const material& mat, hpp::string_view vertex_variant)
    -> gpu_program*
{
    if(auto* program = begin_graph_shadow_program(&mat, vertex_variant))
    {
        return program;
    }
    // A material that clips or moves its shadow waits for its shaders: the plain program would cast the whole sheet.
    const auto* graph = mat.safe_cast<graph_material>();
    if(graph != nullptr && graph->draws_own_shadow() && !graph->is_ready_to_draw())
    {
        return nullptr;
    }
    auto& program = pick_program(resources_->get_programs().casters_foliage);
    program.set_wanted(true);
    return program.begin() ? &program : nullptr;
}

auto shadowmap_generator::get_graph_shadow_variant() const -> std::string
{
    const bool is_vsm = get_packing() == pack_depth::vsm;
    return std::string("shadow") + (is_vsm ? "_vsm" : "") + (has_linear_depth() ? "_linear" : "");
}

auto shadowmap_generator::begin_caster_program(const material* mat, hpp::string_view vertex_variant, gpu_program& plain) -> gpu_program&
{
    if(auto* program = begin_graph_shadow_program(mat, vertex_variant))
    {
        return *program;
    }
    plain.begin();
    return plain;
}

auto shadowmap_generator::begin_graph_shadow_program(const material* mat, hpp::string_view vertex_variant)
    -> gpu_program*
{
    const auto* graph = mat != nullptr ? mat->safe_cast<graph_material>() : nullptr;
    if(graph == nullptr || !graph->draws_own_shadow())
    {
        return nullptr;
    }
    auto& programs = resources_->get_programs().graph_materials;
    auto* program = programs.begin(*graph, std::string(vertex_variant), get_graph_shadow_variant());
    if(program != nullptr)
    {
        programs.submit_values(*graph);
        programs.submit_camera_position(graph_camera_position_);
    }
    return program;
}

}
} // namespace unravel
