#include "pipeline_internal.h"
#include <engine/rendering/ecs/systems/reflection_probe_system.h>
#include <hpp/small_vector.hpp>

namespace unravel
{
namespace
{
namespace ANONYMOUS
{
using namespace rendering::deferred_detail;

/// First sampler stage of the shadow maps' depth attachments in the light programs (s_shadowDepth0).
constexpr uint8_t light_shadow_compare_stage = 12;
/// First sampler stage of the shadow maps in the light programs (s_shadowMap0).
constexpr uint8_t light_shadow_map_stage = 7;
/// Sampler stage of the cloud shadow map in the directional light programs, after the 4 cascades.
constexpr uint8_t light_cloud_shadow_stage = 11;
/// The terrains' sun shadow map (fs_pbr_lighting.sh): the stage only the indirect programs' traced reflections take.
constexpr uint8_t light_terrain_sun_shadow_stage = 5;
/// The stages fs_pbr_lighting.sh declares the GPU pre-exposure at (PRE_EXPOSURE_STAGE): in the direct light programs
/// the indirect ones' s_tex6, in the indirect ones 13.
constexpr uint8_t light_pre_exposure_stage = 6;
constexpr uint8_t indirect_pre_exposure_stage = 13;

/// The color_lighting_pcf_tent_ slot of a PCF light (get_pcf_kernel), or no slot for the 5x5 tent.
auto get_pcf_tent_slot(const light& l) -> hpp::optional<size_t>
{
    switch(get_pcf_kernel(l))
    {
        case pcf_kernel::tent3:
            return pcf_tent3_slot;
        case pcf_kernel::tent7:
            return pcf_tent7_slot;
        case pcf_kernel::tent5:
        default:
            return hpp::nullopt;
    }
}

/// Whether a light runs the contact shadow ray march: the length submit_light uploads is above 0.
auto has_contact_shadow(const light& l) -> bool
{
    return l.contact_shadow.enabled && l.contact_shadow.ray_length > 0.0f;
}

template<typename Program>
auto is_program_loaded(const Program& program) -> bool
{
    return program.program && program.program->is_valid();
}

/// The leanest of a light's @p variants (deferred::light_program_variants) that draws its image: with the contact
/// shadow code for a light with contact shadows, with the subsurface code when the G-buffer holds subsurface colors,
/// and without both otherwise. The run's limits decide which variants exist (deferred::update_light_programs); one
/// that did not load falls back to another that did.
template<typename Variants>
auto pick_light_variant(const light& l, bool gbuffer_has_subsurface, const Variants& variants) -> const auto&
{
    if(has_contact_shadow(l) && is_program_loaded(variants.full))
    {
        return variants.full;
    }
    if(gbuffer_has_subsurface && is_program_loaded(variants.no_contact))
    {
        return variants.no_contact;
    }
    if(is_program_loaded(variants.no_contact_no_subsurface))
    {
        return variants.no_contact_no_subsurface;
    }
    return is_program_loaded(variants.no_contact) ? variants.no_contact : variants.full;
}

/// The leanest of the indirect pass's @p variants (deferred::indirect_lighting_no_screen_inputs_variants) that draws this
/// run's image: without the subsurface read when the G-buffer holds no subsurface color, and with less detail when the
/// limits leave it out. A variant that did not load falls back to the fuller one.
template<typename Variants>
auto pick_indirect_lighting_variant(bool gbuffer_has_subsurface, bool is_detailed, const Variants& variants) -> const auto&
{
    const auto& with_subsurface = !is_detailed && is_program_loaded(variants.low_detail) ? variants.low_detail : variants.base;
    const auto& without_subsurface = !is_detailed && is_program_loaded(variants.no_subsurface_low_detail)
                                         ? variants.no_subsurface_low_detail
                                         : variants.no_subsurface;
    return !gbuffer_has_subsurface && is_program_loaded(without_subsurface) ? without_subsurface : with_subsurface;
}

/// Period of the contact-shadow dither's temporal offset (frames); TAA integrates it.
constexpr int contact_shadow_dither_frames = 16;
/// Most particle lights one view draws (the brightest of every emitter's, emitter_render_desc::light_count).
constexpr size_t max_particle_lights_per_view = 64;
/// RBUFFER's clear, packed RGBA8 (bgfx converts it for float targets): black with alpha 1 - no
/// traced reflection yet, and the whole pixel left to the probe layer.
constexpr uint32_t reflection_traced_clear_rgba = 0x000000ff;

/// The rectangle of a target of @p size that a light with the reach @p reach covers in @p cam's view: all of it for a
/// directional light, none when the reach is out of the view.
auto find_light_rect(const camera& cam, const math::bsphere& reach, bool is_directional, const usize32_t& size)
    -> hpp::optional<irect32_t>
{
    if(!cam.get_frustum().test_sphere(reach))
    {
        return hpp::nullopt;
    }
    irect32_t rect(0, 0, irect32_t::value_type(size.width), irect32_t::value_type(size.height));
    if(!is_directional && math::compute_projected_sphere_rect(rect.left,
                                                              rect.right,
                                                              rect.top,
                                                              rect.bottom,
                                                              reach.position,
                                                              reach.radius,
                                                              cam.get_position(),
                                                              cam.get_view(),
                                                              cam.get_projection()) == 0)
    {
        return hpp::nullopt;
    }
    return rect;
}
} // namespace ANONYMOUS
} // namespace

namespace rendering
{

namespace
{
// Cubemap face captures strip post-processing and write the linear HDR lighting
// result directly to the cubemap face. Clearing fill_hdr_params also used to drop
// the G/L buffers to RGBA8 (LDR-clamped IBL); force_hdr_buffers keeps them float.
void strip_post_effects_for_reflection_probe_capture(pipeline::run_params& params)
{
    params.fill_assao_params = {};
    params.fill_auto_exposure_params = {};
    params.fill_bloom_params = {};
    params.fill_taa_params = {};
    params.apply_taa_params = {};
    params.fill_ssr_params = {};
    params.fill_ssil_params = {};
    params.fill_hdr_params = {};
    params.fill_fog_params = {};
    params.force_hdr_buffers = true;
}


void clear_reflection_probe_face(const gfx::frame_buffer::ptr& fbo)
{
    if(!fbo)
    {
        return;
    }

    gfx::render_pass pass("Reflection Probe/Clear Face");
    pass.bind(fbo.get());
    pass.set_view_proj(nullptr, nullptr);
    pass.clear(BGFX_CLEAR_COLOR, 0, 0.0f, 0);
}

/// The render passes a frame must have left for a probe face to start: more than a face takes besides its lights'
/// shadow maps, which take only what the frame can spare (shadowmap_generator::is_out_of_passes).
constexpr bgfx::ViewId PROBE_FACE_PASSES = 256;

/// Whether the frame has render passes left for one more probe face: a frame that runs out is flushed part-way.
auto has_room_for_probe_face() -> bool
{
    return gfx::render_pass::get_passes_left() > PROBE_FACE_PASSES;
}

} // namespace

auto deferred::get_light_program(const light& l) const -> const color_lighting&
{
    const auto type = uint8_t(l.type);
    const auto depth = uint8_t(l.shadow_params.depth);
    const auto impl = uint8_t(l.shadow_params.type);
    const hpp::optional<size_t> tent_slot =
        l.shadow_params.type == sm_impl::pcf ? ANONYMOUS::get_pcf_tent_slot(l) : hpp::optional<size_t>{};
    // The tent is chosen on the variant every allowed slot has, created or still loading, so a variant that is
    // missing never changes the filter.
    if(tent_slot && color_lighting_pcf_tent_[type][depth][*tent_slot].no_contact_no_subsurface.program)
    {
        return ANONYMOUS::pick_light_variant(l, gbuffer_has_subsurface_, color_lighting_pcf_tent_[type][depth][*tent_slot]);
    }
    return ANONYMOUS::pick_light_variant(l, gbuffer_has_subsurface_, color_lighting_[type][depth][impl]);
}

auto deferred::get_light_program_no_shadows(const light& l) const -> const color_lighting&
{
    return ANONYMOUS::pick_light_variant(l, gbuffer_has_subsurface_, color_lighting_no_shadow_[uint8_t(l.type)]);
}

void deferred::build_reflections(const run_context& run, probe_face_budget& budget)
{
    APP_SCOPE_PERF("Rendering/Reflection Generation Pass");

    hpp::small_vector<probe_bake_candidate, 16> candidates;
    run.scn.registry->view<transform_component, reflection_probe_component, active_component>().each(
        [&](auto e, auto&& transform_comp, auto&& probe_comp, auto&& active)
        {
            candidates.push_back({e, &probe_comp});
        });
    if(candidates.empty())
    {
        return;
    }

    probe_bake_steps steps;
    steps.sees = [&](const probe_bake_candidate& candidate)
    {
        const auto& world_transform = run.scn.registry->get<transform_component>(candidate.entity).get_transform_global();
        const auto& probe = candidate.probe->get_probe();
        if(probe.type == probe_type::sphere)
        {
            // The sphere it lights: its range times the largest scale, round whatever the scale.
            math::bbox lit;
            lit.from_sphere(world_transform.get_position(), probe.get_sphere_radius(world_transform.get_scale()));
            return run.culling.cam.get_frustum().test_aabb(lit);
        }
        return run.culling.cam.test_obb(candidate.probe->get_bounds(), world_transform);
    };
    steps.has_room_for_face = &has_room_for_probe_face;
    steps.begin_probe = [](const probe_bake_candidate& /*candidate*/)
    {
        gfx::render_pass::push_scope("Build Reflections");
    };
    steps.render_face = [&](const probe_bake_candidate& candidate, std::uint32_t face)
    {
        return render_reflection_probe_face(run.scn, candidate, face, run.dt, run.params.limits);
    };
    steps.end_probe = [&](const probe_bake_candidate& candidate, bool is_complete)
    {
        if(is_complete)
        {
            prefilter_reflection_probe(*candidate.probe);
            candidate.probe->mark_capture_ready();
        }
        gfx::render_pass::pop_scope();
    };
    reflection_probe_system::bake_due_probes(candidates, budget, gi_reflections_replace_probes(run.params), gfx::get_render_frame(), steps);
}

auto deferred::render_reflection_probe_face(scene& scn,
                                            const probe_bake_candidate& candidate,
                                            std::uint32_t face,
                                            delta_t dt,
                                            const feature_limits& limits) -> bool
{
    auto& probe_comp = *candidate.probe;
    const auto& probe = probe_comp.get_probe();
    const auto& world_transform = scn.registry->get<transform_component>(candidate.entity).get_transform_global();

    const math::vec3& capture_offset = probe_comp.hold_bake_offset(world_transform);
    auto face_camera =
        camera::get_face_camera(face, math::transform::translation(world_transform.get_position() + capture_offset));
    // A flat or zero-size probe still needs a far plane past the near one for a valid projection.
    face_camera.set_far_clip(math::max(probe.get_face_extents(face, world_transform, capture_offset),
                                       face_camera.get_near_clip() * 2.0f));
    auto& rview = probe_comp.get_render_view(face);
    // Held past the run, which gives its view's targets back: the copy into the capture cube reads it after.
    const gfx::frame_buffer::ptr face_target = probe_comp.acquire_face_target(face);

    face_camera.set_viewport_size(usize32_t(face_target->get_size()));

    bool not_environment = probe.method != reflect_method::environment;

    pipeline_flags pflags = 0;
    visibility_flags vflags = visibility_query::is_static;

    if(not_environment)
    {
        pflags |= pipeline_steps::geometry_pass;
    }

    if(probe_comp.get_capture_sky())
    {
        pflags |= pipeline_steps::atmospheric;
    }

    if(not_environment && probe_comp.get_capture_shadows())
    {
        pflags |= pipeline_steps::shadow_pass;
        vflags |= visibility_query::is_shadow_caster;
    }

    auto params = create_run_params(scn.create_handle(candidate.entity), &scn, &face_camera);
    params.run_type = pipeline_run_type::reflection_probe_capture;
    params.vflags = vflags;
    params.pflags = pflags;
    // The camera's limits: its shadow maps are shared with the captures, so both render
    // every light the same way.
    apply_feature_limits(params, limits);
    strip_post_effects_for_reflection_probe_capture(params);

    clear_reflection_probe_face(face_target);

    skipped_shadow_lights_ = 0;
    const culling_view culling{face_camera, layer_mask{layer_reserved::everything_layer}, rview};
    run_pipeline_impl(face_target, scn, face_camera, rview, dt, params, culling);

    // The capture cube first: in Debug its borrow records clears, which must come before the copy's pass.
    const auto& capture_cube = probe_comp.acquire_capture_cube();
    prefilter_pass_.copy_face(face_target->get_texture(), std::uint8_t(face), capture_cube);
    return skipped_shadow_lights_ == 0u;
}

void deferred::prefilter_reflection_probe(reflection_probe_component& probe_comp)
{
    prefilter_pass::run_params prefilter_params;
    prefilter_params.apply_prefilter = probe_comp.get_apply_prefilter();
    prefilter_params.capture_cube = probe_comp.acquire_capture_cube();
    prefilter_params.faces_have_mips = reflection_probe_component::faces_have_mips();
    prefilter_params.output_cube_prefiltered = probe_comp.get_cubemap_prefiltered();

    prefilter_pass_.run(prefilter_params);
    probe_comp.release_capture_cube();
}

void deferred::run_temporal_probe_pass(const camera& camera,
                                       gfx::render_view& rview,
                                       const gfx::frame_buffer::ptr& output)
{
    temporal_probe_pass::run_params probe_params;
    probe_params.color = output->get_texture(0);
    probe_params.velocity = rview.tex_find("VELOCITY");
    const auto& probe_gbuffer = rview.fbo_get("GBUFFER");
    probe_params.depth = probe_gbuffer ? probe_gbuffer->get_texture(4) : nullptr;
    probe_params.prev_depth = rview.tex_find("PREV_DEPTH");
    probe_params.cam = &camera;
    temporal_probe_pass_.run(probe_params);
}

void deferred::run_assao_pass(const camera& camera,
                              gfx::render_view& rview,
                              delta_t dt,
                              const run_params& rparams)
{
    if(!reflection_screen_stack_enabled(rparams) || !rparams.fill_assao_params)
    {
        return;
    }
    APP_SCOPE_PERF("Rendering/ASSAO Pass");

    const auto& gbuffer = rview.fbo_get("GBUFFER");

    auto normal = gbuffer->get_texture(1);
    auto depth = gbuffer->get_texture(4);

    assao_pass::run_params params;
    params.depth = depth.get();
    params.normal = normal.get();

    rparams.fill_assao_params(params);

    assao_pass_.run(camera, rview, params);
}

namespace
{
/// The directional light's luminous intensity in engine units (intensity x the luminance of
/// its linear colour): the one knob the sun-relative Perez sky follows (perez_luminance.h).
/// The strongest active, enabled directional light wins; 0 when the scene has none, which keeps
/// the fixed conversion.
auto find_sun_luminous_intensity(scene& scn) -> float
{
    float strongest = 0.0f;
    scn.registry->view<light_component, active_component>().each(
        [&](auto e, auto&& light_comp_ref, auto&& active)
        {
            const auto& light = light_comp_ref.get_light();
            if(light.type != light_type::directional || !light_comp_ref.is_enabled())
            {
                return;
            }
            strongest = math::max(strongest, light.intensity * math::color::get_luminance(light.get_linear_color()));
        });
    return strongest;
}

/// The value of the constant SH basis function, the factor between a flat ambient and its L0 coefficient.
constexpr float sh_l0_basis = 0.282095f;
/// The share of a sky's zenith irradiance its L0 band keeps: the sky fills one hemisphere of the sphere L0 averages.
constexpr float sky_l0_irradiance_share = 0.5f;

/**
 * The flat ambient of @p skylight without the irradiance compute pass: the level a white wall displays, as
 * cs_irradiance_sh.eshader's uniform mode reads it. A sky's level comes from its irradiance at the zenith and its
 * zenith color, a cubemap counts as white: reading its texels back has no path here.
 * @param light_direction The skylight's z axis: where its light travels.
 */
auto compute_flat_ambient(const skylight_component& skylight, const math::vec3& light_direction, float sun_intensity) -> math::vec3
{
    const auto tint_color = skylight.get_irradiance_tint().to_linear();
    const math::vec3 tint(tint_color.value.r, tint_color.value.g, tint_color.value.b);
    const float intensity = skylight.get_irradiance_intensity() * skylight.get_sky_brightness();
    if(!skylight.get_irradiance_use_sky() || skylight.get_mode() == skylight_component::sky_mode::skybox)
    {
        return tint * intensity;
    }
    irradiance_perez_params perez;
    compute_irradiance_perez_params(light_direction, skylight.get_turbidity(), sun_intensity, perez);
    const float parity = perez.sun_relative ? 1.0f : sky_ambient_cubemap_parity;
    const float irradiance = perez.horizontal_irradiance_unit * perez.exposition * compute_perez_sun_weight(-light_direction.y);
    const float level = irradiance * sky_l0_irradiance_share * parity * intensity / math::pi<float>();
    const float sky_luminance = math::color::get_luminance(perez.sky_luminance_rgb);
    const math::vec3 sky_color = perez.sky_luminance_rgb / math::max(sky_luminance, math::epsilon<float>());
    return sky_color * tint * level;
}

/// Writes @p ambient (compute_flat_ambient) as the L0 band of the view's environment SH, the other bands black. The
/// texel after them holds the GPU's share of the pre-exposure and stays as it is.
void write_flat_irradiance(const gfx::texture::ptr& irradiance_tex, const math::vec3& ambient)
{
    std::array<float, pre_exposure_state::gpu_texel * 4> texels{};
    const math::vec3 l0 = ambient / sh_l0_basis;
    texels[0] = l0.x;
    texels[1] = l0.y;
    texels[2] = l0.z;
    bgfx::updateTexture2D(irradiance_tex->native_handle(),
                          0,
                          0,
                          0,
                          0,
                          pre_exposure_state::gpu_texel,
                          1,
                          bgfx::copy(texels.data(), uint32_t(sizeof(texels))));
}
} // namespace

auto deferred::run_irradiance_pass(scene& scn, gfx::render_view& rview, const feature_limits& limits) -> deferred::irradiance_pass_result
{
    APP_SCOPE_PERF("Rendering/Irradiance Pass");

    irradiance_pass_result result;

    if(get_render_feature_support().is_available(render_feature::irradiance_sh) &&
       begin_program(irradiance_compute_program_.program))
    {
        const auto& irradiance_tex = create_or_get_irradiance_texture(rview);

        struct skylight_params
        {
            float intensity = 0.0f;
            float sun_weight = 1.0f;
            float exposition = perez_luminance_to_engine;
            float sky_brightness = 1.0f;
            math::vec3 color = {1.0f, 1.0f, 1.0f};
            math::vec3 tint = {1.0f, 1.0f, 1.0f};
            math::vec3 light_dir;
            irradiance_perez_params perez;
            bool use_perez = false;
            bool is_skybox = false;
            bool use_sky = true;
            bool directional = true;
            asset_handle<gfx::texture> cubemap;
        };
        skylight_params dominant;
        const float sun_intensity = get_skylight_params(scn, limits).sun_intensity;
        const auto sky = find_skylight_in_effect(*scn.registry);

        scn.registry->view<transform_component, skylight_component, active_component>().each(
            [&](auto e, auto&& transform_comp_ref, auto&& skylight_comp_ref, auto&& active)
            {
                if(e != sky.entity())
                    return;
                const auto& skylight = skylight_comp_ref;
                float irradiance_intensity = skylight.get_irradiance_intensity();
                if(irradiance_intensity <= 0.0f)
                    return;

                math::vec3 light_dir = light_component::get_light_frame(transform_comp_ref.get_transform_global()).z_unit_axis();
                math::vec3 irradiance_color = {1.0f, 1.0f, 1.0f};
                bool use_perez = false;
                irradiance_perez_params candidate_perez;
                bool is_skybox = (skylight.get_mode() == skylight_component::sky_mode::skybox);
                // Two independent axes:
                //  - wants_sky: does the sky/environment color contribute, or is the ambient a flat tint?
                //  - directional: does the ambient vary with the surface normal (full SH), or is it flat (L0)?
                const bool wants_sky = skylight.get_irradiance_use_sky();
                const bool directional =
                    (skylight.get_irradiance_quality() == skylight_component::irradiance_quality::directional);
                float sun_weight = 1.0f;

                if(!is_skybox)
                {
                    // The shared day/night ramp (perez_luminance.h): 0 at the horizon, 1 from
                    // ~20 degrees up - the ramp the sun-relative exposition fades with too.
                    sun_weight = compute_perez_sun_weight(-light_dir.y);
                }
                float exposition = perez_luminance_to_engine;

                if(!wants_sky)
                {
                    // Sky ignored: flat artist ambient straight from the tint color. Kept independent
                    // of sun elevation (sun_weight=1) and at unit exposition so the tint reads literally.
                    sun_weight = 1.0f;
                    exposition = 1.0f;
                }
                else if(!is_skybox)
                {
                    // Sky contributes: one full Perez projection either way. `directional` only
                    // decides whether the SH bake keeps all bands (mode 1) or truncates to the
                    // L0 average (mode 5) -- the flat ambient is the SAME integral by
                    // construction. This replaced an empirical CPU-side collapse
                    // (mix(sky, sun, sun_weight * 0.25), a hand-calibrated match) with math.
                    // Computed into a candidate-local struct: writing into dominant.perez here
                    // let any later-iterated skylight stomp the true dominant's Perez params.
                    use_perez = true;
                    compute_irradiance_perez_params(light_dir, skylight.get_turbidity(), sun_intensity, candidate_perez);
                    irradiance_color = glm::mix(candidate_perez.sky_luminance_rgb, candidate_perez.sun_luminance_rgb, sun_weight);
                    // The shared Perez -> engine conversion (perez_luminance.h); the sky dome
                    // pass uses this same value, so ambient and dome cannot drift apart.
                    exposition = candidate_perez.exposition;
                }
                // skybox + wants_sky: irradiance_color stays white; the cubemap supplies the color in-shader.

                float sky_brightness = skylight.get_sky_brightness();
                exposition *= sky_brightness;

                // Tint is a picker (sRGB) color; the Perez luminances it scales are linear.
                const auto tint = skylight.get_irradiance_tint().to_linear();
                math::vec3 tint_vec = {tint.value.r, tint.value.g, tint.value.b};
                irradiance_color.x *= tint_vec.x;
                irradiance_color.y *= tint_vec.y;
                irradiance_color.z *= tint_vec.z;

                if(irradiance_intensity > dominant.intensity)
                {
                    dominant.intensity = irradiance_intensity;
                    dominant.color = irradiance_color;
                    dominant.tint = tint_vec;
                    dominant.light_dir = light_dir;
                    dominant.use_perez = use_perez;
                    dominant.perez = candidate_perez;
                    dominant.is_skybox = is_skybox;
                    dominant.use_sky = wants_sky;
                    dominant.directional = directional;
                    dominant.sun_weight = sun_weight;
                    dominant.exposition = exposition;
                    dominant.sky_brightness = sky_brightness;
                    dominant.cubemap = (is_skybox && wants_sky) ? skylight.get_cubemap() : asset_handle<gfx::texture>{};
                }
            });

        gfx::render_pass irr_pass("Irradiance/Compute Pass");
        bgfx::setImage(0, irradiance_tex->native_handle(), 0, bgfx::Access::Write);

        sky_radiance_ = {};
        sky_radiance_.sun_weight = dominant.sun_weight;
        sky_radiance_.exposition = dominant.exposition;
        sky_radiance_.tint_intensity = math::vec4(dominant.use_perez ? dominant.tint : dominant.color, dominant.intensity);
        auto cubemap_tex = dominant.cubemap.get();
        const bool use_cubemap = dominant.is_skybox && dominant.use_sky && cubemap_tex && cubemap_tex->info.cubeMap;

        // Perez sky modes use physical luminance (exposition-scaled); cubemaps are typically
        // pre-baked in display range. The parity constant (perez_luminance.h) keeps the two
        // source types comparable at the same user-facing intensity slider - on the FIXED
        // conversion only: the sun-relative exposition already lands the slider's 1.0 on the
        // calibrated sky (the atmosphere's sky-to-sun ratio x the sun), a parity factor would double it.
        // The flat tint-only ambient is already in display range, so it gets no boost -- and
        // that includes the skybox-without-cubemap fallback (use_sky set but the texture
        // missing or still loading), which also renders the flat mode: gating on use_sky
        // boosted that fallback 2x and made the ambient pop when the cubemap finished loading.
        if(use_cubemap)
            sky_radiance_.tint_intensity.w *= dominant.sky_brightness;
        else if(dominant.use_perez && !dominant.perez.sun_relative)
            sky_radiance_.tint_intensity.w *= sky_ambient_cubemap_parity;

        if(dominant.intensity > 0.0f && dominant.use_perez)
        {
            // The full directional SH, or flat (the SAME Perez integration truncated to L0),
            // mirroring the cubemap pair below.
            sky_radiance_.mode = dominant.directional ? sky_radiance::source::perez : sky_radiance::source::perez_flat;
            sky_radiance_.sun_direction = math::vec4(dominant.perez.sun_direction, 0.0f);
            sky_radiance_.sky_luminance_xyz = math::vec4(dominant.perez.sky_luminance_xyz, 0.0f);
            for(size_t i = 0; i < sky_radiance_.perez_coeff.size(); ++i)
            {
                const float* coeff = dominant.perez.perez_coeff[i];
                sky_radiance_.perez_coeff[i] = math::vec4(coeff[0], coeff[1], coeff[2], coeff[3]);
            }
        }
        else if(use_cubemap)
        {
            // The full directional SH, or flat (cubemap averaged into L0 only).
            sky_radiance_.mode = dominant.directional ? sky_radiance::source::cubemap : sky_radiance::source::cubemap_flat;
            sky_radiance_.environment = cubemap_tex;
        }
        else if(!dominant.use_sky && dominant.directional)
        {
            // No sky contribution but directional requested: hemisphere gradient from the tint
            // (full tint up -> darkened tint down). Flat tint-only stays uniform.
            sky_radiance_.mode = sky_radiance::source::tint_gradient;
        }

        // Cloud coverage coupling: the Perez sky is blended toward an overcast grey of its mean
        // luminance by the mean cloud transmittance (lowest mip of the cloud shadow map).
        if(dominant.use_perez && cloud_shadow_.valid && cloud_shadow_.map)
        {
            sky_radiance_.cloud_shadow = cloud_shadow_.map;
            sky_radiance_.perez_mean_luminance = compute_perez_mean_luminance(dominant.perez);
        }
        irradiance_compute_program_.sky.submit(sky_radiance_, 1, 2);

        gfx::dispatch(irr_pass.id, irradiance_compute_program_.program->native_handle(), 1, 1, 1);
        irradiance_compute_program_.program->end();

        result.irradiance_tex = irradiance_tex;
    }
    else
    {
        // Without the compute pass the SH holds a flat ambient written from the CPU, whatever quality the sky asks for.
        const auto& irradiance_tex = create_or_get_irradiance_texture(rview);
        result.irradiance_tex = irradiance_tex;
        math::vec3 ambient(0.0f);
        const float sun_intensity = get_skylight_params(scn, limits).sun_intensity;
        const auto sky = find_skylight_in_effect(*scn.registry);
        scn.registry->view<transform_component, skylight_component, active_component>().each(
            [&](auto e, auto&& transform_comp_ref, auto&& skylight_comp_ref, auto&& active)
            {
                if(e == sky.entity() && skylight_comp_ref.get_irradiance_intensity() > 0.0f)
                {
                    ambient = compute_flat_ambient(skylight_comp_ref,
                                                   light_component::get_light_frame(transform_comp_ref.get_transform_global())
                                                       .z_unit_axis(),
                                                   sun_intensity);
                }
            });
        write_flat_irradiance(irradiance_tex, ambient);
        sky_radiance_ = {};
        sky_radiance_.tint_intensity = math::vec4(ambient, 1.0f);
    }

    return result;
}

void deferred::run_direct_lighting_pass(const run_context& run)
{
    APP_SCOPE_PERF("Rendering/Direct Lighting Pass");

    const camera& camera = run.render_cam;
    const feature_limits& limits = run.params.limits;
    const auto& proj = camera.get_projection();

    const auto& gbuffer = run.rview.fbo_get("GBUFFER");
    const auto& lbuffer = run.rview.fbo_get("LBUFFER");

    const auto buffer_size = lbuffer->get_size();

    gfx::render_pass pass("Direct Lighting/Pass");
    pass.bind(lbuffer.get());
    // Offsets from the camera (camera::set_pass_view_proj): every position the lights upload is one too.
    camera.set_pass_view_proj(pass, proj);
    pass.clear(BGFX_CLEAR_COLOR, 0, 0.0f, 0);

    light_submit_context context;
    context.view = pass.id;
    context.run = &run;
    context.gbuffer = gbuffer;
    context.buffer_size = buffer_size;
    context.pre_exposure = get_pre_exposure(run.rview);
    context.inv_view_proj_relative = camera.get_inverse_view_projection_relative();
    context.terrain_shadow = get_lit_terrain_sun_shadow();
    const auto sun = context.terrain_shadow != nullptr ? pipeline::find_scene_sun(run.scn, limits) : hpp::nullopt;
    const auto viewer = run.get_light_viewer();
    const bool apply_shadows = run.runs_shadow_step();
    run.scn.registry->view<transform_component, light_component, active_component>().each(
        [&](auto e, auto&& transform_comp_ref, auto&& light_comp_ref, auto&& active)
        {
            if(!light_comp_ref.is_enabled())
            {
                return;
            }
            auto light = limit_light(light_comp_ref.get_light(), limits);
            const auto linear_color = light_comp_ref.get_linear_color();
            // A light that adds nothing anywhere is off: no view culls it.
            if(!ANONYMOUS::is_light_needed(light, linear_color))
            {
                return;
            }
            const auto world_transform = light_component::get_light_frame(transform_comp_ref.get_transform_global());
            if(viewer)
            {
                light.fade_for_camera(world_transform.get_position(), *viewer);
            }
            const bool is_sun = sun && sun->component == &light_comp_ref;
            submit_light(light,
                         world_transform,
                         linear_color,
                         apply_shadows ? light_comp_ref.find_shadow_map() : nullptr,
                         is_sun,
                         context);
        });
    submit_particle_lights(context);

    bgfx::discard();
}

void deferred::submit_light(const light& light,
                            const math::transform& world_transform,
                            const math::vec3& linear_color,
                            const shadow::shadowmap_generator* shadows,
                            bool is_sun,
                            const light_submit_context& context)
{
    const run_context& run = *context.run;
    const camera& camera = run.render_cam;
    const auto& camera_pos = camera.get_position();
    const auto& light_position = world_transform.get_position();
    const auto& light_direction = world_transform.z_unit_axis();
    const math::bsphere reach = light.compute_world_bounds_sphere(light_position, light_direction);
    const bool is_directional = light.type == light_type::directional;
    if(!ANONYMOUS::is_light_needed(light, linear_color) || !run.sees(reach))
    {
        stats_.culled_lights++;
        return;
    }
    const auto rect = ANONYMOUS::find_light_rect(camera, reach, is_directional, context.buffer_size);
    if(!rect)
    {
        // Nothing of it is in the image. The statistics count for the culling camera, which draws it when it is another.
        auto& count = run.culls_for_render_camera() ? stats_.culled_lights : stats_.drawn_lights;
        count++;
        return;
    }

    APP_SCOPE_PERF("Rendering/Direct Lighting Pass/Per Light");

    const bool has_shadows = shadows != nullptr;

    stats_.drawn_lights++;
    stats_.drawn_lights_casting_shadows += uint32_t(has_shadows);

    const auto& lprogram = has_shadows ? get_light_program(light) : get_light_program_no_shadows(light);

    lprogram.program->begin();

    const float contact_shadow_distance = light.contact_shadow.enabled
                                           ? light.contact_shadow.ray_length
                                           : 0.0f;
    // The dither advances only while TAA integrates it (aa_data.x is the temporal frame
    // index, 0 without TAA); wrapped so the noise offsets stay in float range.
    const float contact_frame = std::fmod(camera.get_aa_data().x, float(ANONYMOUS::contact_shadow_dither_frames));
    // The programs without shadow maps read no Shadow Strength: there the contact shadows take it with their opacity.
    const float contact_shadow_strength = light.casts_shadows && !has_shadows ? light.shadow_params.strength : 1.0f;
    const float contact_shadow_uniform[4] = {light.contact_shadow.occluder_thickness,
                                             light.contact_shadow.max_distance,
                                             light.contact_shadow.opacity * contact_shadow_strength,
                                             contact_frame};

    if(light.type == light_type::directional)
    {
        // x: whether the light's cascades hold the terrains (fs_pbr_lighting.sh u_sun_cascades_hold_terrains): a camera
        // run's do (gather_terrain_shadow_casters), a probe capture's hold none.
        float light_data[4] = {run.is_camera_run() ? 1.0f : 0.0f, 0.0f, 0.0f, contact_shadow_distance};

        gfx::set_uniform(lprogram.u_light_direction, light_direction);
        gfx::set_uniform(lprogram.u_light_data, light_data);
    }
    if(light.type == light_type::point)
    {
        float light_data[4] = {light.point_data.range, 0.0f, 0.0f, contact_shadow_distance};

        gfx::set_uniform(lprogram.u_light_position, light_position - camera_pos);
        gfx::set_uniform(lprogram.u_light_data, light_data);
    }

    if(light.type == light_type::spot)
    {
        float light_data[4] = {light.spot_data.get_range(),
                               math::cos(math::radians(light.spot_data.get_inner_angle() * 0.5f)),
                               math::cos(math::radians(light.spot_data.get_outer_angle() * 0.5f)),
                               contact_shadow_distance};

        gfx::set_uniform(lprogram.u_light_direction, light_direction);
        gfx::set_uniform(lprogram.u_light_position, light_position - camera_pos);
        gfx::set_uniform(lprogram.u_light_data, light_data);
    }

    if(light.type != light_type::directional)
    {
        const auto source_axis = light.compute_source_axis(world_transform.y_unit_axis());
        const float light_source[4] = {source_axis.x, source_axis.y, source_axis.z, light.source_radius};
        gfx::set_uniform(lprogram.u_light_source, light_source);
    }

    gfx::set_uniform(lprogram.u_contact_shadow, contact_shadow_uniform);

    // Written with the view's pre-exposure, like every pass that lights the HDR buffers.
    float light_color_intensity[4] = {linear_color.x,
                                      linear_color.y,
                                      linear_color.z,
                                      light.intensity * context.pre_exposure.value};

    gfx::set_uniform(lprogram.u_light_color_intensity, light_color_intensity);

    // The camera as an offset from the pass's view origin, which is the camera.
    gfx::set_uniform(lprogram.u_camera_position, math::vec4(0.0f));
    gfx::set_uniform(lprogram.u_inv_view_proj_relative, context.inv_view_proj_relative);

    size_t i = 0;
    for(; i < context.gbuffer->get_attachment_count(); ++i)
    {
        gfx::set_texture(lprogram.s_tex[i], i, context.gbuffer->get_texture(i));
    }
    // s_tex5 (RBUFFER) and s_tex6 (BRDF LUT) are the indirect pass's: a directional light takes the terrains' sun shadow
    // map at 5 and the pre-exposure at 6.
    if(has_shadows)
    {
        shadows->submit_uniforms(ANONYMOUS::light_shadow_map_stage, ANONYMOUS::light_shadow_compare_stage, camera_pos);
    }

    if(light.type == light_type::directional)
    {
        // A white fallback keeps the sampler bound when there is no layer; the enable flag skips the read.
        const auto cloud_shadow = ANONYMOUS::make_cloud_shadow_uniforms(cloud_shadow_);
        gfx::set_uniform(lprogram.u_cloudShadow, cloud_shadow.placement);
        gfx::set_uniform(lprogram.u_cloudShadow2, cloud_shadow.layer);
        gfx::set_texture(lprogram.s_cloudShadow,
                         ANONYMOUS::light_cloud_shadow_stage,
                         cloud_shadow.is_applied ? cloud_shadow_.map : default_textures::get().white_texture());
        // The scene's sun with its cascades reads the terrains' map; zero rows tell any other light there is none.
        const terrain_sun_shadow::map* terrain_shadow = is_sun && has_shadows ? context.terrain_shadow : nullptr;
        const auto terrain_params = terrain_shadow != nullptr ? get_terrain_sun_shadow_reader_params(terrain_shadow->frame)
                                                              : std::array<math::vec4, 3>{};
        lprogram.u_terrain_sun_shadow->set_uniform(terrain_params.data(), uint16_t(terrain_params.size()));
        gfx::set_texture(lprogram.s_terrain_sun_shadow,
                         ANONYMOUS::light_terrain_sun_shadow_stage,
                         terrain_shadow != nullptr ? terrain_shadow->texture : default_textures::get().white_texture());
    }
    bgfx::setScissor(rect->left, rect->top, rect->width(), rect->height());
    auto topology = gfx::clip_quad(1.0f);
    bgfx::setState(topology | BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_BLEND_ADD);
    context.pre_exposure.bind(ANONYMOUS::light_pre_exposure_stage);
    bgfx::submit(context.view, lprogram.program->native_handle());
    bgfx::setState(BGFX_STATE_DEFAULT);

    lprogram.program->end();
}

void deferred::submit_particle_lights(const light_submit_context& context)
{
    const run_context& run = *context.run;
    particle_lights_.clear();
    // Probes and captures leave particle lights out, as they do the particles: a passing flash is not baked.
    if(!run.is_camera_run())
    {
        return;
    }
    // Only emitters the views draw (billboards are marked by last frame's particle pass) light the scene.
    run.scn.registry->view<particle_emitter_component, active_component>().each(
        [&](auto e, auto&& emitter, auto&& active)
        {
            if(emitter.is_enabled() && emitter.get_light_count() > 0 && ps_soa::is_valid(emitter.get_emitter_handle()) &&
               emitter.was_used_last_frame() && is_on_rendered_layer(*run.scn.registry, e, run.culling.layers))
            {
                ps_soa::collect_particle_lights(emitter.get_emitter_handle(), particle_lights_);
            }
        });
    // Lights that add nothing or reach nothing in view do not take a place in the budget.
    const camera& culling_cam = run.culling.cam;
    std::erase_if(particle_lights_,
                  [&](const ps_soa::particle_light& particle)
                  {
                      if(!ANONYMOUS::is_adding_light(particle.intensity, particle.color))
                      {
                          return true;
                      }
                      const math::vec3 reach(particle.range);
                      const bool is_culled =
                          !culling_cam.test_aabb(math::bbox(particle.position - reach, particle.position + reach));
                      stats_.culled_lights += is_culled ? 1 : 0;
                      return is_culled;
                  });
    // The brightest within the view's budget.
    const size_t count = math::min(particle_lights_.size(), ANONYMOUS::max_particle_lights_per_view);
    stats_.culled_lights += uint32_t(particle_lights_.size() - count);
    std::partial_sort(particle_lights_.begin(),
                      particle_lights_.begin() + std::ptrdiff_t(count),
                      particle_lights_.end(),
                      [](const ps_soa::particle_light& a, const ps_soa::particle_light& b)
                      {
                          return a.intensity > b.intensity;
                      });
    light point;
    point.type = light_type::point;
    point.casts_shadows = false;
    point.source_radius = 0.0f;
    point.source_length = 0.0f;
    for(size_t index = 0; index < count; ++index)
    {
        const auto& particle = particle_lights_[index];
        point.intensity = particle.intensity;
        point.point_data.range = particle.range;
        math::transform place;
        place.set_position(particle.position);
        submit_light(point, place, particle.color, nullptr, false, context);
    }
}

auto deferred::run_indirect_lighting_pass(const camera& camera,
                                          gfx::render_view& rview,
                                          const irradiance_pass_result& irradiance_result,
                                          bool apply_reflection,
                                          const feature_limits& limits,
                                          delta_t dt) -> gfx::frame_buffer::ptr
{
    APP_SCOPE_PERF("Rendering/Indirect Lighting Pass");

    const auto& proj = camera.get_projection();
    const auto& camera_pos = camera.get_position();

    const auto& gbuffer = rview.fbo_get("GBUFFER");
    const auto& lbuffer = rview.fbo_get("LBUFFER");

    gfx::render_pass pass("Indirect Lighting/Pass");
    pass.bind(lbuffer.get());
    // Offsets from the camera (camera::set_pass_view_proj).
    camera.set_pass_view_proj(pass, proj);

    const bool samples_probe_inline = apply_reflection && inline_probe_.cubemap;
    const auto& defaults = default_textures::get();
    const gfx::texture::ptr traced_layer = apply_reflection ? get_traced_reflection_layer(rview) : defaults.black_texture();
    // Surface cache GI and SSIL produce the SAME quantity in the same units -- a hemispherical
    // indirect diffuse estimate plus the weight with which it replaces the environment probe --
    // so they feed one consumer slot and only one of them is used. The cache wins when present:
    // it sees geometry off screen and behind the camera, which SSIL cannot at any sample count.
    auto indirect_diffuse_tex = rview.tex_find("GI_RESOLVE");
    if(!indirect_diffuse_tex)
    {
        indirect_diffuse_tex = rview.tex_find("SSIL");
    }
    // The occlusion of both indirect terms: the screen-space AO, and the GTSO table for the
    // specular. The untraced reflection layer (PBUFFER) takes the full occlusion, the traced
    // layers in RBUFFER only the material AO's.
    const auto screen_ao = get_screen_ao_inputs(rview);
    // With all three screen inputs at their defaults the variant takes their values instead of fetching them.
    const bool has_screen_inputs = indirect_diffuse_tex || traced_layer != defaults.black_texture() ||
                                   screen_ao.texture != defaults.white_texture();
    const auto& full_program = samples_probe_inline ? indirect_lighting_probe_program_ : indirect_lighting_program_;
    const auto& lean_variants =
        samples_probe_inline ? indirect_lighting_probe_no_screen_inputs_ : indirect_lighting_no_screen_inputs_;
    const auto& iprogram =
        !has_screen_inputs && ANONYMOUS::is_program_loaded(lean_variants.base)
            ? ANONYMOUS::pick_indirect_lighting_variant(gbuffer_has_subsurface_, limits.detailed_indirect_lighting, lean_variants)
            : full_program;
    iprogram.program->begin();

    // The camera as an offset from the pass's view origin, which is the camera.
    gfx::set_uniform(iprogram.u_camera_position, math::vec4(0.0f));
    gfx::set_uniform(iprogram.u_inv_view_proj_relative, camera.get_inverse_view_projection_relative());

    size_t i = 0;
    for(; i < gbuffer->get_attachment_count(); ++i)
    {
        gfx::set_texture(iprogram.s_tex[i], i, gbuffer->get_texture(i));
    }
    gfx::set_texture(iprogram.s_tex[i], i, traced_layer);
    i++;
    gfx::set_texture(iprogram.s_tex[i], i, ibl_brdf_lut_.get());
    i++;
    gfx::set_texture(iprogram.s_irradiance, 7, irradiance_result.irradiance_tex ? irradiance_result.irradiance_tex : defaults.black_texture());

    // Transparent (alpha 0) fallback when both are disabled/absent so the shader's
    // mix(irradiance, ssil.rgb, ssil.a) collapses to the pure SH probe. The opaque-black
    // default (alpha 1) would instead force mix() to 0 and wipe out the ambient.
    gfx::set_texture(iprogram.s_ssil,
                     8,
                     indirect_diffuse_tex ? indirect_diffuse_tex : default_textures::get().transparent_texture());
    // Whether that slot carries a real estimate: with it the shader takes the resolve outright;
    // without it the environment SH answers (fs_pbr_lighting.sh, pbr_indirect). And whether the
    // estimate is SSIL's, whose rays resolved the screen-space visibility per pixel: it takes
    // no screen-space AO, where the GI resolve takes it below its probe lattice.
    const bool indirect_diffuse_is_ssil = indirect_diffuse_tex && !rview.tex_find("GI_RESOLVE");
    // Where the volumes only partly turn the effect on, the environment SH answers for the rest.
    const effect_weights& weights = current_run_->params.weights;
    const float indirect_diffuse_weight = indirect_diffuse_is_ssil ? weights.ssil : weights.gi;
    const float indirect_params[4] = {indirect_diffuse_tex ? indirect_diffuse_weight : 0.0f,
                                      indirect_diffuse_is_ssil ? 1.0f : 0.0f,
                                      screen_ao.multi_bounce_albedo_cap,
                                      get_gi_resolve_scale(rview)};
    gfx::set_uniform(iprogram.u_indirect_params, indirect_params);
    gfx::set_texture(iprogram.s_screen_ao, 9, screen_ao.texture);
    gfx::set_uniform(iprogram.u_screen_ao, screen_ao.params.data());
    if(samples_probe_inline)
    {
        gfx::set_texture(iprogram.s_probe_cube, 10, inline_probe_.cubemap);
        // Its position as an offset from the camera, the pass's view origin.
        gfx::set_uniform(iprogram.u_probe_sphere,
                         math::vec4(math::vec3(inline_probe_.sphere) - camera_pos, inline_probe_.sphere.w));
        gfx::set_uniform(iprogram.u_probe_sample, inline_probe_.sample);
        gfx::set_uniform(iprogram.u_probe_capture_offset, inline_probe_.capture_offset);
        gfx::set_uniform(iprogram.u_probe_layer_params, probe_layer_inputs{}.params.data());
    }
    else
    {
        const auto probe_layer = get_probe_layer_inputs(rview, apply_reflection ? get_probe_reflection_layer(rview) : nullptr);
        gfx::set_texture(iprogram.s_probe_layer,
                         10,
                         probe_layer.texture ? probe_layer.texture : default_textures::get().black_texture());
        gfx::set_uniform(iprogram.u_probe_layer_params, probe_layer.params.data());
    }
    gfx::set_texture(iprogram.s_specular_occlusion, 12, default_textures::get().specular_occlusion().texture.get());
    const auto pre_exposure = get_pre_exposure(rview);
    gfx::set_uniform(iprogram.u_pre_exposure, pre_exposure.to_uniform().data());
    pre_exposure.bind(ANONYMOUS::indirect_pre_exposure_stage);
    

    auto topology = gfx::clip_quad(1.0f);
    bgfx::setState(topology | BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_BLEND_ADD);
    bgfx::submit(pass.id, iprogram.program->native_handle());
    bgfx::setState(BGFX_STATE_DEFAULT);

    iprogram.program->end();

    bgfx::discard();

    return lbuffer;
}

void deferred::clear_traced_reflections()
{
    const auto& rbuffer = acquire_reflection_buffer("RBUFFER");
    // The traced layers composite into RBUFFER from (0, 0, 0, 1): no traced radiance yet, and
    // the whole pixel left to the probe layer.
    gfx::render_pass traced_clear_pass("Reflections/Traced Clear");
    traced_clear_pass.bind(rbuffer.get());
    traced_clear_pass.clear(BGFX_CLEAR_COLOR, ANONYMOUS::reflection_traced_clear_rgba, 0.0f, 0);
    traced_reflections_cleared_ = true;
}

void deferred::fade_traced_reflections(gfx::render_view& rview, float weight)
{
    if(weight >= 1.0f)
    {
        return;
    }
    blit_pass::run_params params;
    // Opaque black is the traced clear.
    params.input = default_textures::get().black_texture();
    params.output = acquire_reflection_buffer("RBUFFER");
    params.weight = 1.0f - weight;
    blit_pass_.run(rview, params);
}

void deferred::fade_in_rough_reflections(gfx::render_view& rview, float weight)
{
    const auto rough_specular = rview.tex_find("GI_ROUGH_SPECULAR");
    if(weight >= 1.0f || !rough_specular)
    {
        return;
    }
    blit_pass::run_params params;
    params.input = rough_specular;
    params.output = acquire_reflection_buffer("PBUFFER");
    // It covers the whole pixel, as ResolveProbeLayer (lighting.sh) reads it from its history.
    params.alpha = blit_pass::alpha_mode::opaque;
    params.color_scale = get_gi_resolve_scale(rview);
    params.weight = weight;
    blit_pass_.run(rview, params);
}

auto deferred::get_traced_reflection_layer(gfx::render_view& rview) const -> gfx::texture::ptr
{
    const auto& rbuffer = rview.fbo_find("RBUFFER");
    if(rbuffer && (traced_reflections_cleared_ || gi_reflections_written_))
    {
        return rbuffer->get_texture(0);
    }
    // Opaque black is the traced clear: no traced radiance, the whole pixel left to the probe layer.
    return default_textures::get().black_texture();
}

auto deferred::get_probe_reflection_layer(gfx::render_view& rview) const -> gfx::texture::ptr
{
    const auto& pbuffer = rview.fbo_find("PBUFFER");
    if(pbuffer && (probe_layer_written_ || gi_reflections_written_))
    {
        return pbuffer->get_texture(0);
    }
    // Transparent black is the probe layer's clear: no probe covers the pixel.
    return default_textures::get().transparent_texture();
}

void deferred::run_reflection_probe_pass(scene& scn,
                                         const camera& camera,
                                         gfx::render_view& rview,
                                         bool apply_probes,
                                         bool is_layer_read_by_gi,
                                         delta_t dt)
{
    probe_layer_written_ = false;
    inline_probe_ = {};
    if(!apply_probes)
    {
        return;
    }

    APP_SCOPE_PERF("Rendering/Reflection Probe Pass");

    std::vector<entt::entity> sorted_probes;

    // Collect the active probes the view uses that hold a bake: an unbaked probe's cubemap is uninitialized
    // memory, and a single NaN texel from it spreads across the frame through bloom. Where the GI reflections
    // replace the probes, only environment probes stay in the layer, for the rays that leave the scene.
    const bool are_probes_replaced = gi_reflections_replace_probes(current_run_->params);
    scn.registry->view<transform_component, reflection_probe_component, active_component>().each(
        [&](auto e, auto&& transform_comp_ref, auto&& probe_comp_ref, auto&& active)
        {
            const bool is_used = reflection_probe_system::is_used_in_view(probe_comp_ref.get_probe(), are_probes_replaced);
            probe_comp_ref.note_view_use(is_used);
            if(!is_used)
            {
                return;
            }
            if(probe_comp_ref.has_capture())
            {
                sorted_probes.emplace_back(e);
            }
        });

    // Sort the probes based on the method and max range
    std::sort(std::begin(sorted_probes),
              std::end(sorted_probes),
              [&](const auto& lhs, const auto& rhs)
              {
                  const auto& lhs_comp = scn.registry->get<reflection_probe_component>(lhs);
                  const auto& lhs_probe = lhs_comp.get_probe();

                  const auto& rhs_comp = scn.registry->get<reflection_probe_component>(rhs);
                  const auto& rhs_probe = rhs_comp.get_probe();

                  // Environment probes first: the other probes blend over them.
                  if(lhs_probe.method != rhs_probe.method)
                  {
                      return lhs_probe.method < rhs_probe.method;
                  }

                  // The same method: larger influences first, so the more local probes blend over them.
                  const auto& lhs_scale = scn.registry->get<transform_component>(lhs).get_transform_global().get_scale();
                  const auto& rhs_scale = scn.registry->get<transform_component>(rhs).get_transform_global().get_scale();
                  const float lhs_radius = lhs_probe.get_influence_radius(lhs_scale);
                  const float rhs_radius = rhs_probe.get_influence_radius(rhs_scale);
                  if(lhs_radius != rhs_radius)
                  {
                      return lhs_radius > rhs_radius;
                  }
                  // Equal influences keep one order from frame to frame.
                  return entt::to_integral(lhs) < entt::to_integral(rhs);
              });

    // Without probes the layer stays empty; the indirect pass reads the same empty layer from a
    // constant texture, so the full-screen clear is skipped unless the GI reflections read it.
    if(sorted_probes.empty() && !is_layer_read_by_gi)
    {
        return;
    }

    // A single probe the layer would only pass on to the indirect pass is sampled there instead.
    if(sorted_probes.size() == 1 && !is_layer_read_by_gi && !is_probe_layer_debug_view())
    {
        inline_probe_ = make_inline_probe(scn, sorted_probes.front(), rview);
        if(inline_probe_.cubemap)
        {
            return;
        }
    }

    const auto& view = camera.get_view();
    const auto& proj = camera.get_projection();
    const auto& camera_pos = camera.get_position();

    const auto& gbuffer = rview.fbo_get("GBUFFER");
    const auto& pbuffer = acquire_reflection_buffer("PBUFFER");

    const auto buffer_size = pbuffer->get_size();
    const auto pre_exposure = get_pre_exposure(rview);

    gfx::render_pass pass("Reflections/Buffer Pass");
    pass.bind(pbuffer.get());
    // Offsets from the camera (camera::set_pass_view_proj): the probes' positions and boxes upload as offsets too.
    camera.set_pass_view_proj(pass, proj);
    pass.clear(BGFX_CLEAR_COLOR, 0, 0.0f, 0);
    probe_layer_written_ = true;

    // Render or process the sorted probes, unoccluded: the GI reflection trace reads this layer
    // as the open sky, and the indirect pass occludes it (ComposeIndirectSpecular).
    for(const auto& e : sorted_probes)
    {
        auto& transform_comp_ref = scn.registry->get<transform_component>(e);
        auto& probe_comp_ref = scn.registry->get<reflection_probe_component>(e);

        const auto& probe = probe_comp_ref.get_probe();
        const auto& world_transform = transform_comp_ref.get_transform_global();
        const auto& probe_position = world_transform.get_position();
        const auto& probe_scale = world_transform.get_scale();

        irect32_t rect(0, 0, irect32_t::value_type(buffer_size.width), irect32_t::value_type(buffer_size.height));
        if(probe_comp_ref.compute_projected_sphere_rect(rect, probe_position, probe_scale, camera_pos, view, proj) == 0)
        {
            continue;
        }

        const auto& cubemap = probe_comp_ref.get_cubemap_prefiltered();

        ref_probe_program* ref_probe_program = nullptr;
        float influence_radius = 0.0f;
        if(probe.type == probe_type::sphere && sphere_ref_probe_program_.program)
        {
            ref_probe_program = &sphere_ref_probe_program_;
            influence_radius = probe.get_sphere_radius(probe_scale);
        }

        if(probe.type == probe_type::box && box_ref_probe_program_.program)
        {
            math::transform t = world_transform;
            t.scale(probe.box_data.extents);
            // World to box for offsets from the camera: inverted and moved by the camera in double, so neither large
            // position is rounded into it.
            const math::mat4 u_inv_world(glm::inverse(glm::dmat4(t.get_matrix())) *
                                         glm::translate(glm::dmat4(1.0), glm::dvec3(camera_pos)));
            float data2[4] = {probe.box_data.extents.x,
                              probe.box_data.extents.y,
                              probe.box_data.extents.z,
                              probe.box_data.transition_distance};

            ref_probe_program = &box_ref_probe_program_;

            gfx::set_uniform(box_ref_probe_program_.u_inv_world, u_inv_world);
            gfx::set_uniform(box_ref_probe_program_.u_data2, data2);

            influence_radius = probe.get_box_influence_radius(world_transform.get_scale());
        }

        if(ref_probe_program)
        {
            float mips = cubemap ? float(cubemap->info.numMips) : 1.0f;
            const math::vec3 probe_offset = probe_position - camera_pos;
            float data0[4] = {
                probe_offset.x,
                probe_offset.y,
                probe_offset.z,
                influence_radius,
            };

            const bool is_global_fallback = probe.method == reflect_method::environment;
            const float source_validity = 1.0f;
            // PBUFFER holds pre-exposed reflections; the captured cubemaps are absolute radiance.
            float data1[4] = {mips, probe.intensity * pre_exposure.value, is_global_fallback ? 1.0f : 0.0f, source_validity};
            const math::vec3& capture_offset = probe_comp_ref.get_captured_offset();
            float capture[4] = {probe_comp_ref.get_apply_prefilter() ? 1.0f : 0.0f,
                                capture_offset.x,
                                capture_offset.y,
                                capture_offset.z};

            gfx::set_uniform(ref_probe_program->u_data0, data0);
            gfx::set_uniform(ref_probe_program->u_data1, data1);
            pre_exposure.bind();
            gfx::set_uniform(ref_probe_program->u_capture, capture);

            for(size_t i = 0; i < gbuffer->get_attachment_count(); ++i)
            {
                gfx::set_texture(ref_probe_program->s_tex[i], i, gbuffer->get_texture(i));
            }

            gfx::set_texture(ref_probe_program->s_tex_cube, 5, cubemap);

            bgfx::setScissor(rect.left, rect.top, rect.width(), rect.height());
            auto topology = gfx::clip_quad(1.0f);
            // Over-blend, rgb premultiplied by the probe's weight and alpha the union of the
            // coverages (1 - (1 - a)(1 - b)): the indirect pass and the GI reflection sky
            // fallback read that alpha as how much of the pixel the probes answer, and fill the
            // rest with the environment. BGFX_STATE_BLEND_ALPHA on alpha squared it instead.
            bgfx::setState(topology | BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A |
                           BGFX_STATE_BLEND_FUNC_SEPARATE(BGFX_STATE_BLEND_SRC_ALPHA,
                                                          BGFX_STATE_BLEND_INV_SRC_ALPHA,
                                                          BGFX_STATE_BLEND_ONE,
                                                          BGFX_STATE_BLEND_INV_SRC_ALPHA));

            ref_probe_program->program->begin();
            bgfx::submit(pass.id, ref_probe_program->program->native_handle());
            bgfx::setState(BGFX_STATE_DEFAULT);
            ref_probe_program->program->end();
        }
    }

    bgfx::discard();
}

auto deferred::make_inline_probe(scene& scn, entt::entity probe, gfx::render_view& rview) const -> inline_probe
{
    auto& probe_comp = scn.registry->get<reflection_probe_component>(probe);
    const auto& settings = probe_comp.get_probe();
    const auto& cubemap = probe_comp.get_cubemap_prefiltered();
    if(settings.type != probe_type::sphere || !cubemap || !indirect_lighting_probe_program_.program ||
       !indirect_lighting_probe_program_.program->is_valid())
    {
        return {};
    }
    const auto& world_transform = scn.registry->get<transform_component>(probe).get_transform_global();
    // The same probe the layer pass would draw (fs_sphere_reflection_probe: u_data0, u_data1, u_capture).
    inline_probe result;
    result.cubemap = cubemap;
    result.sphere = math::vec4(world_transform.get_position(), settings.get_sphere_radius(world_transform.get_scale()));
    result.sample = math::vec4(float(cubemap->info.numMips),
                               settings.intensity * get_pre_exposure(rview).value,
                               probe_comp.get_apply_prefilter() ? 1.0f : 0.0f,
                               1.0f);
    result.capture_offset = math::vec4(probe_comp.get_captured_offset(), 0.0f);
    return result;
}

auto deferred::is_probe_layer_debug_view() const -> bool
{
    return debug_pass_ == debug_pass_ao_bent_normals || (debug_pass_ >= 0 && debug_pass_ < debug_pass_gbuffer_modes);
}

namespace
{
/// The cloud mode @p limits let a sky render: without volumetric clouds, volumetric ones render flat.
auto limit_cloud_mode(skylight_component::cloud_mode mode, const feature_limits& limits) -> skylight_component::cloud_mode
{
    if(!limits.volumetric_clouds && mode == skylight_component::cloud_mode::volumetric)
    {
        return skylight_component::cloud_mode::flat;
    }
    return mode;
}

/// Copies the skylight settings into the atmospheric pass parameters, the cloud mode as @p limits allow it (the
/// cloud shadow map and the sky must both render the limited mode). Returns false when the scene has no active
/// skylight. Only the sun direction depends on the directional light.
auto gather_skylight_params(scene& scn,
                            const feature_limits& limits,
                            atmospheric_pass_perez::run_params& params_perez,
                            atmospheric_pass_skybox::run_params& params_skybox,
                            skylight_component::sky_mode& mode) -> bool
{
    bool found_sun = false;
    const auto sky = find_skylight_in_effect(*scn.registry);
    scn.registry->view<transform_component, skylight_component, active_component>().each(
        [&](auto e, auto&& transform_comp_ref, auto&& light_comp_ref, auto&& active)
        {
            if(e != sky.entity())
            {
                return;
            }
            auto entity = scn.create_handle(e);

            const auto& cubemap = light_comp_ref.get_cubemap();
            auto cubemap_texture = cubemap.get();
            if(cubemap_texture)
            {
                if(cubemap_texture->info.cubeMap)
                {
                    params_skybox.cubemap = cubemap;
                }
            }

            mode = light_comp_ref.get_mode();
            found_sun = true;

            params_perez.turbidity = light_comp_ref.get_turbidity();
            params_perez.sky_brightness = light_comp_ref.get_sky_brightness();
            params_perez.cloud_mode = static_cast<int>(limit_cloud_mode(light_comp_ref.get_cloud_mode(), limits));
            params_perez.cloud_coverage = light_comp_ref.get_cloud_coverage();
            params_perez.cloud_macro_variation = light_comp_ref.get_cloud_macro_variation();
            params_perez.cloud_base_altitude = light_comp_ref.get_cloud_base_altitude();
            params_perez.cloud_thickness = light_comp_ref.get_cloud_thickness();
            params_perez.cloud_size = light_comp_ref.get_cloud_size();
            params_perez.cloud_softness = light_comp_ref.get_cloud_softness();
            params_perez.cloud_detail_erode = light_comp_ref.get_cloud_detail_erode();
            params_perez.cloud_density = light_comp_ref.get_cloud_density();
            params_perez.cloud_shadow_strength = light_comp_ref.get_cloud_shadow_strength();
            params_perez.cloud_brightness = light_comp_ref.get_cloud_brightness();
            params_perez.cloud_world_space_altitude = light_comp_ref.get_cloud_world_space_altitude();
            params_perez.cloud_shadows = light_comp_ref.get_cloud_shadows();
            params_perez.cloud_shadow_opacity = light_comp_ref.get_cloud_shadow_opacity();
            params_perez.cloud_wind_offset = light_comp_ref.get_cloud_wind_offset();
            params_perez.cloud_time = light_comp_ref.get_cloud_time();

            if(auto light_comp = entity.template try_get<light_component>())
            {
                const auto& light = light_comp->get_light();

                if(light.type == light_type::directional)
                {
                    params_perez.light_direction =
                        light_component::get_light_frame(transform_comp_ref.get_transform_global()).z_unit_axis();
                }
            }
            params_skybox.sky_brightness = light_comp_ref.get_sky_brightness();
        });
    return found_sun;
}
} // namespace

auto deferred::get_skylight_params(scene& scn, const feature_limits& limits) -> const skylight_frame_params&
{
    const uint64_t frame = gfx::get_render_frame();
    auto& cached = skylight_params_;
    if(cached.frame == frame && cached.registry == scn.registry.get() && cached.limits == limits)
    {
        return cached;
    }
    cached = {};
    cached.frame = frame;
    cached.registry = scn.registry.get();
    cached.limits = limits;
    cached.sun_intensity = find_sun_luminous_intensity(scn);
    skylight_component::sky_mode mode{};
    cached.has_skylight = gather_skylight_params(scn, limits, cached.perez, cached.skybox, mode);
    cached.is_skybox = mode == skylight_component::sky_mode::skybox;
    cached.perez.sun_intensity = cached.sun_intensity;
    return cached;
}

void deferred::run_cloud_shadow_pass(scene& scn,
                                     const camera& camera,
                                     gfx::render_view& rview,
                                     const feature_limits& limits)
{
    cloud_shadow_ = {};
    // The map is an R8 target with mips the backend builds; without them the lights take no cloud shadow.
    if(!get_render_feature_support().is_available(render_feature::cloud_shadow))
    {
        return;
    }
    const auto& sky = get_skylight_params(scn, limits);
    if(!sky.has_skylight || sky.is_skybox)
    {
        return;
    }
    APP_SCOPE_PERF("Rendering/Cloud Shadow Pass");
    cloud_shadow_ = atmospheric_pass_perez_.run_cloud_shadow_pass(camera, rview, sky.perez);
}

void deferred::run_background_color_pass(const camera& camera, gfx::render_view& rview, const math::color& color)
{
    APP_SCOPE_PERF("Rendering/Background Color Pass");
    auto c = camera;
    c.set_projection_mode(projection_mode::perspective);
    // The color is picked as the eye sees it: as light it is linear, and exposure and tone mapping then change it as
    // they change the rest of the image.
    const math::color linear = color.to_linear();
    atmospheric_pass_skybox_.run_color(rview.fbo_get("LBUFFER_DEPTH"),
                                       c,
                                       math::vec3(linear.value.r, linear.value.g, linear.value.b),
                                       get_pre_exposure(rview));
}

void deferred::run_atmospherics_pass(const gfx::frame_buffer::ptr& target,
                                     scene& scn,
                                     const camera& camera,
                                     gfx::render_view& rview,
                                     const feature_limits& limits)
{
    APP_SCOPE_PERF("Rendering/Atmospheric Pass");

    const auto& sky = get_skylight_params(scn, limits);

    if(!sky.has_skylight)
    {
        return;
    }
    atmospheric_pass_perez::run_params params_perez = sky.perez;
    atmospheric_pass_skybox::run_params params_skybox = sky.skybox;
    const auto pre_exposure = get_pre_exposure(rview);
    params_perez.pre_exposure = pre_exposure;
    params_skybox.sky_brightness *= pre_exposure.value;
    params_skybox.pre_exposure = pre_exposure;
    const auto& viewport_size = camera.get_viewport_size();

    auto c = camera;
    c.set_projection_mode(projection_mode::perspective);

    auto lbuffer_depth = rview.fbo_get("LBUFFER_DEPTH");

    if(sky.is_skybox)
    {
        atmospheric_pass_skybox_.run(lbuffer_depth, c, rview, params_skybox);
    }
    else
    {
        // target is the color-only LBUFFER over the same texture: the cloud composite
        // renders into it because it samples the depth that LBUFFER_DEPTH attaches.
        atmospheric_pass_perez_.run(lbuffer_depth, target, c, rview, params_perez);
    }
}

namespace
{
/**
 * The sun the fog scatters: the strongest enabled directional light, as the lit particles pick it, with its shadow
 * cascades when @p use_shadow_maps (the run built them) and the light renders them as `limits` limit it, and the
 * terrains' @p terrain_shadow map beside them. A sun without cascades the fog can read (scene_sun::find_cascades)
 * shadows it through the terrains' map alone.
 */
auto find_fog_sun(scene& scn,
                  bool use_shadow_maps,
                  const feature_limits& limits,
                  const terrain_sun_shadow::map* terrain_shadow) -> fog_pass::sun_light
{
    fog_pass::sun_light sun;
    const auto picked = pipeline::find_scene_sun(scn, limits);
    if(!picked)
    {
        return sun;
    }
    const auto& light = picked->settings;
    // The light travels along its z axis; the fog wants the direction toward it.
    sun.direction = -picked->frame.z_unit_axis();
    sun.illuminance = picked->component->get_linear_color() * (light.intensity * light.volumetric_intensity);
    sun.shadow = use_shadow_maps ? picked->find_cascades() : nullptr;
    sun.shadow_cascades = sun.shadow != nullptr ? std::uint32_t(light.directional_shadow_params.num_splits) : 0u;
    sun.shadow_depth_offset = light.shadow_params.depth == sm_depth::linear ? 0.5f : 0.0f;
    sun.shadow_strength = light.shadow_params.strength;
    // The terrains' map, as the sun's direct light reads it: beside its cascades.
    sun.terrain_shadow = picked->component->find_shadow_map() != nullptr ? terrain_shadow : nullptr;
    return sun;
}

/// The enabled fog volumes @p culling_cam sees.
auto gather_fog_volumes(scene& scn, const camera& culling_cam) -> std::vector<fog_pass::fog_volume>
{
    std::vector<fog_pass::fog_volume> volumes;
    scn.registry->view<transform_component, fog_volume_component, active_component>().each(
        [&](auto e, auto&& transform_comp, auto&& volume_comp, auto&& active)
        {
            if(!volume_comp.enabled)
            {
                return;
            }
            const auto& world = transform_comp.get_transform_global();
            const math::vec3& extents = volume_comp.settings.extents;
            if(!culling_cam.test_obb(math::bbox(-extents, extents), world))
            {
                return;
            }
            volumes.push_back({world, volume_comp.settings});
        });
    return volumes;
}

/// The enabled point and spot lights that scatter in the fog (volumetric intensity above 0), faded by their distance from
/// @p viewer. With @p seen_in, only those that reach into it.
auto gather_fog_local_lights(scene& scn, const math::vec3& viewer, const math::frustum* seen_in, bool use_shadow_maps)
    -> std::vector<fog_pass::local_light>
{
    std::vector<fog_pass::local_light> lights;
    scn.registry->view<transform_component, light_component, active_component>().each(
        [&](auto e, auto&& transform_comp, auto&& light_comp, auto&& active)
        {
            const auto& light = light_comp.get_light();
            if(!light_comp.is_enabled() || light.type == light_type::directional || light.intensity <= 0.0f ||
               light.volumetric_intensity <= 0.0f)
            {
                return;
            }
            const auto world = light_component::get_light_frame(transform_comp.get_transform_global());
            const float fade = light.compute_draw_fade(world.get_position(), viewer);
            if(fade <= 0.0f)
            {
                return;
            }
            if(seen_in != nullptr && !seen_in->test_sphere(light.compute_world_bounds_sphere(world.get_position(), world.z_unit_axis())))
            {
                return;
            }
            fog_pass::local_light local;
            local.id = static_cast<std::uint32_t>(entt::to_integral(e));
            local.position = world.get_position();
            local.direction = world.z_unit_axis();
            local.is_spot = light.type == light_type::spot;
            local.range = local.is_spot ? light.spot_data.get_range() : light.point_data.range;
            // Half angles, as the direct lighting gets them.
            local.cos_inner = math::cos(math::radians(light.spot_data.get_inner_angle() * 0.5f));
            local.cos_outer = math::cos(math::radians(light.spot_data.get_outer_angle() * 0.5f));
            local.intensity = light_comp.get_linear_color() * (light.intensity * light.volumetric_intensity * fade);
            if(use_shadow_maps)
            {
                local.shadow = fog_pass::find_light_shadow(light_comp);
            }
            lights.push_back(local);
        });
    return lights;
}
} // namespace

auto deferred::run_fog_pass(const run_context& run, const gfx::frame_buffer::ptr& target) -> fog_pass::shader_params
{
    const camera& camera = run.render_cam;
    auto& rview = run.rview;
    const run_params& rparams = run.params;
    const bool use_shadow_maps = run.runs_shadow_step();
    // The fog integrates along rays from the camera's position, which an orthographic view does not have.
    if(!rparams.fill_fog_params || camera.get_projection_mode() != projection_mode::perspective)
    {
        fog_pass_.release_volumetric(rview);
        return {};
    }
    APP_SCOPE_PERF("Rendering/Fog Pass");
    fog_pass::run_params params;
    rparams.fill_fog_params(params);
    params.target = target;
    params.depth = rview.tex_find("DEPTH");
    params.environment = rview.tex_find("IRRADIANCE_SH");
    params.pre_exposure = get_pre_exposure(rview);
    // The run's terrain map is of the same sun (pipeline::find_scene_sun under the same limits).
    params.sun = find_fog_sun(run.scn, use_shadow_maps, rparams.limits, get_lit_terrain_sun_shadow());
    // The same cloud shadow the directional light applies.
    const auto cloud_shadow = ANONYMOUS::make_cloud_shadow_uniforms(cloud_shadow_);
    params.clouds.map = cloud_shadow.is_applied ? cloud_shadow_.map : gfx::texture::ptr{};
    params.clouds.placement = cloud_shadow.placement;
    params.clouds.layer = cloud_shadow.layer;
    params.allows_volumetric = rparams.limits.volumetric_fog;
    params.volumes = gather_fog_volumes(run.scn, run.culling.cam);
    params.is_camera_cut = has_camera_cut(camera);
    params.gi = fog_gi_;
    if(params.config.volumetric && params.allows_volumetric)
    {
        // A light out of the image's own view reaches none of the froxels, which fill that view alone.
        const auto* seen_in = run.culls_for_render_camera() ? nullptr : &run.culling.cam.get_frustum();
        params.local_lights = gather_fog_local_lights(run.scn, run.culling.cam.get_position(), seen_in, use_shadow_maps);
        // The depth pyramid's views are made whenever the volumetric layer may run, so the views after them keep
        // their places whether or not the GI fog volume builds a pyramid this frame.
        const gfx::render_pass pyramid_generate("Fog/Hi-Z Farthest Generate");
        const gfx::render_pass pyramid_downsample("Fog/Hi-Z Farthest Downsample");
        if(fog_pass::wants_gi_volume(params))
        {
            params.gi.farthest_depth =
                find_farthest_depth(rview, params.depth, {pyramid_generate.id, pyramid_downsample.id});
        }
    }
    return fog_pass_.run(camera, rview, params);
}

auto deferred::get_farthest_depth_desc(usize32_t size) -> gfx::texture_desc
{
    return {.size = size,
            .format = bgfx::TextureFormat::R32F,
            .flags = BGFX_TEXTURE_RT | BGFX_TEXTURE_COMPUTE_WRITE | BGFX_SAMPLER_POINT | BGFX_SAMPLER_UVW_CLAMP,
            .has_mips = true};
}

auto deferred::build_farthest_depth(gfx::render_view& rview,
                                    const gfx::texture::ptr& depth,
                                    const gfx::texture::ptr& pyramid,
                                    const std::array<bgfx::ViewId, 2>& views) -> bool
{
    hiz_pass::run_params params;
    params.depth_buffer = depth;
    params.output_hiz = pyramid;
    params.farthest = true;
    params.views = views;
    return hiz_pass_.run(rview, params);
}

auto deferred::find_farthest_depth(gfx::render_view& rview,
                                   const gfx::texture::ptr& depth,
                                   const std::array<bgfx::ViewId, 2>& views) -> gfx::texture::ptr
{
    // The plants drawn after their pyramid only bring the depth nearer, so a cell behind its farthest depth is
    // behind the final depth too.
    if(const auto* occlusion = find_foliage_occlusion(rview))
    {
        return occlusion->pyramid;
    }
    if(!depth)
    {
        return {};
    }
    const auto& pyramid = rview.tex_acquire_transient(
        "FARTHEST_DEPTH",
        get_farthest_depth_desc(usize32_t(depth->info.width, depth->info.height)));
    return build_farthest_depth(rview, depth, pyramid, views) ? pyramid : gfx::texture::ptr{};
}

void deferred::run_ssr_pass(const camera& camera,
                            gfx::render_view& rview,
                            const run_params& rparams)
{
    if(!is_ssr_wanted(rparams))
    {
        ssr_pass_.release_resources(rview);
        return;
    }

    ssr_pass::run_params ssr_params;

    ssr_params.output = acquire_reflection_buffer("RBUFFER");
    ssr_params.g_buffer = rview.fbo_get("GBUFFER");

    // Last frame's post-TAA linear scene color. Before the first snapshot exists the
    // fallback is BLACK, not LBUFFER: on frame 0 the LBUFFER was just created and has
    // not been written yet (its first clear happens in the direct lighting pass, which
    // runs AFTER SSR), so it would trace one frame of undefined GPU memory as radiance.
    auto prev_scene = rview.tex_find("PREV_SCENE_HDR");
    ssr_params.previous_frame = prev_scene ? prev_scene : default_textures::get().black_texture();
    // This frame's velocity buffer, handed to the pass explicitly (a valid texture IS the enable).
    ssr_params.velocity = rview.tex_find("VELOCITY");

    ssr_params.cam = &camera;

    if(rparams.fill_ssr_params)
    {
        rparams.fill_ssr_params(ssr_params);
    }

    // Content-lag signal for the temporal's release ceiling (see run_params) - held one
    // accumulation window past the last mover draw. Placed after fill_ssr_params so the
    // settings window is final.
    const uint64_t ssr_frame_now = gfx::get_render_frame();
    ssr_params.velocity_movers_recent =
        velocity_movers_frame_ != ~0ull && ssr_frame_now >= velocity_movers_frame_ &&
        ssr_frame_now - velocity_movers_frame_ <=
            uint64_t(math::max(ssr_params.settings.fidelityfx.temporal.max_accum_frames, 1));

    ssr_params.hiz_buffer = rview.tex_get("HIZBUFFER");
    ssr_params.pre_exposure = get_pre_exposure(rview);

    ssr_pass_.run(rview, ssr_params);
    fade_traced_reflections(rview, rparams.weights.ssr);
}

void deferred::run_screen_ao_pass(const camera& camera, gfx::render_view& rview, delta_t dt, const run_params& rparams)
{
    if(gi_short_range_ao_owns_view(rparams))
    {
        gtao_pass_.release_resources(rview);
        return;
    }
    // GTAO takes precedence: with both volumes enabled only GTAO runs.
    if(run_gtao_pass(camera, rview, rparams))
    {
        return;
    }
    run_assao_pass(camera, rview, dt, rparams);
}

auto deferred::run_gtao_pass(const camera& camera, gfx::render_view& rview, const run_params& rparams) -> bool
{
    if(!reflection_screen_stack_enabled(rparams) || !rparams.fill_gtao_params)
    {
        gtao_pass_.release_resources(rview);
        return false;
    }
    gtao_pass::run_params gtao_params;
    gtao_params.g_buffer = rview.fbo_get("GBUFFER");
    // This frame's velocity buffer and last frame's depth; a null texture disables the
    // respective temporal path inside the pass.
    gtao_params.velocity = rview.tex_find("VELOCITY");
    gtao_params.prev_depth = rview.tex_find("PREV_DEPTH");
    gtao_params.cam = &camera;
    rparams.fill_gtao_params(gtao_params);
    auto result = gtao_pass_.run(rview, gtao_params);
    if(!result)
    {
        return false;
    }
    rview.tex_publish("GTAO", result);
    rview.data().get_or_emplace<gtao_pass::settings>("GTAO_SETTINGS") = gtao_params.config;
    return true;
}

auto deferred::get_probe_layer_inputs(gfx::render_view& rview, const gfx::texture::ptr& pbuffer) const
    -> probe_layer_inputs
{
    probe_layer_inputs inputs;
    inputs.texture = pbuffer;
    const bool is_fading_in = current_run_->params.weights.gi < 1.0f;
    if(!gi_reflections_written_ || !pbuffer || is_fading_in)
    {
        return inputs;
    }
    // The GI reflections own the view: the gather's rough specular is the whole untraced layer (no reflection
    // probes or sky specular are composited under it), read straight from its history.
    const auto rough_specular = rview.tex_find("GI_ROUGH_SPECULAR");
    inputs.texture = rough_specular ? rough_specular : default_textures::get().black_texture();
    inputs.params = {1.0f, get_gi_resolve_scale(rview), rough_specular ? 1.0f : 0.0f, 0.0f};
    return inputs;
}

auto deferred::get_screen_ao_inputs(gfx::render_view& rview) const -> screen_ao_inputs
{
    const effect_weights& weights = current_run_->params.weights;
    screen_ao_inputs inputs;
    inputs.texture = default_textures::get().white_texture();
    inputs.params = {1.0f, 0.0f, 1.0f, 0.0f};
    // The GI's short-range AO when the gather produced it this frame: the diffuse takes the
    // visibility through the multi-bounce fit at the post-process intensity the gather
    // published with it (no bent normal: the ambient axis stays the normal), the untraced
    // specular the bent cone.
    const auto& gi_ao = rview.tex_find(gi_gather_pass::screen_ao_texture);
    using screen_ao_state = gi_gather_pass::screen_ao_state;
    const auto* gi_ao_state = rview.data().try_get<screen_ao_state>(screen_ao_state::view_key);
    if(gi_ao && gi_ao_state && gi_ao_state->frame == uint32_t(gfx::get_render_frame()))
    {
        inputs.texture = gi_ao;
        inputs.params = {gi_ao_state->intensity * weights.gi, 0.0f, 1.0f, 1.0f};
        inputs.multi_bounce_albedo_cap = gi::GI_SHORT_RANGE_AO_MAX_MULTIBOUNCE_ALBEDO;
        return inputs;
    }
    const auto& gtao_tex = rview.tex_find("GTAO");
    const auto* gtao_settings = rview.data().try_get<gtao_pass::settings>("GTAO_SETTINGS");
    if(gtao_tex && gtao_settings)
    {
        inputs.texture = gtao_tex;
        inputs.params = {gtao_settings->intensity * weights.screen_ao,
                         gtao_settings->bent_normal_strength * weights.screen_ao,
                         gtao_settings->multi_bounce ? 1.0f : 0.0f,
                         1.0f};
    }
    else if(auto assao_tex = assao_pass_.get_ao_texture(rview))
    {
        inputs.texture = assao_tex;
        inputs.params[0] = weights.screen_ao;
    }
    return inputs;
}

void deferred::run_ssil_pass(const camera& camera,
                             gfx::render_view& rview,
                             const run_params& rparams,
                             bool gi_active)
{
    // Under GI the indirect pass reads GI_RESOLVE, never SSIL: nothing would consume the result.
    if(gi_active || !reflection_screen_stack_enabled(rparams) || !rparams.fill_ssil_params)
    {
        ssil_pass_.release_resources(rview);
        rview.tex_remove("PREV_SSIL");
        return;
    }

    ssil_pass::run_params ssil_params;
    ssil_params.g_buffer = rview.fbo_get("GBUFFER");
    ssil_params.direct_lighting = rview.fbo_get("LBUFFER")->get_texture(0);
    ssil_params.prev_depth = rview.tex_find("PREV_DEPTH");
    // This frame's velocity buffer, handed to the pass explicitly (a valid texture IS the enable).
    ssil_params.velocity = rview.tex_find("VELOCITY");
    ssil_params.prev_ssil = rview.tex_find("PREV_SSIL");
    // This frame's environment SH (the irradiance pass runs before SSIL); used as the per-ray miss
    // fallback so escaped rays integrate the environment.
    ssil_params.irradiance_sh = rview.tex_find("IRRADIANCE_SH");
    ssil_params.cam = &camera;

    rparams.fill_ssil_params(ssil_params);

    ssil_params.hiz_buffer = rview.tex_get("HIZBUFFER");
    ssil_params.pre_exposure = get_pre_exposure(rview);

    auto result = ssil_pass_.run(rview, ssil_params);
    rview.tex_publish("SSIL", result);

    if(ssil_params.settings.enable_multi_bounce && result)
    {
        // 1:1 blit of the SSIL output into PREV_SSIL. The output is full-res when the
        // trace runs reduced-res (the joint-bilateral upsample pass already reconstructed
        // it edge-aware), so feeding it back is safe -- the old failure mode was a NAIVE
        // full-viewport upscale that bled bright indirect across depth boundaries. Sizing
        // PREV_SSIL to the result keeps the blit a 1:1 copy regardless of trace resolution.
        const auto& prev_ssil =
            rview.tex_acquire("PREV_SSIL",
                              {.size = result->get_size(),
                               .format = bgfx::TextureFormat::RGBA16F,
                               .flags = BGFX_TEXTURE_BLIT_DST | BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP});
        gfx::render_pass blit_pass("SSIL/Prev SSIL Blit Pass");
        bgfx::blit(blit_pass.id,
                   bgfx::TextureRegion{.handle = prev_ssil->native_handle()},
                   bgfx::TextureRegion{.handle = result->native_handle()});
    }
    else
    {
        rview.tex_remove("PREV_SSIL");
    }

}

} // namespace rendering
} // namespace unravel
