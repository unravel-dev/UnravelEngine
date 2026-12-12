#include "atmospheric_pass_perez.h"
#include "pass_helpers.h"
#include <engine/assets/asset_manager.h>
#include <engine/rendering/atmosphere_sky_irradiance.h>
#include <engine/rendering/default_textures.h>
#include <engine/rendering/perez_luminance.h>
#include <graphics/render_pass.h>
#include <graphics/texture.h>
#include <bx/math.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <map>

namespace unravel
{

namespace
{
// Represents color. Color-space depends on context.
// In the code below, used to represent color in XYZ, and RGB color-space
typedef bx::Vec3 Color;

// Performs piecewise linear interpolation of a Color parameter.
class dynamic_value_controller
{
    using value_type = Color;
    using key_map = std::map<float, value_type>;

public:
    dynamic_value_controller(const key_map& keymap) : key_map_(keymap)
    {
    }

    value_type get_value(float time) const
    {
        auto itUpper = key_map_.upper_bound(time + 1e-6f);
        // Before the first key and past the last, the value holds.
        if(itUpper == key_map_.begin())
        {
            return itUpper->second;
        }

        auto itLower = std::prev(itUpper);
        if(itUpper == key_map_.end())
        {
            return itLower->second;
        }

        float lowerTime = itLower->first;
        const auto& lowerVal = itLower->second;
        float upperTime = itUpper->first;
        const auto& upperVal = itUpper->second;

        if(lowerTime == upperTime)
        {
            return lowerVal;
        }

        return interpolate(lowerTime, lowerVal, upperTime, upperVal, time);
    };

private:
    value_type interpolate(float lowerTime,
                           const value_type& lowerVal,
                           float upperTime,
                           const value_type& upperVal,
                           float time) const
    {
        const float tt = (time - lowerTime) / (upperTime - lowerTime);
        const auto result = bx::lerp(lowerVal, upperVal, tt);
        return result;
    };

    const key_map& key_map_;
};

// HDTV rec. 709 matrix.
static constexpr float M_XYZ2RGB[] = {
    3.240479f,
    -0.969256f,
    0.055648f,
    -1.53715f,
    1.875991f,
    -0.204043f,
    -0.49853f,
    0.041556f,
    1.057311f,
};

// Converts color representation from CIE XYZ to RGB color-space.
Color xyzToRgb(const Color& xyz)
{
    Color rgb(bx::InitNone);
    rgb.x = M_XYZ2RGB[0] * xyz.x + M_XYZ2RGB[3] * xyz.y + M_XYZ2RGB[6] * xyz.z;
    rgb.y = M_XYZ2RGB[1] * xyz.x + M_XYZ2RGB[4] * xyz.y + M_XYZ2RGB[7] * xyz.z;
    rgb.z = M_XYZ2RGB[2] * xyz.x + M_XYZ2RGB[5] * xyz.y + M_XYZ2RGB[8] * xyz.z;
    return rgb;
};

// Precomputed luminance of sunlight in XYZ colorspace, from the Bird clear-sky model.
// This table is used for piecewise linear interpolation. Transitions from and to 0.0 at sunset and sunrise are highly
// inaccurate
static std::map<float, Color> sunLuminanceXYZTable = {
    {5.0f, {0.000000f, 0.000000f, 0.000000f}},
    {7.0f, {12.703322f, 12.989393f, 9.100411f}},
    {8.0f, {13.202644f, 13.597814f, 11.524929f}},
    {9.0f, {13.192974f, 13.597458f, 12.264488f}},
    {10.0f, {13.132943f, 13.535914f, 12.560032f}},
    {11.0f, {13.088722f, 13.489535f, 12.692996f}},
    {12.0f, {13.067827f, 13.467483f, 12.745179f}},
    {13.0f, {13.069653f, 13.469413f, 12.740822f}},
    {14.0f, {13.094319f, 13.495428f, 12.678066f}},
    {15.0f, {13.142133f, 13.545483f, 12.526785f}},
    {16.0f, {13.201734f, 13.606017f, 12.188001f}},
    {17.0f, {13.182774f, 13.572725f, 11.311157f}},
    {18.0f, {12.448635f, 12.672520f, 8.267771f}},
    {20.0f, {0.000000f, 0.000000f, 0.000000f}},
};

// Precomputed luminance of sky in the zenith point in XYZ colorspace, from the Bird clear-sky model.
// This table is used for piecewise linear interpolation. Day/night transitions are highly inaccurate.
// The scale of luminance change in Day/night transitions is not preserved.
// Luminance at night was increased to eliminate need the of HDR render.
static std::map<float, Color> skyLuminanceXYZTable = {
    {0.0f, bx::mul({0.308f, 0.308f, 0.411f}, 0.0f)},
    //{1.0f, {0.308f, 0.308f, 0.410f}},
    //{2.0f, {0.301f, 0.301f, 0.402f}},
    //{3.0f, {0.287f, 0.287f, 0.382f}},
    {4.0f, bx::mul({0.258f, 0.258f, 0.344f}, 0.05f)},
    {5.0f, {0.258f, 0.258f, 0.344f}},
    {7.0f, {0.962851f, 1.000000f, 1.747835f}},
    {8.0f, {0.967787f, 1.000000f, 1.776762f}},
    {9.0f, {0.970173f, 1.000000f, 1.788413f}},
    {10.0f, {0.971431f, 1.000000f, 1.794102f}},
    {11.0f, {0.972099f, 1.000000f, 1.797096f}},
    {12.0f, {0.972385f, 1.000000f, 1.798389f}},
    {13.0f, {0.972361f, 1.000000f, 1.798278f}},
    {14.0f, {0.972020f, 1.000000f, 1.796740f}},
    {15.0f, {0.971275f, 1.000000f, 1.793407f}},
    {16.0f, {0.969885f, 1.000000f, 1.787078f}},
    {17.0f, {0.967216f, 1.000000f, 1.773758f}},
    {18.0f, {0.961668f, 1.000000f, 1.739891f}},
    {20.0f, {0.264f, 0.264f, 0.352f}},
    {21.0f, bx::mul({0.264f, 0.264f, 0.352f}, 0.05f)},
    //{22.0f, {0.290f, 0.290f, 0.386f}},
    {23.0f, bx::mul({0.308f, 0.308f, 0.411f}, 0.0f)},
    {24.0f, bx::mul({0.308f, 0.308f, 0.411f}, 0.0f)},
};

// Turbidity tables of the Preetham daylight model: Perez coefficient = ABCDE_t x turbidity + ABCDE.
// Coefficients correspond to xyY colorspace.
static constexpr Color ABCDE[] = {
    {-0.2592f, -0.2608f, -1.4630f},
    {0.0008f, 0.0092f, 0.4275f},
    {0.2125f, 0.2102f, 5.3251f},
    {-0.8989f, -1.6537f, -2.5771f},
    {0.0452f, 0.0529f, 0.3703f},
};

static constexpr Color ABCDE_t[] = {
    {-0.0193f, -0.0167f, 0.1787f},
    {-0.0665f, -0.0950f, -0.3554f},
    {-0.0004f, -0.0079f, -0.0227f},
    {-0.0641f, -0.0441f, 0.1206f},
    {-0.0033f, -0.0109f, -0.0670f},
};

void compute_perez_coeff(float _turbidity, float* _outPerezCoeff)
{
    const bx::Vec3 turbidity = {_turbidity, _turbidity, _turbidity};
    for(uint32_t ii = 0; ii < 5; ++ii)
    {
        const bx::Vec3 tmp = bx::mad(ABCDE_t[ii], turbidity, ABCDE[ii]);
        float* out = _outPerezCoeff + 4 * ii;
        bx::store(out, tmp);
        out[3] = 0.0f;
    }
}

float hour_of_day(math::vec3 sun_dir)
{
    // Define the ground normal vector (assuming flat and horizontal ground)
    math::vec3 normal(0.0, -1.0, 0.0);

    auto v1 = sun_dir;
    auto v2 = normal;
    auto ref = math::vec3(-1.0f, 0.0f, 0.0f);

    float angle = math::orientedAngle(v1, v2, ref);  // angle in [-pi, pi]
    angle = math::mod(angle, 2 * math::pi<float>()); // angle in [0, 2pi]
    angle = math::degrees(angle);
    // The hour angle is 0 at 6:00, 90 at 12:00, and 180 at 18:00
    // Therefore, we can use a simple linear formula to map the hour angle to the hour of day
    float hour_of_day = angle / 15;

    // Return the hour of day
    return hour_of_day;
}
} // namespace

atmospheric_pass_perez::~atmospheric_pass_perez()
{
    vb_.reset();
    ib_.reset();
}

auto atmospheric_pass_perez::init(rtti::context& ctx) -> bool
{
    auto& am = ctx.get_cached<asset_manager>();
    auto vs_sky = am.get_asset<gfx::shader>("engine:/data/shaders/atmospherics/vs_sky.eshader");
    auto fs_sky = am.get_asset<gfx::shader>("engine:/data/shaders/atmospherics/fs_sky.eshader");
    auto fs_cloud = am.get_asset<gfx::shader>("engine:/data/shaders/atmospherics/fs_cloud.eshader");
    auto fs_cloud_shadow = am.get_asset<gfx::shader>("engine:/data/shaders/atmospherics/fs_cloud_shadow.eshader");
    auto fs_cloud_composite = am.get_asset<gfx::shader>("engine:/data/shaders/atmospherics/fs_cloud_composite.eshader");

    atmospheric_program_.cache_uniforms();
    atmospheric_program_.program = std::make_unique<gpu_program>(vs_sky, fs_sky);

    cloud_program_.cache_uniforms();
    cloud_program_.program = std::make_unique<gpu_program>(vs_sky, fs_cloud);

    cloud_shadow_program_.cache_uniforms();
    cloud_shadow_program_.program = std::make_unique<gpu_program>(vs_sky, fs_cloud_shadow);

    cloud_composite_program_.cache_uniforms();
    cloud_composite_program_.program = std::make_unique<gpu_program>(vs_sky, fs_cloud_composite);

    int vertical_count = 32;
    int horizontal_count = 32;
    std::vector<gfx::screen_pos_vertex> vertices(vertical_count * horizontal_count);

    for(int i = 0; i < vertical_count; i++)
    {
        for(int j = 0; j < horizontal_count; j++)
        {
            gfx::screen_pos_vertex& v = vertices[i * vertical_count + j];
            v.x = float(j) / (horizontal_count - 1) * 2.0f - 1.0f;
            v.y = float(i) / (vertical_count - 1) * 2.0f - 1.0f;
        }
    }

    std::vector<uint16_t> indices((vertical_count - 1) * (horizontal_count - 1) * 6);

    int k = 0;
    for(int i = 0; i < vertical_count - 1; i++)
    {
        for(int j = 0; j < horizontal_count - 1; j++)
        {
            indices[k++] = (uint16_t)(j + 0 + horizontal_count * (i + 0));
            indices[k++] = (uint16_t)(j + 1 + horizontal_count * (i + 0));
            indices[k++] = (uint16_t)(j + 0 + horizontal_count * (i + 1));

            indices[k++] = (uint16_t)(j + 1 + horizontal_count * (i + 0));
            indices[k++] = (uint16_t)(j + 1 + horizontal_count * (i + 1));
            indices[k++] = (uint16_t)(j + 0 + horizontal_count * (i + 1));
        }
    }

    vb_ = std::make_unique<gfx::vertex_buffer>(
        bgfx::copy(vertices.data(), sizeof(gfx::screen_pos_vertex) * vertical_count * horizontal_count),
        gfx::screen_pos_vertex::get_layout());
    ib_ = std::make_unique<gfx::index_buffer>(bgfx::copy(indices.data(), sizeof(uint16_t) * k));

    return atmospheric_program_.program->is_valid();
}

namespace
{
constexpr int cloud_mode_volumetric = 2;
// Jitter sequence length uploaded as a float: the golden-ratio fract loses precision past
// ~2^20, and the sequence only needs to cover the accumulation window.
constexpr uint32_t cloud_jitter_period = 1024;
/// The volumetric clouds' temporal state of one render view.
struct cloud_view_state
{
    static constexpr const char* view_key = "CLOUD_VIEW_STATE";

    /// Accumulated frames of the current history; its low bit selects the half this frame writes.
    uint32_t frame_count{0};
    /// Last frame's wrapped wind offset, which the history reprojection differences against this frame's.
    float prev_wind_offset[2]{0.0f, 0.0f};
};
constexpr const char* cloud_tex_keys[2] = {"CLOUD_PING", "CLOUD_PONG"};
constexpr const char* cloud_aux_keys[2] = {"CLOUD_AUX_PING", "CLOUD_AUX_PONG"};
constexpr const char* cloud_fbo_keys[2] = {"CLOUD_FBO_PING", "CLOUD_FBO_PONG"};
constexpr const char* cloud_shadow_tex_key = "CLOUD_SHADOW";
constexpr const char* cloud_shadow_fbo_key = "CLOUD_SHADOW_FBO";
// Cloud shadow map: resolution and world extent in cloud sizes. 16 cloud sizes at 512
// texels is ~600 units per texel at the default size; the sun's penumbra over the layer
// altitude is wider than that, so the shadows are soft at any resolution.
constexpr uint16_t cloud_shadow_resolution = 512;
constexpr float cloud_shadow_extent_sizes = 16.0f;
// Below this sun elevation the shadow map is not rendered (the sun ray through the layer
// is too long to be meaningful and the lighting shader ignores it as well).
constexpr float cloud_shadow_min_sun_elevation = 0.05f;
// clouds.sh CLOUD_PLANET_RADIUS: the planet the layer wraps around.
constexpr float cloud_planet_radius = 6360000.0f;
// Sine of elevation by which every view ray must pass below the ground horizon before the layer counts as out of
// view: the shader's float rounding at planet-scale radii decides rays right at the horizon either way.
constexpr float layer_view_margin = 1.0e-3f;
} // namespace

auto atmospheric_pass_perez::make_cloud_uniforms(const run_params& params,
                                                 const camera& camera,
                                                 float exposition,
                                                 float hour) -> cloud_uniform_block
{
    // Layout shared with clouds.sh / fs_cloud.eshader / fs_sky.eshader / fs_cloud_shadow.eshader.
    cloud_uniform_block uniforms{};
    uniforms.exposition[0] = 0.02f;
    uniforms.exposition[1] = 3.0f;
    uniforms.exposition[2] = exposition;
    uniforms.exposition[3] = hour;
    uniforms.cloud_params[0] = params.cloud_coverage;
    uniforms.cloud_params[1] = params.cloud_base_altitude;
    uniforms.cloud_params[2] = params.cloud_thickness;
    uniforms.cloud_params[3] = params.cloud_density;
    uniforms.cloud_params2[0] = params.cloud_shadow_strength;
    uniforms.cloud_params2[1] = 1.0f / std::max(params.cloud_size, 1.0f);
    uniforms.cloud_params2[2] = params.cloud_softness;
    uniforms.cloud_params2[3] = float(params.cloud_mode);
    uniforms.cloud_params3[0] = params.cloud_detail_erode;
    uniforms.cloud_params3[1] = params.cloud_macro_variation;
    uniforms.cloud_params3[2] = params.cloud_wind_offset.x;
    uniforms.cloud_params3[3] = params.cloud_wind_offset.y;
    uniforms.cloud_params4[0] = params.cloud_time;
    uniforms.cloud_params4[1] = params.cloud_brightness;
    uniforms.cloud_params4[2] = 0.0f;
    uniforms.cloud_params4[3] = 0.0f;
    const auto& cam_pos = camera.get_position();
    uniforms.camera[0] = cam_pos.x;
    uniforms.camera[1] = cam_pos.y;
    uniforms.camera[2] = cam_pos.z;
    uniforms.camera[3] = layer_base_world_y(params, camera);
    return uniforms;
}

auto atmospheric_pass_perez::layer_base_world_y(const run_params& params, const camera& camera) -> float
{
    const float ground_y = params.cloud_world_space_altitude ? 0.0f : camera.get_position().y;
    return ground_y + params.cloud_base_altitude;
}

auto atmospheric_pass_perez::is_layer_in_view(const run_params& params, const camera& camera) -> bool
{
    const float base_y = layer_base_world_y(params, camera);
    const float camera_y = camera.get_position().y;
    if(camera_y >= base_y)
    {
        // Inside or above the layer, rays going down reach it too.
        return true;
    }
    // At height h over the ground reference the planet's horizon dips below the horizontal by
    // asin(sqrt(h * (2R + h)) / (R + h)); a ray below it meets the ground before the layer.
    const float height = std::max(camera_y - (base_y - params.cloud_base_altitude), 0.0f);
    const float horizon_dip_sin =
        std::sqrt(height * (2.0f * cloud_planet_radius + height)) / (cloud_planet_radius + height);
    // The rays below a height form a cap around the nadir, which holds the whole frustum when it holds the
    // four corner rays. The corners are the shader's rays, unprojected from the far plane (any depth gives the
    // direction: the view is camera-relative).
    const math::mat4 inverse_view_proj = glm::inverse(camera.get_view_projection_relative().get_matrix());
    for(const float x : {-1.0f, 1.0f})
    {
        for(const float y : {-1.0f, 1.0f})
        {
            const math::vec4 far_point = inverse_view_proj * math::vec4(x, y, gfx::camera_far_depth, 1.0f);
            const math::vec3 ray = math::normalize(math::vec3(far_point) / far_point.w);
            if(ray.y >= -horizon_dip_sin - layer_view_margin)
            {
                return true;
            }
        }
    }
    return false;
}

auto atmospheric_pass_perez::run_cloud_shadow_pass(const camera& camera,
                                                   gfx::render_view& rview,
                                                   const run_params& params) -> cloud_shadow_result
{
    cloud_shadow_result result;
    // Cloud shadows off, nothing renders or reads the map: the lights take no cloud shadow and the sky irradiance no
    // cloud coverage.
    if(params.cloud_mode == 0 || !params.cloud_shadows || !begin_program(cloud_shadow_program_.program))
    {
        return result;
    }
    const math::vec3 sun_dir = math::normalize(-params.light_direction);
    if(sun_dir.y <= cloud_shadow_min_sun_elevation)
    {
        return result;
    }

    const auto& cam_pos = camera.get_position();
    result.extent = cloud_shadow_extent_sizes * params.cloud_size;
    result.base_world_y = layer_base_world_y(params, camera);
    result.opacity = params.cloud_shadow_opacity;
    result.apply_to_lights = params.cloud_shadows;
    // Centre the map where the sun ray through the camera meets the layer base, snapped to
    // the texel grid so the texels do not swim as the camera moves.
    const float texel = result.extent / float(cloud_shadow_resolution);
    const float to_base = std::max(result.base_world_y - cam_pos.y, 0.0f) / sun_dir.y;
    math::vec2 origin(cam_pos.x + sun_dir.x * to_base, cam_pos.z + sun_dir.z * to_base);
    origin.x = std::floor(origin.x / texel) * texel;
    origin.y = std::floor(origin.y / texel) * texel;
    result.origin = origin;

    constexpr uint64_t flags = BGFX_TEXTURE_RT | BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP;
    const usize32_t size{cloud_shadow_resolution, cloud_shadow_resolution};
    // Mips: the lowest level is the mean transmittance the irradiance bake reads.
    const auto& tex = rview.tex_acquire(
        cloud_shadow_tex_key,
        {.size = size, .format = bgfx::TextureFormat::R8, .flags = flags, .has_mips = true});
    const auto fbo = acquire_frame_buffer(rview, cloud_shadow_fbo_key, {tex});

    irradiance_perez_params perez;
    compute_irradiance_perez_params(params.light_direction, params.turbidity, params.sun_intensity, perez);
    const float hour = hour_of_day(-params.light_direction);
    const cloud_uniform_block uniforms = make_cloud_uniforms(params, camera, perez.exposition, hour);

    gfx::render_pass pass("Atmospherics/Cloud Shadow Map");
    pass.bind(fbo.get());
    pass.set_view_proj(camera.get_view_relative(), camera.get_projection());
    pass.clear(BGFX_CLEAR_COLOR, 0xFFFFFFFF, 0.0f, 0);

    gfx::set_uniform(cloud_shadow_program_.u_sunDirection, perez.sun_direction);
    gfx::set_uniform(cloud_shadow_program_.u_cloudParams, uniforms.cloud_params);
    gfx::set_uniform(cloud_shadow_program_.u_cloudParams2, uniforms.cloud_params2);
    gfx::set_uniform(cloud_shadow_program_.u_cloudParams3, uniforms.cloud_params3);
    gfx::set_uniform(cloud_shadow_program_.u_cloudParams4, uniforms.cloud_params4);
    gfx::set_uniform(cloud_shadow_program_.u_cloudCamera, uniforms.camera);
    float map_params[4] = {origin.x, origin.y, result.extent, 0.0f};
    gfx::set_uniform(cloud_shadow_program_.u_cloudShadowMap, map_params);

    auto& cloud_noise = default_textures::get().cloud_noise();
    if(cloud_noise.base_noise)
    {
        gfx::set_texture(cloud_shadow_program_.s_cloudNoise, 0, cloud_noise.base_noise.get());
    }
    if(cloud_noise.flat_noise)
    {
        gfx::set_texture(cloud_shadow_program_.s_cloudNoise2D, 1, cloud_noise.flat_noise.get());
    }

    bgfx::setScissor(0, 0, cloud_shadow_resolution, cloud_shadow_resolution);
    bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A);
    bgfx::setIndexBuffer(ib_->native_handle());
    bgfx::setVertexBuffer(0, vb_->native_handle());
    bgfx::submit(pass.id, cloud_shadow_program_.program->native_handle());
    bgfx::setState(BGFX_STATE_DEFAULT);
    cloud_shadow_program_.program->end();

    result.map = tex;
    result.valid = true;
    // FNV-1a over the uniforms the map renders from and its placement.
    const auto hash_floats = [](uint64_t hash, const float* values, size_t count)
    {
        for(size_t i = 0; i < count; ++i)
        {
            uint32_t bits = 0;
            std::memcpy(&bits, &values[i], sizeof(bits));
            hash = (hash ^ uint64_t(bits)) * 0x100000001b3ull;
        }
        return hash;
    };
    const float placement[7] = {result.origin.x,
                                result.origin.y,
                                result.extent,
                                result.base_world_y,
                                result.opacity,
                                result.apply_to_lights ? 1.0f : 0.0f,
                                float(cloud_shadow_resolution)};
    uint64_t signature = hash_floats(0xcbf29ce484222325ull, placement, std::size(placement));
    signature = hash_floats(signature, &perez.sun_direction.x, 3);
    signature = hash_floats(signature, &uniforms.exposition[0], sizeof(uniforms) / sizeof(float));
    result.signature = signature;
    return result;
}

void atmospheric_pass_perez::release_cloud_resources(gfx::render_view& rview)
{
    if(!rview.tex_find(cloud_tex_keys[0]))
    {
        return;
    }
    for(int i = 0; i < 2; ++i)
    {
        rview.fbo_remove(cloud_fbo_keys[i]);
        rview.tex_remove(cloud_tex_keys[i]);
        rview.tex_remove(cloud_aux_keys[i]);
    }
    rview.data().get_or_emplace<cloud_view_state>(cloud_view_state::view_key) = {};
}

auto atmospheric_pass_perez::run_cloud_prepass(const camera& camera,
                                               gfx::render_view& rview,
                                               const usize32_t& output_size,
                                               const gfx::texture::ptr& depth,
                                               const irradiance_perez_params& perez,
                                               const cloud_uniform_block& uniforms,
                                               const run_params& params) -> cloud_prepass_result
{
    const auto& view = camera.get_view_relative();
    const auto& proj = camera.get_projection();

    const uint32_t half_w = std::max(1u, output_size.width / 2);
    const uint32_t half_h = std::max(1u, output_size.height / 2);
    const usize32_t half_size{half_w, half_h};

    constexpr uint64_t cloud_tex_flags = BGFX_TEXTURE_RT | BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP;

    auto& state = rview.data().get_or_emplace<cloud_view_state>(cloud_view_state::view_key);
    auto& cloud_frame_count = state.frame_count;

    // The wind offset wraps to the noise tile period; the per-frame advance (unwrapped)
    // drives the history reprojection.
    constexpr float wind_period = float(cloud_noise_textures::tile_period);
    float wind_delta[2] = {0.0f, 0.0f};
    for(int i = 0; i < 2; ++i)
    {
        const float cur = params.cloud_wind_offset[i];
        float delta = cur - state.prev_wind_offset[i];
        if(delta > 0.5f * wind_period)
        {
            delta -= wind_period;
        }
        else if(delta < -0.5f * wind_period)
        {
            delta += wind_period;
        }
        wind_delta[i] = delta;
        state.prev_wind_offset[i] = cur;
    }

    bool recreated = false;
    const auto mark_recreated = [&](const gfx::texture::ptr& /*tex*/)
    {
        recreated = true;
    };
    gfx::texture::ptr cloud_tex[2];
    gfx::texture::ptr cloud_aux[2];
    for(int i = 0; i < 2; ++i)
    {
        cloud_tex[i] = rview.tex_acquire(
            cloud_tex_keys[i],
            {.size = half_size, .format = bgfx::TextureFormat::RGBA16F, .flags = cloud_tex_flags},
            mark_recreated);
        // R = history sample count / max, G = scene distance (km) for the depth-aware composite.
        cloud_aux[i] = rview.tex_acquire(
            cloud_aux_keys[i],
            {.size = half_size, .format = bgfx::TextureFormat::RG16F, .flags = cloud_tex_flags},
            mark_recreated);
    }

    gfx::frame_buffer::ptr cloud_fbo[2];
    for(int i = 0; i < 2; ++i)
    {
        cloud_fbo[i] = acquire_frame_buffer(rview, cloud_fbo_keys[i], {cloud_tex[i], cloud_aux[i]});
    }
    if(recreated)
    {
        cloud_frame_count = 0;
    }

    const uint32_t cur = cloud_frame_count & 1;
    const uint32_t prev = cur ^ 1;

    gfx::render_pass cloud_pass("Atmospherics/Cloud Pre-Pass");
    cloud_pass.bind(cloud_fbo[cur].get());
    cloud_pass.set_view_proj(view, proj);
    cloud_pass.clear(BGFX_CLEAR_COLOR, 0x000000FF, 0.0f, 0);

    gfx::set_uniform(cloud_program_.u_skyLuminanceXYZ, perez.sky_luminance_xyz);
    gfx::set_uniform(cloud_program_.u_skyLuminance, perez.sky_luminance_rgb);
    gfx::set_uniform(cloud_program_.u_sunLuminance, perez.sun_luminance_rgb);
    gfx::set_uniform(cloud_program_.u_sunDirection, perez.sun_direction);
    gfx::set_uniform(cloud_program_.u_parameters, uniforms.exposition);
    gfx::set_uniform(cloud_program_.u_perezCoeff, &perez.perez_coeff[0][0], 5);
    gfx::set_uniform(cloud_program_.u_cloudParams, uniforms.cloud_params);
    gfx::set_uniform(cloud_program_.u_cloudParams2, uniforms.cloud_params2);
    gfx::set_uniform(cloud_program_.u_cloudParams3, uniforms.cloud_params3);
    gfx::set_uniform(cloud_program_.u_cloudParams4, uniforms.cloud_params4);
    gfx::set_uniform(cloud_program_.u_cloudCamera, uniforms.camera);

    // x = jitter index, y = history valid.
    const float history_valid = cloud_frame_count > 0 ? 1.0f : 0.0f;
    float cloud_frame[4] = {float(cloud_frame_count % cloud_jitter_period), history_valid, 0.0f, 0.0f};
    gfx::set_uniform(cloud_program_.u_cloudFrame, cloud_frame);

    // History offset: where a feature seen now sat last frame, relative to the current
    // camera = wind advance in world units + the camera translation since the last frame.
    // Previous matrices come from the ONE promoted TAA pair (unjittered projection - the
    // jittered chain is retired); the sub-pixel alignment only improves the reprojection.
    const float cloud_size = std::max(params.cloud_size, 1.0f);
    const math::vec3 cam_pos = camera.get_position();
    const math::vec3 prev_cam_pos = camera.get_prev_position();
    const math::vec3 cam_delta = cam_pos - prev_cam_pos;
    float history_offset[4] = {wind_delta[0] * cloud_size + cam_delta.x,
                               cam_delta.y,
                               wind_delta[1] * cloud_size + cam_delta.z,
                               0.0f};
    gfx::set_uniform(cloud_program_.u_cloudHistory, history_offset);

    auto prev_vp = camera.get_prev_view_projection_relative_unjittered();
    gfx::set_uniform(cloud_program_.u_prevViewProj, prev_vp.get_matrix());

    // Layout of pre_exposure.sh; the cloud history is corrected from last frame's scale.
    gfx::set_uniform(cloud_program_.u_pre_exposure, params.pre_exposure.to_uniform().data());
    params.pre_exposure.bind();

    auto& cloud_noise = default_textures::get().cloud_noise();
    if(cloud_noise.base_noise)
    {
        gfx::set_texture(cloud_program_.s_cloudNoise, 0, cloud_noise.base_noise.get());
    }
    gfx::set_texture(cloud_program_.s_cloudHistory, 1, cloud_tex[prev].get());
    gfx::set_texture(cloud_program_.s_cloudHistoryAux, 2, cloud_aux[prev].get());
    if(cloud_noise.flat_noise)
    {
        gfx::set_texture(cloud_program_.s_cloudNoise2D, 3, cloud_noise.flat_noise.get());
    }
    if(depth)
    {
        gfx::set_texture(cloud_program_.s_depth, 4, depth);
    }

    irect32_t cloud_rect(0, 0, half_w, half_h);
    bgfx::setScissor(cloud_rect.left, cloud_rect.top, cloud_rect.width(), cloud_rect.height());

    bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A);
    bgfx::setIndexBuffer(ib_->native_handle());
    bgfx::setVertexBuffer(0, vb_->native_handle());
    bgfx::submit(cloud_pass.id, cloud_program_.program->native_handle());

    bgfx::setState(BGFX_STATE_DEFAULT);
    cloud_program_.program->end();

    cloud_frame_count++;
    cloud_prepass_result result;
    result.cloud = cloud_tex[cur];
    result.aux = cloud_aux[cur];
    result.size = half_size;
    return result;
}

void atmospheric_pass_perez::run_cloud_composite(gfx::frame_buffer* surface,
                                                 const camera& camera,
                                                 const usize32_t& output_size,
                                                 const gfx::texture::ptr& depth,
                                                 const cloud_prepass_result& prepass,
                                                 bool is_layer_beyond_geometry)
{
    if(!prepass.cloud || !prepass.aux || !begin_program(cloud_composite_program_.program))
    {
        return;
    }
    gfx::render_pass pass("Atmospherics/Cloud Composite");
    pass.bind(surface);
    pass.set_view_proj(camera.get_view_relative(), camera.get_projection());

    const float composite[4] = {1.0f / float(prepass.size.width),
                                1.0f / float(prepass.size.height),
                                float(prepass.size.width),
                                float(prepass.size.height)};
    gfx::set_uniform(cloud_composite_program_.u_cloudComposite, composite);
    const float composite_params[4] = {is_layer_beyond_geometry ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f};
    gfx::set_uniform(cloud_composite_program_.u_cloudCompositeParams, composite_params);
    gfx::set_texture(cloud_composite_program_.s_cloudTex, 0, prepass.cloud);
    gfx::set_texture(cloud_composite_program_.s_cloudAux, 1, prepass.aux);
    if(depth)
    {
        gfx::set_texture(cloud_composite_program_.s_depth, 2, depth);
    }

    irect32_t rect(0, 0, irect32_t::value_type(output_size.width), irect32_t::value_type(output_size.height));
    bgfx::setScissor(rect.left, rect.top, rect.width(), rect.height());
    // Premultiplied: frame = cloud.rgb + frame * cloud.transmittance.
    bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_BLEND_FUNC(BGFX_STATE_BLEND_ONE, BGFX_STATE_BLEND_SRC_ALPHA));
    bgfx::setIndexBuffer(ib_->native_handle());
    bgfx::setVertexBuffer(0, vb_->native_handle());
    bgfx::submit(pass.id, cloud_composite_program_.program->native_handle());
    bgfx::setState(BGFX_STATE_DEFAULT);
    cloud_composite_program_.program->end();
}

void atmospheric_pass_perez::run(gfx::frame_buffer::ptr input,
                                 gfx::frame_buffer::ptr composite_target,
                                 const camera& camera,
                                 gfx::render_view& rview,
                                 const run_params& params)
{
    const auto& view = camera.get_view_relative();
    const auto& proj = camera.get_projection();

    const auto surface = input.get();
    const auto output_size = surface->get_size();

    irradiance_perez_params perez;
    compute_irradiance_perez_params(params.light_direction, params.turbidity, params.sun_intensity, perez);
    // The visible sky and the clouds are scene lighting: written with the view's pre-exposure.
    perez.exposition *= params.sky_brightness * params.pre_exposure.value;

    const float hour = hour_of_day(-params.light_direction);
    const cloud_uniform_block uniforms = make_cloud_uniforms(params, camera, perez.exposition, hour);

    // === Pass 1: cloud pre-pass at half resolution with temporal accumulation ===
    // The input frame buffer carries the scene depth as its second attachment.
    const gfx::texture::ptr depth = surface->get_attachment_count() > 1 ? surface->get_texture(1) : gfx::texture::ptr{};
    cloud_prepass_result prepass;
    const bool volumetric = params.cloud_mode == cloud_mode_volumetric;
    if(volumetric && begin_program(cloud_program_.program))
    {
        if(is_layer_in_view(params, camera))
        {
            prepass = run_cloud_prepass(camera, rview, output_size, depth, perez, uniforms, params);
        }
        else
        {
            // Without a pre-pass the composite is skipped too. The history stops describing the previous frame, so
            // the next pre-pass starts a new one; the render view frees the idle targets.
            rview.data().get_or_emplace<cloud_view_state>(cloud_view_state::view_key).frame_count = 0;
        }
    }
    else
    {
        release_cloud_resources(rview);
    }

    // === Pass 2: sky pass (full resolution, composites the half-res clouds) ===
    gfx::render_pass pass("Atmospherics/Sky Pass");
    pass.bind(surface);
    pass.set_view_proj(view, proj);

    if(atmospheric_program_.program->begin())
    {
        gfx::set_uniform(atmospheric_program_.u_sunLuminance, perez.sun_luminance_rgb);
        gfx::set_uniform(atmospheric_program_.u_skyLuminanceXYZ, perez.sky_luminance_xyz);
        gfx::set_uniform(atmospheric_program_.u_skyLuminance, perez.sky_luminance_rgb);
        gfx::set_uniform(atmospheric_program_.u_sunDirection, perez.sun_direction);
        gfx::set_uniform(atmospheric_program_.u_parameters, uniforms.exposition);
        gfx::set_uniform(atmospheric_program_.u_perezCoeff, &perez.perez_coeff[0][0], 5);
        gfx::set_uniform(atmospheric_program_.u_cloudParams, uniforms.cloud_params);
        gfx::set_uniform(atmospheric_program_.u_cloudParams2, uniforms.cloud_params2);
        gfx::set_uniform(atmospheric_program_.u_cloudParams3, uniforms.cloud_params3);
        gfx::set_uniform(atmospheric_program_.u_cloudParams4, uniforms.cloud_params4);
        gfx::set_uniform(atmospheric_program_.u_cloudCamera, uniforms.camera);

        // Layout of pre_exposure.sh (the dome's constant terms take the value from here).
        gfx::set_uniform(atmospheric_program_.u_pre_exposure, params.pre_exposure.to_uniform().data());
        params.pre_exposure.bind();

        auto& cloud_noise = default_textures::get().cloud_noise();
        if(cloud_noise.flat_noise)
        {
            gfx::set_texture(atmospheric_program_.s_cloudNoise2D, 1, cloud_noise.flat_noise.get());
        }

        irect32_t rect(0, 0, irect32_t::value_type(output_size.width), irect32_t::value_type(output_size.height));
        bgfx::setScissor(rect.left, rect.top, rect.width(), rect.height());

        bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_DEPTH_TEST_EQUAL);
        bgfx::setIndexBuffer(ib_->native_handle());
        bgfx::setVertexBuffer(0, vb_->native_handle());
        bgfx::submit(pass.id, atmospheric_program_.program->native_handle());

        bgfx::setState(BGFX_STATE_DEFAULT);
        atmospheric_program_.program->end();
    }

    // === Pass 3: volumetric composite over the whole frame (sky and geometry) ===
    if(volumetric)
    {
        // Below the layer by more than the far clip, no pixel of geometry has a cloud in front of it.
        const bool is_layer_beyond_geometry =
            layer_base_world_y(params, camera) - camera.get_position().y > camera.get_far_clip();
        run_cloud_composite(composite_target.get(), camera, output_size, depth, prepass, is_layer_beyond_geometry);
    }

    bgfx::discard();
}

auto compute_perez_exposition(float sun_altitude) -> float
{
    const float altitude_factor =
        bx::lerp(perez_horizon_dim, 1.0f, bx::clamp(bx::abs(sun_altitude), 0.0f, 1.0f));
    return perez_luminance_to_engine * altitude_factor;
}

auto compute_perez_sun_weight(float sun_altitude) -> float
{
    const float x = bx::clamp(sun_altitude / perez_sun_weight_altitude, 0.0f, 1.0f);
    return x * x * (3.0f - 2.0f * x);
}

namespace
{
/// cs_irradiance_sh.eshader num_samples: the bake's fixed Hammersley set.
constexpr int PEREZ_BAKE_SAMPLES = 64;
/// Below this the luminance tables have collapsed (night); a solved exposition would only
/// amplify their residual, so the fixed conversion takes over.
constexpr float PEREZ_MIN_UNIT_IRRADIANCE = 1e-3f;

auto radical_inverse_vdc(uint32_t bits) -> float
{
    bits = (bits << 16u) | (bits >> 16u);
    bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
    bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
    bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
    bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
    return float(bits) * 2.3283064365386963e-10f;
}

/// The shader's Perez() for one channel.
auto perez_channel(float a, float b, float c, float d, float e, float costeta, float cosgamma) -> float
{
    const float inv_costeta = 1.0f / std::max(costeta, 0.01f);
    return (1.0f + a * std::exp(b * inv_costeta)) *
           (1.0f + c * std::exp(d * std::acos(cosgamma)) + e * cosgamma * cosgamma);
}

/**
 * @brief Hands @p visit each of the bake's PEREZ_BAKE_SAMPLES hemisphere directions (cs_irradiance_sh.eshader's
 *        Hammersley set) with the luminance of @p perez's sky along it at unit exposition: sky_radiance.sh's
 *        sample_perez_sky, whose saturation boost keeps the luminance.
 */
template<typename Visit>
void for_each_perez_bake_sample(const irradiance_perez_params& perez, Visit&& visit)
{
    // The shader's chain, per channel of the xyY coefficients (perez_coeff[row][channel]).
    const float* A = perez.perez_coeff[0];
    const float* B = perez.perez_coeff[1];
    const float* C = perez.perez_coeff[2];
    const float* D = perez.perez_coeff[3];
    const float* E = perez.perez_coeff[4];
    const math::vec3 sun_dir = math::normalize(perez.sun_direction);
    const float cosgammas = std::clamp(sun_dir.y, -0.9999f, 0.9999f);
    float p0_inv[3];
    for(int c = 0; c < 3; ++c)
    {
        p0_inv[c] = 1.0f / std::max(perez_channel(A[c], B[c], C[c], D[c], E[c], 1.0f, cosgammas), 0.0001f);
    }
    const math::vec3& xyz = perez.sky_luminance_xyz;
    const float denom = std::max(xyz.x + xyz.y + xyz.z, 0.0001f);
    const float sky_xyY[3] = {xyz.x / denom, xyz.y / denom, xyz.y};
    for(int i = 0; i < PEREZ_BAKE_SAMPLES; ++i)
    {
        const float e_x = float(i) / float(PEREZ_BAKE_SAMPLES);
        const float e_y = radical_inverse_vdc(uint32_t(i));
        const float phi = 2.0f * math::pi<float>() * e_x;
        const float cos_theta = 1.0f - e_y;
        const float sin_theta = std::sqrt(std::max(0.0f, 1.0f - cos_theta * cos_theta));
        const math::vec3 dir(sin_theta * std::cos(phi), cos_theta, sin_theta * std::sin(phi));
        const float costeta = std::max(dir.y, 0.01f);
        const float cosgamma = std::clamp(math::dot(dir, sun_dir), -0.9999f, 0.9999f);
        float Yp[3];
        for(int c = 0; c < 3; ++c)
        {
            Yp[c] = sky_xyY[c] * perez_channel(A[c], B[c], C[c], D[c], E[c], costeta, cosgamma) * p0_inv[c];
        }
        const float yp_y = std::max(Yp[1], 0.0001f);
        const float X = Yp[0] * Yp[2] / yp_y;
        const float Y = Yp[2];
        const float Z = (1.0f - Yp[0] - Yp[1]) * Yp[2] / yp_y;
        // irradiance_convertXYZ2RGB, clamped at zero per channel like the shader; the
        // shader's saturation boost preserves this luma and so does not appear.
        const float r = std::max(3.2404542f * X - 1.5371385f * Y - 0.4985314f * Z, 0.0f);
        const float g = std::max(-0.9692660f * X + 1.8760108f * Y + 0.0415560f * Z, 0.0f);
        const float b = std::max(0.0556434f * X - 0.2040259f * Y + 1.0572252f * Z, 0.0f);
        visit(dir, 0.2126f * r + 0.7152f * g + 0.0722f * b);
    }
}
} // namespace

auto compute_perez_horizontal_irradiance(const irradiance_perez_params& perez) -> float
{
    // Only the SH bands that survive at the zenith: Y00, Y1(y), Y2(3z^2 - 1), Y2(x^2 - y^2).
    float sh0 = 0.0f;
    float sh1 = 0.0f;
    float sh7 = 0.0f;
    float sh8 = 0.0f;
    const float d_omega = 2.0f * math::pi<float>() / float(PEREZ_BAKE_SAMPLES);
    for_each_perez_bake_sample(perez,
                               [&](const math::vec3& dir, float luma)
                               {
                                   sh0 += luma * 0.282095f * d_omega;
                                   sh1 += luma * 0.488603f * dir.y * d_omega;
                                   sh7 += luma * 0.315392f * (3.0f * dir.z * dir.z - 1.0f) * d_omega;
                                   sh8 += luma * 0.546274f * (dir.x - dir.y) * (dir.x + dir.y) * d_omega;
                               });
    // eval_irradiance_sh at N = (0, 1, 0): lobes A0, A1 * y, A2 * (3z^2 - 1) = -A2, A2 * (x^2 - y^2) = -A2.
    const float A0 = math::pi<float>();
    const float A1 = 2.0f * math::pi<float>() / 3.0f;
    const float A2 = math::pi<float>() * 0.25f;
    const float irradiance = A0 * 0.282095f * sh0 + A1 * 0.488603f * sh1 - A2 * 0.315392f * sh7 - A2 * 0.546274f * sh8;
    return std::max(irradiance, 0.0f);
}

auto compute_perez_mean_luminance(const irradiance_perez_params& perez) -> float
{
    float sum = 0.0f;
    for_each_perez_bake_sample(perez,
                               [&sum](const math::vec3& /*dir*/, float luma)
                               {
                                   sum += luma;
                               });
    return sum / float(PEREZ_BAKE_SAMPLES);
}

void compute_perez_luminance(const math::vec3& light_direction,
                             math::vec3& out_sky_luminance_rgb,
                             math::vec3& out_sun_luminance_rgb)
{
    auto hour = hour_of_day(-light_direction);
    dynamic_value_controller sun_luminance_dc(sunLuminanceXYZTable);
    dynamic_value_controller sky_luminance_dc(skyLuminanceXYZTable);
    auto sunLuminanceXYZ = sun_luminance_dc.get_value(hour);
    auto sunLuminanceRGB = xyzToRgb(sunLuminanceXYZ);
    out_sun_luminance_rgb = math::vec3(sunLuminanceRGB.x, sunLuminanceRGB.y, sunLuminanceRGB.z);
    auto skyLuminanceXYZ = sky_luminance_dc.get_value(hour);
    auto skyLuminanceRGB = xyzToRgb(skyLuminanceXYZ);
    out_sky_luminance_rgb = math::vec3(skyLuminanceRGB.x, skyLuminanceRGB.y, skyLuminanceRGB.z);
}

void compute_irradiance_perez_params(const math::vec3& light_direction,
                                     float turbidity,
                                     float sun_intensity,
                                     irradiance_perez_params& out)
{
    math::vec3 sun_dir(-light_direction.x, -light_direction.y, -light_direction.z);
    sun_dir = math::normalize(sun_dir);

    auto hour = hour_of_day(-light_direction);
    dynamic_value_controller sun_luminance_dc(sunLuminanceXYZTable);
    dynamic_value_controller sky_luminance_dc(skyLuminanceXYZTable);
    auto sunLuminanceXYZ = sun_luminance_dc.get_value(hour);
    auto sunLuminanceRGB = xyzToRgb(sunLuminanceXYZ);
    out.sun_luminance_rgb = math::vec3(sunLuminanceRGB.x, sunLuminanceRGB.y, sunLuminanceRGB.z);

    auto skyLuminanceXYZ = sky_luminance_dc.get_value(hour);
    out.sky_luminance_xyz =
        math::vec3(skyLuminanceXYZ.x, skyLuminanceXYZ.y, skyLuminanceXYZ.z);
    auto skyLuminanceRGB = xyzToRgb(skyLuminanceXYZ);
    out.sky_luminance_rgb = math::vec3(skyLuminanceRGB.x, skyLuminanceRGB.y, skyLuminanceRGB.z);

    out.sun_direction = sun_dir;

    compute_perez_coeff(turbidity, &out.perez_coeff[0][0]);
    out.horizontal_irradiance_unit = compute_perez_horizontal_irradiance(out);

    // The one shared Perez -> engine conversion (see perez_luminance.h): the sky dome,
    // the irradiance bake and the flat ambient all inherit this value, so their ratios
    // cannot drift apart. SUN-RELATIVE when a directional light exists: the exposition that
    // puts the bake's horizontal irradiance at the atmosphere's sky-to-sun ratio for this sun
    // elevation (compute_atmosphere_sky_to_sun_ratio) x the sun's luminous intensity, faded into the fixed conversion through the ambient's own day/night ramp -
    // at the horizon the luminance tables collapse and a solved exposition would amplify
    // their residual into a night-time sky.
    const float fixed_exposition = compute_perez_exposition(sun_dir.y);
    out.exposition = fixed_exposition;
    out.sun_relative = false;
    if(sun_intensity > 0.0f && out.horizontal_irradiance_unit > PEREZ_MIN_UNIT_IRRADIANCE)
    {
        const float solved = compute_atmosphere_sky_to_sun_ratio(sun_dir.y) * sun_intensity / out.horizontal_irradiance_unit;
        out.exposition = bx::lerp(fixed_exposition, solved, compute_perez_sun_weight(sun_dir.y));
        out.sun_relative = true;
    }
}

} // namespace unravel
