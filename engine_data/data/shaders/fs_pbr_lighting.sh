#ifndef __PBRLIGHTING_SH__
#define __PBRLIGHTING_SH__

#include "common.sh"
#include "lighting.sh"
// Spot and point lights with depth-compared shadows read their maps from the shared shadow atlas; VSM and ESM maps
// (moments, blurred) and the cascades keep textures of their own.
#if (SM_SPOT || SM_OMNI) && !SM_VSM && !SM_ESM
#define SM_ATLAS 1
#endif
#include "shadowmaps/common_shadow.sh"
#include "tracing/rt_screen.sh"

SAMPLER2D(s_tex0, 0);
SAMPLER2D(s_tex1, 1);
SAMPLER2D(s_tex2, 2);
SAMPLER2D(s_tex3, 3);
SAMPLER2D(s_tex4, 4);

uniform vec4 u_light_position;
uniform vec4 u_light_direction;
uniform vec4 u_light_color_intensity;
uniform vec4 u_light_data;
/// Point and spot lights' emitter (light::source_radius / source_length): xyz = the tube's axis
/// scaled by its length (world units), w = the sphere radius.
uniform vec4 u_light_source;
/// Contact shadows: x = minimum occluder thickness (world units), y = max distance (0 = off),
/// z = opacity, w = temporal frame index for the dither (0 when no TAA integrates it).
uniform vec4 u_contact_shadow;
/// The camera as an offset from the view origin (view_origin.sh). Every position these passes read is one: the
/// pixels', the lights', the probes' and those the shadow matrices take.
uniform vec4 u_camera_position;
/// The inverse of the camera-relative view-projection (the view without its translation): a pixel's offset from the
/// camera rebuilt through it keeps its precision anywhere in the world.
uniform mat4 u_invViewProjRelative;

#if DIRECTIONAL_LIGHT
SAMPLER2D(s_cloudShadow, 11);
#include "cloud_shadow.sh"
#endif

// The directional light programs read the terrains' sun shadow map; the indirect ones, which define DIRECTIONAL_LIGHT
// too, keep their traced reflections on its stage.
#if DIRECTIONAL_LIGHT && !PBR_INDIRECT
#define PBR_TERRAIN_SUN_SHADOW 1
// On the stage the indirect programs' traced reflections take: the direct ones bind none there. Zeros in its rows for
// every light but the scene's sun (deferred::submit_light).
SAMPLER2D(s_terrain_sun_shadow, 5);
#include "terrain_sun_shadow.sh"
/// 1 when the light's cascades hold the terrains (a camera's), 0 when they hold none (a probe capture's): the map then
/// counts their ground at any distance.
#define u_sun_cascades_hold_terrains u_light_data.x
/// The least share of the shadow distance from which the map's shadow of the nearer ground comes in
/// (CalculateShadowTerms): with fewer cascades the last one starts close to the camera, where its texels still hold a
/// tree's shadow.
#define PBR_TERRAIN_NEAR_GROUND_START 0.5
#else
#define PBR_TERRAIN_SUN_SHADOW 0
#endif

// 0 in the "_no_contact" light programs, which deferred::get_light_program picks for a light without contact
// shadows: a ray march behind a uniform branch still holds its registers on every pixel, and the light passes are
// register bound on mobile GPUs.
#ifndef PBR_CONTACT_SHADOWS
#define PBR_CONTACT_SHADOWS 1
#endif

// 0 in the "_no_subsurface" programs, which the pipeline picks when the run's limits leave subsurface out
// (feature_limits::subsurface) and its G-buffer holds every subsurface colour black (deferred::run_g_buffer_pass): the
// subsurface attachment is not read, and with its colour black the transmittance and the subsurface shading compile out.
#ifndef PBR_SUBSURFACE
#define PBR_SUBSURFACE 1
#endif

/// The G-buffer's subsurface attachment at @p texel; black where the program leaves it unread (PBR_SUBSURFACE 0), as the
/// G-buffer holds it then. The opacity only counts under a subsurface colour.
GBufferDataSubsurface DecodeLightingSubsurfaceTexel(ivec2 texel)
{
#if PBR_SUBSURFACE
    return DecodeGBufferSubsurfaceTexel(texel, s_tex3);
#else
    GBufferDataSubsurface subsurface;
    subsurface.subsurface_color = vec3_splat(0.0);
    subsurface.subsurface_opacity = 0.0;
    subsurface.foliage = 0.0;
    return subsurface;
#endif
}

#if PBR_INDIRECT
// 0 in the programs for a view without screen-space AO, a GI or SSIL estimate and traced reflections: their
// samplers hold the default textures then (deferred::run_indirect_lighting_pass), and pbr_indirect is written for the
// values those hold, without their fetches and the choices they drive.
#ifndef PBR_INDIRECT_SCREEN_INPUTS
#define PBR_INDIRECT_SCREEN_INPUTS 1
#endif
// RBUFFER (the traced reflections) and the BRDF LUT; the direct light programs bind neither.
SAMPLER2D(s_tex5, 5);
SAMPLER2D(s_tex6, 6);
SAMPLER2D(s_irradiance, 7);
SAMPLER2D(s_ssil, 8);
// Screen-space AO (GTAO, or ASSAO when GTAO is off): a = visibility; rgb = GTAO bent
// normal * 0.5 + 0.5.
SAMPLER2D(s_screen_ao, 9);
#if PROBE_LAYER_INLINE
// The view's only reflection probe, a sphere probe, sampled here in place of the layer the probe
// pass would have drawn (deferred::run_reflection_probe_pass): u_probe_sphere = its position and
// influence radius; u_probe_sample = x the cubemap's mip count, y its intensity in the buffers'
// pre-exposed space, z 1 when the mips hold the prefiltered lobes, w the source validity;
// u_probe_capture_offset = from its position to the point the cubemap was captured from, world axes.
SAMPLERCUBE(s_probe_cube, 10);
uniform vec4 u_probe_sphere;
uniform vec4 u_probe_sample;
uniform vec4 u_probe_capture_offset;
#include "reflection_probe/sphere_probe.sh"
#else
// The untraced reflection layer (u_probe_layer_params): PBUFFER (probes, sky), or the GI's rough
// specular history where the GI's reflections own the view. s_tex5 is RBUFFER, the traced
// layers (ComposeIndirectSpecular).
SAMPLER2D(s_probe_layer, 10);
#endif
// The GTSO specular occlusion table (specular_occlusion_lut). Stage 11 is the directional
// light's cloud shadow sampler.
SAMPLER3D(s_specular_occlusion, 12);
// The GPU's share of the pre-exposure (deferred::run_indirect_lighting_pass binds it here).
#define PRE_EXPOSURE_STAGE 13
#include "pre_exposure.sh"
#else
// The GPU's share of the pre-exposure, at the stage s_tex6 holds in the indirect programs.
#define PRE_EXPOSURE_STAGE 6
#include "pre_exposure.sh"
SAMPLER2D(s_shadowMap0, 7);
SAMPLER2D(s_shadowMap1, 8);
SAMPLER2D(s_shadowMap2, 9);
SAMPLER2D(s_shadowMap3, 10);
#if SM_PCF_COMPARE
// The maps' depth attachments for the PCF comparisons (after the cloud shadow at 11); the stored
// depth maps above stay bound for the subsurface transmittance, which needs the depth itself.
SAMPLER2DSHADOW(s_shadowDepth0, 12);
SAMPLER2DSHADOW(s_shadowDepth1, 13);
SAMPLER2DSHADOW(s_shadowDepth2, 14);
SAMPLER2DSHADOW(s_shadowDepth3, 15);
#endif
#endif

// The comparison sampler travels next to the stored-depth sampler where PCF compares.
#if SM_PCF_COMPARE
#define SHADOW_COMPARE_PARAM , sampler2DShadow _compareSampler
#define SHADOW_COMPARE_ARG(_sampler) , _sampler
#else
#define SHADOW_COMPARE_PARAM
#define SHADOW_COMPARE_ARG(_sampler)
#endif

// Screen-space AO: x = intensity, y = bent normal strength (0 without GTAO), z = multi-bounce
// of the screen term (0/1), w = 1 when the texture carries a bent normal (GTAO).
uniform vec4 u_screen_ao;
#define u_screen_ao_intensity       u_screen_ao.x
#define u_screen_ao_bent_strength   u_screen_ao.y
#define u_screen_ao_multi_bounce    u_screen_ao.z
#define u_screen_ao_has_bent_normal u_screen_ao.w
// x = indirect diffuse bound (0/1): 1 when a real GI resolve / SSIL texture feeds s_ssil, 0
// when the transparent fallback does. The shader cannot derive it: an absent system and a
// pixel the GI resolved nothing for both read (0,0,0,0). y = 1 when that source is SSIL, which
// traced the screen-space visibility per pixel; 0 for the GI resolve, which resolves it only
// at its probe lattice. z = cap of the albedo the multi-bounce fit uses (the GI's short-range AO),
// 0 = uncapped. w = the GI resolve's scale (the GI intensity): the resolve is the gather's
// history, E/pi before the intensity, and serves every geometry pixel.
uniform vec4 u_indirect_params;
// What s_probe_layer holds: x = 1 for the GI's rough specular history (GI_ROUGH_SPECULAR), y = its
// scale (the GI intensity), z = 1 when that history exists (without it the environment fills the
// layer); x = 0 for PBUFFER as the probe pass drew it.
uniform vec4 u_probe_layer_params;
/// The SSIL alpha above which a pixel counts as SERVED by it (pbr_indirect): served pixels read
/// 0.996-1.0, unserved ones 0, and the bilateral upsample leaves fractions only along sky
/// silhouettes - the midpoint splits them by their majority neighbour.
#define PBR_GI_SERVED_ALPHA 0.5
/// The share of the screen-space AO the GI resolve takes on a pixel with a subsurface colour: light scattered
/// through the material reaches what the screen-space occluders block.
#define PBR_SUBSURFACE_SCREEN_AO_STRENGTH 0.7
uniform vec4 u_params0;
uniform vec4 u_params1;
// u_params2 (coverage, texel size, the last cascade's fade start) is declared by shadowmaps/common_shadow.sh.

uniform vec4 u_smSamplingParams;
uniform vec4 u_csmFarDistances;
/// The product with (a receiver's offset from the view origin, 1) is the receiver's depth in the view of the camera the
/// cascades are placed around, which u_csmFarDistances is measured in. It is this view's own camera unless the view is
/// culled for another one.
uniform vec4 u_csmDepthRow;
/// x = slope-scaled bias in texels per unit slope, y = d(stored depth)/d(world depth) for ortho
/// and linear maps, z = the same numerator for perspective 1/z maps (divided by w^2 here),
/// w = z for the vertical tetrahedron faces of a stencil-packed point light.
uniform vec4 u_shadowBiasParams;
/// World size of one texel per cascade (directional lights).
uniform vec4 u_csmTexelWorld;
/// Spot / point: x = texel world size per unit distance along the light axis,
/// y / z = map width / height per unit distance.
uniform vec4 u_perspTexelParams;
/// World-space unit vectors along +u / +v of the map (zero for point lights, whose tetrahedron
/// faces take the receiver plane from the face matrix, see omniPlaneGradient).
uniform vec4 u_shadowAxisU;
uniform vec4 u_shadowAxisV;

#if SM_OMNI
uniform vec4 u_tetraNormalGreen;
uniform vec4 u_tetraNormalYellow;
uniform vec4 u_tetraNormalBlue;
uniform vec4 u_tetraNormalRed;
#endif


uniform mat4 u_lightMtx;
uniform mat4 u_shadowMapMtx0;
uniform mat4 u_shadowMapMtx1;
uniform mat4 u_shadowMapMtx2;
uniform mat4 u_shadowMapMtx3;

// The share of the light its shadows take away (the light's Shadow Strength).
#define u_shadowStrength u_params0.z
#define u_numSplits   u_params0.w

#define u_shadowMapBias   u_params1.x
#define u_shadowMapOffset u_params1.y
#define u_shadowMapParam0 u_params1.z
#define u_shadowMapParam1 u_params1.w

#define u_shadowMapShowCoverage u_params2.y
// Share of the shadow distance where the last cascade starts to fade to unshadowed (the light's Last Border).
#define u_shadowCascadeFadeStart u_params2.w



// Pcf
#define u_shadowMapPcfMode     u_shadowMapParam0
#define u_shadowMapNoiseAmount u_shadowMapParam1

// Vsm
#define u_shadowMapMinVariance     u_shadowMapParam0
#define u_shadowMapDepthMultiplier u_shadowMapParam1

// Esm
#define u_shadowMapHardness        u_shadowMapParam0
#define u_shadowMapDepthMultiplier u_shadowMapParam1
#define u_shadowSlopeBias u_shadowBiasParams.x

// NdotL-scaled normal offset: returns the scale factor for the normal offset.
// Zero when the surface faces the light (preserving ground contact),
// maximum at grazing angles (preventing acne). Uses sin(lightAngle).
float calculateNormalOffsetScale(float _NdotL)
{
    return sqrt(1.0 - _NdotL * _NdotL);
}

// Bias model, all on the receiver side and all in shadow-map texels of the map that answers
// (the world size of one texel of the sampled cascade, or of the map at the receiver's
// distance for spot and point lights), so one set of values holds at every cascade, distance
// and resolution:
//   constant       u_shadowMapBias   * texel               along the light
//   slope-scaled   u_shadowSlopeBias * texel * tan(theta)  along the light, tan clamped
//   normal offset  u_shadowMapOffset * texel * sin(theta)  along the normal, before projecting
//   receiver plane every filter tap is compared against the receiver's own plane at that tap
// theta = angle between the surface normal and the light. Receiver-plane depth bias from
// ddx/ddy of the shadow coords is not usable here: deferred lighting runs as a fullscreen pass
// and derivatives are across unrelated screen neighbors; the plane comes from the G-buffer
// normal instead. The constant and slope terms only have to cover the sub-texel rasterization
// error; the plane term makes the kernel exact on planar receivers at any radius.
#define SHADOW_MAX_SLOPE 8.0
// Receiver position precision: relative probe step for the depth-buffer finite difference,
// the float32 relative ulp, and the ulps of margin granted.
#define SHADOW_DEPTH_PROBE_STEP 1.0e-6
#define SHADOW_DEPTH_FLOAT_ULP 1.2e-7
#define SHADOW_DEPTH_ULPS 2.0

struct ShadowReceiver
{
    float sinT;      // sin(theta): normal offset scale
    float tanT;      // tan(theta), clamped: slope bias scale
    float invNdotL;  // 1 / NdotL, clamped: receiver-plane gradient scale
    float nU;        // N . map axis u
    float nV;        // N . map axis v
    float positionError; // receiver position uncertainty along its normal, world units (GLSL reserves 'precision')
};

// precisionNormal: how far the reconstructed receiver position can be off along its normal
// (the depth-buffer quantization projected on N, see pbr_light). A plane compare only feels
// that component, amplified by 1 / NdotL like every depth term.
ShadowReceiver makeShadowReceiver(vec3 N, vec3 L, float precisionNormal)
{
    ShadowReceiver r;
    float NdotL = saturate(dot(N, L));
    r.sinT = calculateNormalOffsetScale(NdotL);
    r.invNdotL = 1.0 / max(NdotL, 1.0 / SHADOW_MAX_SLOPE);
    r.tanT = min(r.sinT * r.invNdotL, SHADOW_MAX_SLOPE);
    r.nU = dot(N, u_shadowAxisU.xyz);
    r.nV = dot(N, u_shadowAxisV.xyz);
    r.positionError = precisionNormal;
    return r;
}

// Constant + slope bias (texels) plus the position-precision term (world), in stored depth;
// depthScale = d(stored depth)/d(world depth). The precision term is what lets a receiver far
// from the camera sample a near cascade's fine map (the smallest crop that contains it) without
// acne: it does not depend on the texel, only on how well the receiver itself is known.
float shadowDepthBias(ShadowReceiver r, float texelWorld, float depthScale)
{
    return ((u_shadowMapBias + u_shadowSlopeBias * r.tanT) * texelWorld + r.positionError * r.invNdotL) * depthScale;
}

// Change of stored depth per unit of map UV along the receiver plane; mapExtent = world size
// of the map along u and v at the receiver. A tap displaced by t on the plane sits
// (N . t) / (N . L) farther from the light.
vec2 shadowPlaneGradient(ShadowReceiver r, vec2 mapExtent, float depthScale)
{
    return vec2(r.nU, r.nV) * mapExtent * (r.invNdotL * depthScale);
}

#if SM_OMNI
// A tetrahedron face spans about 152 x 128 degrees and most receivers sit far off its axis, where
// the spot light's on-axis plane term (map axes x extent / N.L) is off by up to 1 / cos(76 deg).
// Point lights derive the receiver plane from the face's own transform instead: the change of map
// UV and stored depth along a world direction.

// Clip-space change of the face projection for a world-space direction.
vec4 omniFaceDelta(mat4 faceMtx, vec3 dir)
{
    return mul(faceMtx, mul(u_lightMtx, vec4(dir, 0.0)));
}

// Map UV change at faceClip for the clip-space change faceDelta.
vec2 omniUvDelta(vec4 faceClip, vec4 faceDelta)
{
    return (faceDelta.xy - faceClip.xy * (faceDelta.w / faceClip.w)) / faceClip.w;
}

// Change of stored depth per unit of map UV along the receiver plane (normal N): exact for 1/z
// depth, which is linear in UV over a plane, first order for linear depth. maxGrad caps it where
// the plane turns edge-on to the light.
vec2 omniPlaneGradient(mat4 faceMtx, vec4 faceClip, vec3 N, float maxGrad)
{
    vec3 helper = abs(N.y) < 0.9 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
    vec3 tangent0 = normalize(cross(N, helper));
    vec3 tangent1 = cross(N, tangent0);
    vec4 d0 = omniFaceDelta(faceMtx, tangent0);
    vec4 d1 = omniFaceDelta(faceMtx, tangent1);
    vec2 uv0 = omniUvDelta(faceClip, d0);
    vec2 uv1 = omniUvDelta(faceClip, d1);
#if SM_LINEAR
    vec2 depthDelta = vec2(d0.z, d1.z);
#else
    float depth = faceClip.z / faceClip.w;
    vec2 depthDelta = vec2(d0.z - depth * d0.w, d1.z - depth * d1.w) / faceClip.w;
#endif
    // The gradient g maps a UV step to a depth step on the plane: solve J^T g = depthDelta with
    // J = [uv0 uv1] (UV change per unit step along the two tangents).
    float det = uv0.x * uv1.y - uv1.x * uv0.y;
    det = (det < 0.0 ? -1.0 : 1.0) * max(abs(det), 1e-12);
    vec2 grad = vec2(uv1.y * depthDelta.x - uv0.y * depthDelta.y,
                     uv0.x * depthDelta.y - uv1.x * depthDelta.x) / det;
    float gradLength = length(grad);
    return gradLength > maxGrad ? grad * (maxGrad / gradLength) : grad;
}
#endif

float computeVisibility(sampler2D _sampler SHADOW_COMPARE_PARAM
                      , vec4 _shadowCoord
                      , float _bias
                      , vec2 _planeGrad
                      , vec4 _samplingParams
                      , vec2 _texelSize
                      , float _depthMultiplier
                      , float _minVariance
                      , float _hardness
                      , vec2 _fragCoord
                      , float _cascadeScale
                      )
{
    float visibility = 1.0f;
    float minRadiusUV = SHADOW_MIN_FILTER_RADIUS_TEXELS * u_shadowMapTexelSize;

#if SM_LINEAR
    vec4 shadowcoord = vec4(_shadowCoord.xy / _shadowCoord.w, _shadowCoord.z, 1.0);
#else
    vec4 shadowcoord = _shadowCoord;
#endif

#if SM_HARD
    visibility = hardShadow(_sampler, shadowcoord, _bias, _planeGrad);
#elif SM_PCF_COMPARE
    visibility = PCFCompare(_compareSampler, shadowcoord, _bias, _planeGrad);
#elif SM_PCF
    visibility = PCF(_sampler, shadowcoord, _bias, _planeGrad, _samplingParams, _texelSize, _fragCoord, _cascadeScale, minRadiusUV);
#elif SM_PCSS
    visibility = PCSS(_sampler, shadowcoord, _bias, _planeGrad, _samplingParams, _texelSize, _fragCoord, _cascadeScale, minRadiusUV);
#elif SM_VSM
    visibility = VSM(_sampler, shadowcoord, _bias, _depthMultiplier, _minVariance);
#elif SM_ESM
    visibility = ESM(_sampler, shadowcoord, _bias, _depthMultiplier * _hardness);
#endif

    return visibility;
}

/// The subsurface transmittance through the same map, coordinates and biases as computeVisibility. PCF and PCSS
/// maps filter it over a fixed kernel; hard maps take one tap, VSM / ESM maps one tap on their stored (mean) depth.
/// Squared: the filtered transmittance falls off too softly otherwise.
float computeTransmittance(sampler2D _sampler
                         , vec4 _shadowCoord
                         , float _bias
                         , vec2 _planeGrad
                         , vec2 _texelSize
                         , vec2 _fragCoord
                         , float _cascadeScale
                         , ShadowDepthModel _model
                         , float _density
                         )
{
    float minRadiusUV = SHADOW_MIN_FILTER_RADIUS_TEXELS * u_shadowMapTexelSize;

#if SM_LINEAR
    vec4 shadowcoord = vec4(_shadowCoord.xy / _shadowCoord.w, _shadowCoord.z, 1.0);
#else
    vec4 shadowcoord = _shadowCoord;
#endif

#if SM_PCF || SM_PCSS
    float transmittance = transmittancePCF(_sampler, shadowcoord, _bias, _planeGrad, _texelSize, _fragCoord, _cascadeScale, minRadiusUV, _model, _density);
#else
    float transmittance = transmittanceLod(_sampler, 0.0, shadowcoord, _bias, _planeGrad, vec2_splat(0.0), _model, _density);
#endif

    return Square(transmittance);
}

/// The shadow terms of one light at a receiver: the surface visibility and the transmission - the light that
/// crossed the material in front of a subsurface receiver (1 for other receivers).
struct ShadowTerms
{
    float surface;
    float transmission;
};

ShadowTerms makeShadowTerms(float _surface, float _transmission)
{
    ShadowTerms terms;
    terms.surface = _surface;
    terms.transmission = _transmission;
    return terms;
}

/// Ortho and linear maps: stored depth per world unit; the perspective fields stay unused.
ShadowDepthModel makeLinearDepthModel(float _scale)
{
    ShadowDepthModel model;
    model.scale = _scale;
    model.numerator = 0.0;
    model.receiverZ = 0.0;
    return model;
}

/// Perspective 1/z maps (stored = C - numerator / z) at a receiver _receiverZ along the light axis.
ShadowDepthModel makePerspectiveDepthModel(float _numerator, float _receiverZ)
{
    ShadowDepthModel model;
    model.scale = 0.0;
    model.numerator = _numerator;
    model.receiverZ = _receiverZ;
    return model;
}

#if SM_CSM
// One cascade: offset the receiver along its normal by this cascade's texel, project, bias, filter; the
// transmission only for a subsurface receiver (_density above 0).
ShadowTerms csmCascadeShadow(sampler2D _sampler SHADOW_COMPARE_PARAM, mat4 _mtx, float _texelWorld, float _cascadeScale, vec2 _texelSize,
                             vec3 _worldPos, vec3 _N, ShadowReceiver _r, vec2 _fragCoord, float _density)
{
    vec4 wpos = vec4(_worldPos + _N * (u_shadowMapOffset * _texelWorld * _r.sinT), 1.0);
    vec4 shadowcoord = mul(_mtx, wpos);
#if SM_LINEAR
    shadowcoord.z += 0.5;
#endif
    float depthScale = u_shadowBiasParams.y;
    float mapExtent = _texelWorld / u_shadowMapTexelSize;
    float bias = shadowDepthBias(_r, _texelWorld, depthScale);
    vec2 planeGrad = shadowPlaneGradient(_r, vec2_splat(mapExtent), depthScale);
    ShadowTerms terms = makeShadowTerms(computeVisibility(_sampler SHADOW_COMPARE_ARG(_compareSampler)
                                                        , shadowcoord
                                                        , bias
                                                        , planeGrad
                                                        , u_smSamplingParams
                                                        , _texelSize
                                                        , u_shadowMapDepthMultiplier
                                                        , u_shadowMapMinVariance
                                                        , u_shadowMapHardness
                                                        , _fragCoord
                                                        , _cascadeScale
                                                        ), 1.0);
    BRANCH
    if (_density > 0.0)
    {
        terms.transmission = computeTransmittance(_sampler, shadowcoord, bias, planeGrad, _texelSize, _fragCoord, _cascadeScale,
                                                  makeLinearDepthModel(depthScale), _density);
    }
    return terms;
}
#endif


/// Surface visibility and subsurface transmission of the current light at a receiver; subsurface_density is the
/// receiver's extinction per world unit (SubsurfaceDensityFromOpacity), 0 for receivers without a subsurface colour
/// (the transmission is then not computed). Lights without a shadow map leave both at 1.
ShadowTerms CalculateShadowTerms(vec3 world_position, vec3 world_normal, vec3 light_dir, float precisionNormal, vec2 fragCoord, float subsurface_density, out vec3 colorCoverage)
{
    ShadowTerms terms = makeShadowTerms(1.0, 1.0);
    colorCoverage = vec3(0.0f, 0.0f, 0.0f);

#if SM_NOOP
    // No operation
#else
    ShadowReceiver receiver = makeShadowReceiver(world_normal, light_dir, precisionNormal);
    vec4 wpos = vec4(world_position, 1.0);

#if SM_CSM
    vec2 texelSize = vec2_splat(u_shadowMapTexelSize);

    // The cascade is chosen from the unoffset position (the normal offset is texels and would
    // not change the choice); the chosen cascade then offsets and projects on its own.
    vec4 v_texcoord1 = mul(u_shadowMapMtx0, wpos);
    vec4 v_texcoord2 = mul(u_shadowMapMtx1, wpos);
    vec4 v_texcoord3 = mul(u_shadowMapMtx2, wpos);
    vec4 v_texcoord4 = mul(u_shadowMapMtx3, wpos);

    vec2 texcoord1 = v_texcoord1.xy/v_texcoord1.w;
    vec2 texcoord2 = v_texcoord2.xy/v_texcoord2.w;
    vec2 texcoord3 = v_texcoord3.xy/v_texcoord3.w;
    vec2 texcoord4 = v_texcoord4.xy/v_texcoord4.w;

    // The smallest cascade whose crop contains the receiver answers (xy inside the crop, depth
    // inside the map's range). This is the contract the shadow pass's nested-cascade caster
    // culling relies on (shadow.cpp): whatever can shadow a receiver of crop j lies in the same
    // light-space column and is drawn into map j. The crops are as deep as the shadow range, so
    // a near cascade's crop also answers for ground far from the camera at low sun - with the
    // nearest map's full resolution; what that receiver needs is a bias for its own position
    // precision (ShadowReceiver.positionError), not a coarser cascade.
    float viewDepth = dot(u_csmDepthRow, wpos);
#if SM_LINEAR
    const float zBase = 0.5;
#else
    const float zBase = 0.0;
#endif
    float z1 = v_texcoord1.z + zBase;
    float z2 = v_texcoord2.z + zBase;
    float z3 = v_texcoord3.z + zBase;
    float z4 = v_texcoord4.z + zBase;
    // The answering cascade's depth of the receiver: its maps hold the casters between it and the light-side plane.
    float cascadeDepth = 0.5;

	bool selection0 = all(lessThan(texcoord1, vec2_splat(0.99))) && all(greaterThan(texcoord1, vec2_splat(0.01))) && z1 > 0.0 && z1 < 1.0;
	bool selection1 = all(lessThan(texcoord2, vec2_splat(0.99))) && all(greaterThan(texcoord2, vec2_splat(0.01))) && z2 > 0.0 && z2 < 1.0;
	bool selection2 = all(lessThan(texcoord3, vec2_splat(0.99))) && all(greaterThan(texcoord3, vec2_splat(0.01))) && z3 > 0.0 && z3 < 1.0;
	bool selection3 = all(lessThan(texcoord4, vec2_splat(0.99))) && all(greaterThan(texcoord4, vec2_splat(0.01))) && z4 > 0.0 && z4 < 1.0;

    if (selection0)
    {
        float cascadeScale = u_csmFarDistances.x / max(u_csmFarDistances.x, 0.001);

        float coverage = texcoordInRange(texcoord1) * 0.4;
        colorCoverage = vec3(-coverage, coverage, -coverage);
        terms = csmCascadeShadow(s_shadowMap0 SHADOW_COMPARE_ARG(s_shadowDepth0), u_shadowMapMtx0, u_csmTexelWorld.x, cascadeScale, texelSize,
                                 world_position, world_normal, receiver, fragCoord, subsurface_density);
        cascadeDepth = z1;
    }
    else if (selection1 && u_numSplits > 1)
    {
        float cascadeScale = u_csmFarDistances.x / max(u_csmFarDistances.y, 0.001);

        float coverage = texcoordInRange(texcoord2) * 0.4;
        colorCoverage = vec3(coverage, coverage, -coverage);
        terms = csmCascadeShadow(s_shadowMap1 SHADOW_COMPARE_ARG(s_shadowDepth1), u_shadowMapMtx1, u_csmTexelWorld.y, cascadeScale, texelSize/2.0,
                                 world_position, world_normal, receiver, fragCoord, subsurface_density);
        cascadeDepth = z2;
    }
    else if (selection2 && u_numSplits > 2)
    {
        float cascadeScale = u_csmFarDistances.x / max(u_csmFarDistances.z, 0.001);

        float coverage = texcoordInRange(texcoord3) * 0.4;
        colorCoverage = vec3(-coverage, -coverage, coverage);
        terms = csmCascadeShadow(s_shadowMap2 SHADOW_COMPARE_ARG(s_shadowDepth2), u_shadowMapMtx2, u_csmTexelWorld.z, cascadeScale, texelSize/3.0,
                                 world_position, world_normal, receiver, fragCoord, subsurface_density);
        cascadeDepth = z3;
    }
    else if (selection3 && u_numSplits > 3)
    {
        float cascadeScale = u_csmFarDistances.x / max(u_csmFarDistances.w, 0.001);

        float coverage = texcoordInRange(texcoord4) * 0.4;
        colorCoverage = vec3(coverage, -coverage, -coverage);
        terms = csmCascadeShadow(s_shadowMap3 SHADOW_COMPARE_ARG(s_shadowDepth3), u_shadowMapMtx3, u_csmTexelWorld.w, cascadeScale, texelSize/4.0,
                                 world_position, world_normal, receiver, fragCoord, subsurface_density);
        cascadeDepth = z4;
    }

    // Shadow distance: the last cascade fades out over its outer part instead of ending on the
    // edge of its crop.
    float farLast = u_csmFarDistances.x;
    float lastStart = 0.0;
    if (u_numSplits > 1) { lastStart = farLast; farLast = u_csmFarDistances.y; }
    if (u_numSplits > 2) { lastStart = farLast; farLast = u_csmFarDistances.z; }
    if (u_numSplits > 3) { lastStart = farLast; farLast = u_csmFarDistances.w; }
    float distanceFade = smoothstep(farLast * u_shadowCascadeFadeStart, farLast, viewDepth);
#if PBR_TERRAIN_SUN_SHADOW
    // The terrains shadow the receiver from their sun shadow map: past the shadow distance from ground at any
    // distance, inside it from ground past what the cascade holds toward the sun, and toward the shadow distance from
    // the nearer ground too. Without a cascade, or with cascades that hold no terrain, nothing is held.
    float cascadeReach = GetTerrainSunShadowCascadeReach(cascadeDepth, u_shadowBiasParams.y, farLast, light_dir) *
                         u_sun_cascades_hold_terrains;
    vec2 terrain = TerrainSunShadowSplit(viewOffsetToWorld(world_position), cascadeReach);
    // The map's shadow of the nearer ground comes in across the last cascade, from where that cascade starts (at
    // least PBR_TERRAIN_NEAR_GROUND_START of the shadow distance) to the shadow distance: the last cascade's texels
    // are too coarse for the shadows a forest's crowns cast on each other and on the ground around them, which the
    // map holds, and the receiver reaches the shadow distance already shadowed as past it, so no line is left where
    // the cascade fades out.
    float nearGroundStart = max(lastStart, farLast * PBR_TERRAIN_NEAR_GROUND_START);
    float nearGroundShare = saturate((viewDepth - nearGroundStart) / max(farLast - nearGroundStart, 0.001));
    float terrainInside = mix(terrain.y, terrain.x, nearGroundShare * nearGroundShare * (3.0 - 2.0 * nearGroundShare));
    terms.surface = mix(min(terms.surface, terrainInside), terrain.x, distanceFade);
    terms.transmission = mix(min(terms.transmission, terrainInside), terrain.x, distanceFade);
#else
    terms.surface = mix(terms.surface, 1.0, distanceFade);
    terms.transmission = mix(terms.transmission, 1.0, distanceFade);
#endif
#elif SM_OMNI
    vec2 texelSize = vec2_splat(u_shadowMapTexelSize/4.0);

    vec4 v_shadowcoord = mul(u_lightMtx, wpos);

    vec4 faceSelection;
	vec3 pos = v_shadowcoord.xyz;
    faceSelection.x = dot(u_tetraNormalGreen.xyz,  pos);
    faceSelection.y = dot(u_tetraNormalYellow.xyz, pos);
    faceSelection.z = dot(u_tetraNormalBlue.xyz,   pos);
    faceSelection.w = dot(u_tetraNormalRed.xyz,    pos);

    mat4 faceMtx = u_shadowMapMtx0;
    float depthNumerator = u_shadowBiasParams.z;
    vec3 coverageSign = vec3(-1.0, 1.0, -1.0);
    float faceMax = max(max(faceSelection.x, faceSelection.y), max(faceSelection.z, faceSelection.w));
    if (faceSelection.y == faceMax)
    {
        faceMtx = u_shadowMapMtx1;
        coverageSign = vec3(1.0, 1.0, -1.0);
    }
    else if (faceSelection.z == faceMax)
    {
        faceMtx = u_shadowMapMtx2;
        depthNumerator = u_shadowBiasParams.w;
        coverageSign = vec3(-1.0, -1.0, 1.0);
    }
    else if (faceSelection.w == faceMax)
    {
        faceMtx = u_shadowMapMtx3;
        depthNumerator = u_shadowBiasParams.w;
        coverageSign = vec3(1.0, -1.0, -1.0);
    }

    // Texel size at the receiver's distance along the face axis, from the unoffset projection.
    vec4 unoffset = mul(faceMtx, v_shadowcoord);
    float texelWorld = unoffset.w * u_perspTexelParams.x;
    vec4 wposOffset = vec4(world_position + world_normal * (u_shadowMapOffset * texelWorld * receiver.sinT), 1.0);
    vec4 shadowcoord = mul(faceMtx, mul(u_lightMtx, wposOffset));
#if SM_LINEAR
    shadowcoord.z += 0.5;
    float depthScale = u_shadowBiasParams.y;
#else
    float depthScale = depthNumerator / max(shadowcoord.w * shadowcoord.w, 1e-6);
#endif
    float bias = shadowDepthBias(receiver, texelWorld, depthScale);
    vec2 planeGrad = omniPlaneGradient(faceMtx, shadowcoord, world_normal,
                                       SHADOW_MAX_SLOPE * depthScale * texelWorld / u_shadowMapTexelSize);

    float coverage = texcoordInRange(shadowcoord.xy/shadowcoord.w) * 0.3;
    colorCoverage = coverageSign * coverage;

    terms.surface = computeVisibility(s_shadowMap0 SHADOW_COMPARE_ARG(s_shadowDepth0)
                    , shadowcoord
                    , bias
                    , planeGrad
                    , u_smSamplingParams
                    , texelSize
                    , u_shadowMapDepthMultiplier
                    , u_shadowMapMinVariance
                    , u_shadowMapHardness
                    , fragCoord
                    , 1.0
                    );
    BRANCH
    if (subsurface_density > 0.0)
    {
#if SM_LINEAR
        ShadowDepthModel depthModel = makeLinearDepthModel(depthScale);
#else
        ShadowDepthModel depthModel = makePerspectiveDepthModel(depthNumerator, shadowcoord.w);
#endif
        terms.transmission = computeTransmittance(s_shadowMap0, shadowcoord, bias, planeGrad, texelSize, fragCoord, 1.0,
                                                  depthModel, subsurface_density);
    }
#else
    vec2 texelSize = vec2_splat(u_shadowMapTexelSize);

    // Texel size at the receiver's distance along the light axis, from the unoffset projection.
    vec4 unoffset = mul(u_lightMtx, wpos);
    float texelWorld = unoffset.w * u_perspTexelParams.x;
    vec4 wposOffset = vec4(world_position + world_normal * (u_shadowMapOffset * texelWorld * receiver.sinT), 1.0);
    vec4 shadowcoord = mul(u_lightMtx, wposOffset);
#if SM_LINEAR
    shadowcoord.z += 0.5;
    float depthScale = u_shadowBiasParams.y;
#else
    float depthScale = u_shadowBiasParams.z / max(shadowcoord.w * shadowcoord.w, 1e-6);
#endif
    float bias = shadowDepthBias(receiver, texelWorld, depthScale);
    vec2 planeGrad = shadowPlaneGradient(receiver, shadowcoord.w * u_perspTexelParams.yz, depthScale);

    float coverage = texcoordInRange(shadowcoord.xy/shadowcoord.w) * 0.3;
    colorCoverage = vec3(coverage, -coverage, -coverage);

    terms.surface = computeVisibility(s_shadowMap0 SHADOW_COMPARE_ARG(s_shadowDepth0)
                    , shadowcoord
                    , bias
                    , planeGrad
                    , u_smSamplingParams
                    , texelSize
                    , u_shadowMapDepthMultiplier
                    , u_shadowMapMinVariance
                    , u_shadowMapHardness
                    , fragCoord
                    , 1.0
                    );
    BRANCH
    if (subsurface_density > 0.0)
    {
#if SM_LINEAR
        ShadowDepthModel depthModel = makeLinearDepthModel(depthScale);
#else
        ShadowDepthModel depthModel = makePerspectiveDepthModel(u_shadowBiasParams.z, shadowcoord.w);
#endif
        terms.transmission = computeTransmittance(s_shadowMap0, shadowcoord, bias, planeGrad, texelSize, fragCoord, 1.0,
                                                  depthModel, subsurface_density);
    }
#endif
#endif

    return terms;
}

// ---- Contact shadows ----------------------------------------------------------------------
// Screen-space march along the light through the depth buffer, for the occluders the shadow
// map cannot resolve (object bases, crevices, fine detail): a walk in equal steps
// (tracing/rt_screen.sh), binary hit with a tolerance tied to the per-step depth
// travel, border vignette, dither integrated by TAA, plus a receiver-plane test: the
// receiver's own plane is rebuilt from its depth neighbours, so a planar receiver never
// shadows itself at any light elevation, view angle or distance (no N.L mask, no view-
// dependent bias), and only geometry on the light side of that plane can occlude.
//
// Step count: one step per CONTACT_SHADOW_PIXELS_PER_STEP projected pixels, clamped; rays under
// a pixel skip; near the camera the ray is shortened so its projection stays within
// CONTACT_SHADOW_MAX_PIXELS (the stride stays bounded without a second, screen-space length).
#define CONTACT_SHADOW_MIN_STEPS 4
#define CONTACT_SHADOW_MAX_STEPS 16
#define CONTACT_SHADOW_PIXELS_PER_STEP 2.0
#define CONTACT_SHADOW_MAX_PIXELS 64.0
// A depth-buffer surface is never thinner than this many steps of the ray's own depth travel,
// so a ray cannot step through a surface it entered (the user thickness is the minimum
// occluder thickness for rays that run sideways to the view).
#define CONTACT_SHADOW_STEP_THICKNESS 2.0
// Depth-buffer ulps granted to the plane test (on top of one per pixel travelled, the tilt
// error of a normal reconstructed from one-pixel differences) and to the ray-in-front test.
#define CONTACT_SHADOW_PLANE_ULPS 4.0
#define CONTACT_SHADOW_RAY_ULPS 2.0
// Curvature allowance of the plane test: tan of the tilt a neighbouring facet may have toward
// the camera before it can register as an occluder (faceted terrain, creases).
#define CONTACT_SHADOW_PLANE_TOLERANCE_TAN 0.05
// A candidate occluder's point-sampled depth is uncertain by the depth its surface spans across
// one pixel; the ray must be behind it by more than this many pixels of that span to count as
// inside it. Surfaces seen at grazing angles (the top of a raised edge beside a receiver in a
// depression) cannot register from their silhouette; faces, legs and overhangs are unaffected.
#define CONTACT_SHADOW_OCCLUDER_SPAN_PX 1.0
// The hit is released over the last part of the ray (the shadow map takes over) ...
#define CONTACT_SHADOW_FADE_START 0.75
// ... and over the outer part of the maximum distance.
#define CONTACT_SHADOW_DISTANCE_FADE 0.2
// The march is skipped where the shadow map already leaves less than this.
#define CONTACT_SHADOW_SKIP_BELOW 0.001

// Linear depth of a depth-buffer texel, clamped into the texture.
float contactTexelDepth(sampler2D depthTex, ivec2 texel, ivec2 max_texel)
{
    return screenSpaceToViewSpaceDepth(texelFetch(depthTex, clamp(texel, ivec2(0, 0), max_texel), 0).x);
}

// Tangent along one axis of the receiver surface from the two texel neighbours: the one
// closer in depth to the centre (the side more likely on the same surface), the other side
// when the first is off the texture.
vec3 contactPlaneAxis(vec3 p_center, float z_center, vec3 d_minus, float z_minus, bool has_minus,
                      vec3 d_plus, float z_plus, bool has_plus)
{
    bool use_plus = has_plus && (!has_minus || abs(z_plus - z_center) <= abs(z_minus - z_center));
    return use_plus ? (d_plus * z_plus - p_center) : (p_center - d_minus * z_minus);
}

/// Returns 1.0 when lit, 0.0 when the march found an occluder (scaled by opacity and fades).
/// origin_texel / origin_device_depth: the receiver's G-buffer texel; depth_ulp: view-space span
/// of one depth-buffer ulp at the receiver (pbr_light); light_distance: distance to a spot /
/// point light (the ray stops there), a large value for directional lights; subsurface_density:
/// the receiver's subsurface extinction per world unit (0 without a subsurface colour).
float ContactShadow(sampler2D depthTex, ivec2 origin_texel, float origin_device_depth, float depth_ulp,
                    vec3 world_light_dir, float ray_length, float light_distance, vec2 screen_pos,
                    float subsurface_density)
{
    // Perspective cameras only: the plane evaluation assumes camera rays through the origin.
    // u_proj[3][3] (0 perspective, 1 orthographic) is a diagonal element and reads the same on
    // every backend.
    if(u_proj[3][3] != 0.0) return 1.0;

    ivec2 depth_size = textureSize(depthTex, 0);
    ivec2 max_texel = depth_size - ivec2(1, 1);
    vec2 depth_size_f = vec2(depth_size);
    vec2 texel_uv = 1.0 / depth_size_f;
    vec2 origin_uv = (vec2(origin_texel) + vec2(0.5, 0.5)) * texel_uv;
    vec3 vs_origin = computeViewSpacePosition(origin_uv, origin_device_depth);
    float z0 = vs_origin.z;

    float distance_fade = 1.0;
    if(u_contact_shadow.y > 0.0)
    {
        distance_fade = 1.0 - smoothstep(u_contact_shadow.y * (1.0 - CONTACT_SHADOW_DISTANCE_FADE), u_contact_shadow.y, z0);
        if(distance_fade <= 0.0) return 1.0;
    }

    // The ray: along the light, no farther than the light itself, clipped before the near plane
    // (a projected end behind the camera would flip the screen-space segment).
    vec3 vs_light_dir = normalize(mul(u_view, vec4(world_light_dir, 0.0)).xyz);
    float ray_len = min(ray_length, light_distance);
    if(vs_light_dir.z < 0.0)
    {
        float z_near = screenSpaceToViewSpaceDepth(DEPTH_NEAR);
        ray_len = min(ray_len, (z0 - z_near) * 0.9 / -vs_light_dir.z);
    }
    if(ray_len <= 0.0) return 1.0;

    vec3 ss_origin = vec3(origin_uv, origin_device_depth);
    vec3 ss_ray = rt_view_to_screen(vs_origin + vs_light_dir * ray_len) - ss_origin;
    float ray_px = length(ss_ray.xy * depth_size_f);
    if(ray_px < 1.0) return 1.0;
    if(ray_px > CONTACT_SHADOW_MAX_PIXELS)
    {
        ray_len *= CONTACT_SHADOW_MAX_PIXELS / ray_px;
        ss_ray = rt_view_to_screen(vs_origin + vs_light_dir * ray_len) - ss_origin;
        ray_px = length(ss_ray.xy * depth_size_f);
    }
    int steps = int(clamp(ceil(ray_px / CONTACT_SHADOW_PIXELS_PER_STEP), float(CONTACT_SHADOW_MIN_STEPS), float(CONTACT_SHADOW_MAX_STEPS)));

    // Receiver plane from the depth buffer. d(texel) is the view-space direction with z = 1
    // through a texel centre: affine in the texel index, with per-texel derivatives from the
    // projection's diagonal (safe to index on every backend); the y sign follows clipTransform.
    vec3 d0 = vs_origin / z0;
    float dd_dx = 2.0 / u_proj[0][0] * texel_uv.x;
    float dd_dy = -(2.0 / u_proj[1][1] * texel_uv.y);
    vec3 d_left = d0 - vec3(dd_dx, 0.0, 0.0);
    vec3 d_right = d0 + vec3(dd_dx, 0.0, 0.0);
    vec3 d_down = d0 - vec3(0.0, dd_dy, 0.0);
    vec3 d_up = d0 + vec3(0.0, dd_dy, 0.0);
    float z_left = contactTexelDepth(depthTex, origin_texel + ivec2(-1, 0), max_texel);
    float z_right = contactTexelDepth(depthTex, origin_texel + ivec2(1, 0), max_texel);
    float z_down = contactTexelDepth(depthTex, origin_texel + ivec2(0, -1), max_texel);
    float z_up = contactTexelDepth(depthTex, origin_texel + ivec2(0, 1), max_texel);
    vec3 axis_x = contactPlaneAxis(vs_origin, z0, d_left, z_left, origin_texel.x > 0, d_right, z_right, origin_texel.x < max_texel.x);
    vec3 axis_y = contactPlaneAxis(vs_origin, z0, d_down, z_down, origin_texel.y > 0, d_up, z_up, origin_texel.y < max_texel.y);
    vec3 plane_n = cross(axis_x, axis_y);
    float plane_n_len = length(plane_n);
    if(plane_n_len <= 0.0) return 1.0;
    plane_n /= plane_n_len;
    // Facing the camera (at the origin): the camera side of the plane is the only side an
    // occluder of the receiver can be on.
    if(dot(plane_n, d0) > 0.0) plane_n = -plane_n;
    float plane_c = dot(plane_n, vs_origin);

    float px_world_scale = max(abs(dd_dx), abs(dd_dy));
    float inv_z0_sq = 1.0 / (z0 * z0);
    float thickness_min = max(u_contact_shadow.x, 0.0);
    float dither = interleavedGradientNoise(screen_pos + u_contact_shadow.w * vec2(47.17, 17.31)) - 0.5;
    float z_prev = z0;
    float hit_t = -1.0;
    rt_screen_walk walk = rt_begin_screen_walk(depth_size, ss_origin, ss_ray, steps, dither);
    LOOP while(rt_next_screen_sample(depthTex, walk))
    {
        ivec2 texel = walk.texel;
        float z_ray = screenSpaceToViewSpaceDepth(walk.position.z);
        float z_scene = screenSpaceToViewSpaceDepth(walk.surface_depth);
        // A float depth's step is relative where depth falls with distance and absolute where clip z passes
        // through -1..1 first (WebGL 2, OpenGL without clip control): growth with z or z^2, the larger taken.
        float z_ratio = z_scene / z0;
        float ulp_scene = depth_ulp * max(z_ratio, z_ratio * z_ratio);
        float thickness = max(thickness_min, CONTACT_SHADOW_STEP_THICKNESS * abs(z_ray - z_prev));
        z_prev = z_ray;
        // The visible surface must be in front of the ray point (by more than its precision) and
        // no farther in front than the occluder thickness ...
        float behind = z_ray - z_scene;
        if(behind > CONTACT_SHADOW_RAY_ULPS * ulp_scene && behind <= thickness)
        {
            // ... and on the camera side of the receiver plane at that texel's centre, by more
            // than the plane's precision (depth ulps, growing one per pixel travelled, converted to
            // height along the normal) and the curvature allowance. A planar receiver's own texels
            // sit on the plane and fail this exactly.
            vec2 dpx = vec2(texel - origin_texel);
            vec3 d_scene = d0 + vec3(dpx.x * dd_dx, dpx.y * dd_dy, 0.0);
            float n_dot_d = dot(plane_n, d_scene);
            float height = n_dot_d * z_scene - plane_c;
            float travelled_px = length(dpx);
            float eps_height = (CONTACT_SHADOW_PLANE_ULPS + travelled_px) * ulp_scene * abs(n_dot_d)
                             + travelled_px * z_scene * px_world_scale * CONTACT_SHADOW_PLANE_TOLERANCE_TAN;
            if(height > eps_height)
            {
                // ... and behind the occluder by more than its own per-pixel depth span (the
                // smaller difference per axis, so a thin occluder is measured against itself and
                // not across its silhouette).
                float z_l = contactTexelDepth(depthTex, texel + ivec2(-1, 0), max_texel);
                float z_r = contactTexelDepth(depthTex, texel + ivec2(1, 0), max_texel);
                float z_d = contactTexelDepth(depthTex, texel + ivec2(0, -1), max_texel);
                float z_u = contactTexelDepth(depthTex, texel + ivec2(0, 1), max_texel);
                float span_x = min(abs(z_r - z_scene), abs(z_scene - z_l));
                float span_y = min(abs(z_u - z_scene), abs(z_scene - z_d));
                if(behind > CONTACT_SHADOW_OCCLUDER_SPAN_PX * max(span_x, span_y))
                {
                    hit_t = walk.t;
                    break;
                }
            }
        }
    }
    if(hit_t < 0.0) return 1.0;

    float occlusion = 1.0 - smoothstep(CONTACT_SHADOW_FADE_START, 1.0, hit_t);
    // Hits fade out within 1/12 of the screen of each border.
    occlusion *= rt_screen_vignette(walk.position.xy, 6.0, 5.0);
    occlusion *= distance_fade * saturate(u_contact_shadow.z);
    // A subsurface receiver's occluder may be its own material, which lets light through with the
    // distance crossed (the hit distance stands for that thickness).
    if(subsurface_density > 0.0)
    {
        occlusion *= 1.0 - saturate(exp(-subsurface_density * hit_t * ray_len));
    }
    return 1.0 - occlusion;
}

vec4 pbr_light(vec2 texcoord0, vec2 fragCoord)
{
    ivec2 gbuf_texel = GBufferTexelFromFragCoord(fragCoord, s_tex4);
    // The depth first: the position tells whether a local light reaches the pixel at all.
    GBufferDataDepth gbuffer_depth = DecodeGBufferDepthTexel(gbuf_texel, s_tex4);
    vec3 clip = ReconstructClipFromGBufferTexel(gbuf_texel, gbuffer_depth.depth, s_tex4);
    vec3 world_position = u_camera_position.xyz + clipToWorld(u_invViewProjRelative, clip);

#if DIRECTIONAL_LIGHT
    vec3 vector_to_light = -u_light_direction.xyz;
#else
    vec3 vector_to_light = u_light_position.xyz - world_position;
#endif
    float distance_sqr = dot( vector_to_light, vector_to_light );
    vec3 L = vector_to_light / sqrt( distance_sqr );

    // Inverse-squared local lights: the capsule emitter carries the 1 / d^2 falloff and the
    // diffuse cosine, the range window and the spot cone mask it.
#if POINT_LIGHT || SPOT_LIGHT
    float light_mask = LocalLightRangeMask(vector_to_light, 1.0f / u_light_data.x);
#if SPOT_LIGHT
    light_mask *= LocalLightSpotMask(L, normalize(u_light_direction.xyz), vec2(u_light_data.z, 1.0f / (u_light_data.y - u_light_data.z)));
#endif
    // A local light's quad covers the screen rect of its bounding sphere, mostly pixels outside its range and cone:
    // they leave here, before the rest of the G-buffer read, and the discard skips their blend (the shadow coverage
    // view still shades them).
    BRANCH
    if(u_shadowMapShowCoverage <= 0.0 && light_mask <= 0.0)
    {
        discard;
    }
#else
    float light_mask = 1.0f;
#endif

    GBufferData data = ConstructGBuffer(DecodeGBufferColorAndAOTexel(gbuf_texel, s_tex0),
                                        DecodeGBufferNormalMetalRoughnessTexel(gbuf_texel, s_tex1),
                                        DecodeGBufferEmissiveTexel(gbuf_texel, s_tex2),
                                        DecodeLightingSubsurfaceTexel(gbuf_texel),
                                        gbuffer_depth);
#if POINT_LIGHT || SPOT_LIGHT
    // Other pixels of the quad may have left at the discard, and a screen derivative would read their values: the
    // specular AA reads the quad partners' normals from the G-buffer instead.
    float filtered_roughness = GeometricSpecularAATexel(gbuf_texel, data.world_normal, GetLightingRoughness(data.roughness), s_tex1);
#else
    float filtered_roughness = GeometricSpecularAA(data.world_normal, GetLightingRoughness(data.roughness));
#endif
    vec3 light_color = u_light_color_intensity.xyz;
    // The CPU scaled the intensity by its share of the pre-exposure; the GPU's share joins it here.
    float intensity = u_light_color_intensity.w * u_pre_exposure_gpu_scale;
    vec3 specular_color = data.specular_color;
    vec3 diffuse_color = data.diffuse_color;
    vec3 N = data.world_normal;
    vec3 V = normalize(u_camera_position.xyz - world_position);
#if POINT_LIGHT || SPOT_LIGHT
    CapsuleLight capsule = MakeCapsuleLight(vector_to_light, u_light_source.xyz, u_light_source.w);
    AreaLight area_light = MakeCapsuleAreaLight(capsule, filtered_roughness, normalize(N), V);
#else
    AreaLight area_light = MakeDirectionalAreaLight(normalize(N), L);
#endif

    float NoL = area_light.NoL;

    vec3 colorCoverage = vec3(0.0f, 0.0f, 0.0f);
    // Receiver position uncertainty: the view-space distance one float ulp of the stored depth
    // spans here (finite difference over a small relative step), a couple of ulps of margin,
    // projected on the normal - the only component a planar shadow compare feels.
    float viewDepthHere = screenSpaceToViewSpaceDepth(data.depth01);
    float viewDepthProbe = screenSpaceToViewSpaceDepth(data.depth01 * (1.0 + SHADOW_DEPTH_PROBE_STEP));
    float depthUlp = abs(viewDepthProbe - viewDepthHere) * (SHADOW_DEPTH_FLOAT_ULP / SHADOW_DEPTH_PROBE_STEP);
    float precisionNormal = SHADOW_DEPTH_ULPS * depthUlp * abs(dot(N, V));
    // Receivers with a subsurface colour also get the light that crossed the material in front of
    // them, attenuated by its extinction.
    bool has_subsurface = max(data.subsurface_color.x, max(data.subsurface_color.y, data.subsurface_color.z)) > 0.0;
    // A Foliage surface is thin: its diffuse light wraps past the terminator, and its subsurface colour lets the light
    // reaching its other side through (FoliageShadingDirect, FoliageTransmission).
    bool is_foliage = data.foliage > 0.5;
    float facing_NoL = dot(normalize(N), area_light.DiffuseL);
    bool transmits = has_subsurface && data.subsurface_opacity < 1.0;
    bool is_foliage_lit = is_foliage && (facing_NoL > -FOLIAGE_DIFFUSE_WRAP || transmits);
    // Outside the light's range and cone, or facing away without a subsurface colour to carry
    // light through, the light adds nothing whatever the shadow says: skip the shadow map taps
    // (and, for a local light, the blend). The cascade coverage view still needs them.
    bool faces_away = NoL <= 0.0 && (is_foliage ? !is_foliage_lit : !has_subsurface);
    bool is_unlit = light_mask <= 0.0 || faces_away;
    BRANCH
    if(u_shadowMapShowCoverage <= 0.0 && is_unlit)
    {
#if POINT_LIGHT || SPOT_LIGHT
        discard;
#else
        return vec4(0.0, 0.0, 0.0, 1.0);
#endif
    }
    float subsurface_density = 0.0;
    vec3 shadow_normal = N;
    if(is_foliage)
    {
        // Thin: both sides take the shadow of the side facing the light, with no material to cross.
        shadow_normal = facing_NoL < 0.0 ? -N : N;
    }
    else if(has_subsurface)
    {
        subsurface_density = SubsurfaceDensityFromOpacity(data.subsurface_opacity);
    }
    ShadowTerms shadow = CalculateShadowTerms(world_position, shadow_normal, L, precisionNormal, fragCoord, subsurface_density, colorCoverage);
    float surface_shadow = shadow.surface;
    float subsurface_shadow = shadow.transmission;
    float map_transmission = shadow.transmission;
    // Contact shadows: skipped where they cannot change the result (unlit, already fully
    // shadowed, sky). They shadow the transmission too. A Foliage surface lit from behind takes none: its ray toward the
    // light runs behind the leaf itself.
#if PBR_CONTACT_SHADOWS
    float contact_shadow_length = u_light_data.w;
    bool is_lit_from_behind = is_foliage && facing_NoL < 0.0;
    BRANCH
    if(contact_shadow_length > 0.0 && NoL > 0.0 && !is_lit_from_behind && surface_shadow > CONTACT_SHADOW_SKIP_BELOW && !isFarDepth(data.depth01))
    {
#if DIRECTIONAL_LIGHT
        const float light_distance = 1.0e6;
#else
        float light_distance = sqrt(distance_sqr);
#endif
        float contact = ContactShadow(s_tex4, gbuf_texel, data.depth01, depthUlp, L, contact_shadow_length, light_distance, fragCoord,
                                      subsurface_density);
        surface_shadow = min(surface_shadow, contact);
        subsurface_shadow *= contact;
    }
#endif
#if !SM_NOOP
    // The light's own shadows, the contact shadows among them, take away its Shadow Strength; the clouds' stay whole.
    surface_shadow = mix(1.0, surface_shadow, u_shadowStrength);
    subsurface_shadow = mix(1.0, subsurface_shadow, u_shadowStrength);
    map_transmission = mix(1.0, map_transmission, u_shadowStrength);
#endif
#if DIRECTIONAL_LIGHT
    float cloud_shadow = CloudShadow(viewOffsetToWorld(world_position), L);
    surface_shadow *= cloud_shadow;
    subsurface_shadow *= cloud_shadow;
#endif
    float base_attenuation = intensity * light_mask * area_light.Falloff;
    float surface_attenuation = base_attenuation * surface_shadow;
    float subsurface_attenuation = base_attenuation * subsurface_shadow;

    BRANCH
    if(is_foliage)
    {
        vec3 foliage_lighting = FoliageShadingDirect(diffuse_color, specular_color, filtered_roughness, area_light, V, N, data.ambient_occlusion) +
                                FoliageTransmission(data.subsurface_color, data.subsurface_opacity, area_light.DiffuseL, V, N);
        return vec4(light_color * (surface_attenuation * foliage_lighting) + colorCoverage * u_shadowMapShowCoverage, 1.0);
    }

    vec3 direct_surface_lighting = StandardShadingDirect(diffuse_color, specular_color, filtered_roughness, area_light, V, N, data.ambient_occlusion);
    // The hue follows the shadow map's transmittance alone; contact and cloud shadows only dim it.
    // Zero without a subsurface colour (both of its colours are black), which most receivers have: it is skipped
    // for them.
    vec3 subsurface_lighting = vec3_splat(0.0);
    BRANCH
    if(has_subsurface)
    {
        subsurface_lighting = SubsurfaceShading(data.subsurface_color, data.subsurface_opacity, data.ambient_occlusion,
                                                area_light.DiffuseL, V, N, map_transmission);
    }
    vec3 subsurface_multiplier = (light_color * subsurface_attenuation);

    vec3 surface_multiplier = light_color * (NoL * surface_attenuation);
    vec3 lighting = surface_multiplier * direct_surface_lighting
                  + subsurface_lighting * subsurface_multiplier
                  + colorCoverage * u_shadowMapShowCoverage;

    // vec3 surface_multiplier_unshadowed = light_color * (NoL * base_attenuation);
    // vec3 lighting_unshadowed = surface_multiplier_unshadowed * direct_surface_lighting
    //                          + subsurface_lighting * subsurface_multiplier
    //                          + colorCoverage * u_shadowMapShowCoverage;

    return vec4(lighting, 1.0f);
}

#if PBR_INDIRECT
/// The colour the ambient light reaching a surface shows through it in, which joins its diffuse lobe: a Default Lit
/// surface's subsurface colour, a Foliage surface's transmitted colour as far as light reaches its back
/// (FoliageBackIrradianceShare, at most @p max_back_share), black without a subsurface colour.
vec3 IndirectSubsurfaceColor(GBufferData data, vec3 N, float max_back_share)
{
    vec3 color = data.subsurface_color;
    BRANCH
    if(data.foliage > 0.5)
    {
        vec3 share = min(FoliageBackIrradianceShare(s_irradiance, N), vec3_splat(max_back_share));
        color = FoliageTransmittedColor(data.subsurface_color, data.subsurface_opacity) * share;
    }
    return color;
}

#if PBR_INDIRECT_SCREEN_INPUTS
// Separate indirect lighting + emissive pass (rendered once as a fullscreen quad, not per-light)
vec4 pbr_indirect(vec2 texcoord0, vec2 fragCoord)
{
    // The GPU's share of the pre-exposure, fetched once and multiplied in where each term needs it: this
    // pass is register-bound, and on Mali GPUs a fetch per use, or the product held for the whole pass,
    // costs it far more than the fetch.
    vec4 pre_exposure_gpu = u_pre_exposure_gpu;
    ivec2 gbuf_texel = GBufferTexelFromFragCoord(fragCoord, s_tex4);
    GBufferData data = ConstructGBuffer(DecodeGBufferColorAndAOTexel(gbuf_texel, s_tex0),
                                        DecodeGBufferNormalMetalRoughnessTexel(gbuf_texel, s_tex1),
                                        DecodeGBufferEmissiveTexel(gbuf_texel, s_tex2),
                                        DecodeLightingSubsurfaceTexel(gbuf_texel),
                                        DecodeGBufferDepthTexel(gbuf_texel, s_tex4));
    vec3 clip = ReconstructClipFromGBufferTexel(gbuf_texel, data.depth, s_tex4);
    vec3 world_position = u_camera_position.xyz + clipToWorld(u_invViewProjRelative, clip);

    vec3 N = normalize(data.world_normal);
    vec3 V = normalize(u_camera_position.xyz - world_position);

    // Each indirect term takes only the occlusion it has not resolved itself. The untraced
    // sources - the environment SH, the reflection probes - see no geometry and take the
    // material AO times the screen-space AO. The GI resolve takes both: it resolves visibility
    // only at its probe lattice, and the screen term adds the detail below it, over the range
    // the GTAO / ASSAO settings give it (an artistic choice, not bound to the lattice).
    // SSIL traced the screen-space visibility per pixel and takes the material AO alone, and
    // traced reflections only the material AO's cavities, which no tracer's geometry holds.
    // Direct light takes none.
    // Sky pixels read no occlusion and no GI: the GI gather leaves them unwritten (selected, not multiplied away).
    bool is_surface = !isFarDepth(data.depth);
    vec4 screen_ao_sample = is_surface ? texture2D(s_screen_ao, texcoord0) : vec4(0.5, 0.5, 0.5, 1.0);
    float material_ao = data.ambient_occlusion;
    float screen_ao = ScreenSpaceAO(screen_ao_sample.a, u_screen_ao_intensity);
    float visibility = material_ao * screen_ao;
    vec3 occlusion_axis = ScreenSpaceOcclusionAxis(screen_ao_sample, u_screen_ao_has_bent_normal, screen_ao, N);
    // The multi-bounce fit applies once, to the combined visibility, per channel of the diffuse
    // albedo (uncapped, or capped by u_indirect_params.z for the GI's short-range AO); the screen
    // term stays plain when GTAO turns its multi-bounce off.
    vec3 multi_bounce_albedo = MultiBounceAlbedo(data.diffuse_color, u_indirect_params.z);
    vec3 bounce_gain = MultiBounceAOGain(u_screen_ao_multi_bounce > 0.5 ? visibility : material_ao, multi_bounce_albedo);

    // Indirect diffuse is carried as E/pi, the cosine-weighted mean incoming radiance, so that
    // outgoing = albedo * E/pi as on the direct path. The SH returns E; SSIL and the GI resolve
    // produce E/pi. A pixel the GI resolve serves takes it outright (it includes the sky); any
    // other pixel takes the SH. The SH is absolute; the GI and the reflection buffers carry
    // the pre-exposure.
    // The SH is evaluated over the visibility cone (band 0 carries the visibility), around an
    // axis that follows the bent normal as far as the bent normal strength allows.
    vec3 diffuse_axis = normalize(mix(N, occlusion_axis, u_screen_ao_bent_strength));
    // The specular cone always follows the bent normal: the directional part is what separates
    // a reflection into the open side from one into the occluder. Where no probe covers the
    // pixel, the untraced layer sees the environment SH prefiltered by the lobe. Both SH terms
    // come from one evaluation (eval_sh_cone_and_lobe says why).
    float indirect_filtered_roughness = GeometricSpecularAA(N, data.roughness);
    vec3 dominant_dir = normalize(GetSpecularDominantDir(N, reflect(-V, N), indirect_filtered_roughness));
    SHIndirectTerms environment = eval_sh_cone_and_lobe(s_irradiance, diffuse_axis, visibility, dominant_dir, indirect_filtered_roughness);
    vec3 ambient_sh = environment.irradiance * bounce_gain * (RECIP_PI * pre_exposure_from_gpu(pre_exposure_gpu));
    bool gi_is_ssil = u_indirect_params.y > 0.5;
    vec4 gi_sample = gi_is_ssil || is_surface ? texture2D(s_ssil, texcoord0) : vec4_splat(0.0);
    float gi_coverage = gi_is_ssil ? step(PBR_GI_SERVED_ALPHA, gi_sample.a) : (is_surface ? 1.0 : 0.0);
    float gi_served = saturate(u_indirect_params.x) * gi_coverage;
    vec3 gi_diffuse = gi_is_ssil ? gi_sample.rgb : gi_sample.rgb * u_indirect_params.w;
    bool has_subsurface = max(data.subsurface_color.x, max(data.subsurface_color.y, data.subsurface_color.z)) > 0.0;
    float traced_screen_ao = has_subsurface ? mix(1.0, screen_ao, PBR_SUBSURFACE_SCREEN_AO_STRENGTH) : screen_ao;
    vec3 traced_diffuse_occlusion =
        IndirectDiffuseOcclusion(material_ao, traced_screen_ao, u_screen_ao_multi_bounce, gi_is_ssil, multi_bounce_albedo);
    vec3 indirect_diffuse = mix(ambient_sh, gi_diffuse * traced_diffuse_occlusion, gi_served);

    IndirectSpecularOcclusion specular_occlusion =
        ComputeIndirectSpecularOcclusion(s_specular_occlusion, N, dominant_dir, indirect_filtered_roughness, data.specular_color,
                                         material_ao, visibility, occlusion_axis, u_screen_ao_multi_bounce);
    vec3 environment_specular = environment.radiance * pre_exposure_from_gpu(pre_exposure_gpu);
#if PROBE_LAYER_INLINE
    // What the layer would hold for one probe over its clear: rgb premultiplied by the coverage.
    vec4 probe_texel = SampleSphereProbe(s_probe_cube, world_position, reflect(-V, N), data.roughness, u_probe_sphere,
                                         u_probe_capture_offset.xyz, u_probe_sample.x,
                                         u_probe_sample.y * pre_exposure_gpu.x, u_probe_sample.z);
    probe_texel.w *= u_probe_sample.w;
    probe_texel.xyz *= probe_texel.w;
#else
    vec4 probe_texel = texture2D(s_probe_layer, texcoord0);
#endif
    vec3 probe_layer = CompleteProbeLayer(ResolveProbeLayer(probe_texel, u_probe_layer_params), environment_specular);
    vec4 traced_texel = texture2D(s_tex5, texcoord0);
    vec3 indirect_specular = ComposeIndirectSpecular(traced_texel, probe_layer, specular_occlusion);

    // The subsurface colour joins the diffuse lobe for indirect light (black without one), as the surface cache's
    // albedo carries it for the light other surfaces bounce off this one.
    // A Foliage leaf's back takes on more than its front only by the environment's own measure: where the GI resolved
    // the front, the sky's ratio knows nothing of what the canopy blocks.
    vec3 indirect_diffuse_color = data.diffuse_color + IndirectSubsurfaceColor(data, N, mix(FOLIAGE_MAX_BACK_SHARE, 1.0, gi_served));
    vec3 indirect_lighting = StandardShadingIndirect(indirect_diffuse_color, indirect_diffuse, data.specular_color, indirect_specular, s_tex6, indirect_filtered_roughness, V, N);
    return vec4(indirect_lighting + data.emissive_color * pre_exposure_from_gpu(pre_exposure_gpu), 1.0f);
}
#else
// The pass above with the default screen inputs' values folded in, the same image for less: the visibility is the
// material AO alone, its cone's axis is N, no GI estimate replaces the environment SH, and no trace covers the probe
// layer.
vec4 pbr_indirect(vec2 texcoord0, vec2 fragCoord)
{
    vec4 pre_exposure_gpu = u_pre_exposure_gpu;
    ivec2 gbuf_texel = GBufferTexelFromFragCoord(fragCoord, s_tex4);
    GBufferDataNormalMetalRoughness normal_metal_roughness = DecodeGBufferNormalMetalRoughnessTexel(gbuf_texel, s_tex1);
    vec3 N = normalize(normal_metal_roughness.world_normal);
    // Ahead of any branch: its derivatives read the other pixels of the 2x2 quad.
    float filtered_roughness = GeometricSpecularAA(N, normal_metal_roughness.roughness);
    GBufferDataDepth gbuffer_depth = DecodeGBufferDepthTexel(gbuf_texel, s_tex4);
#if !PBR_INDIRECT_DETAIL
    // Behind the last surface there is nothing to light: the sky, where a scene has one, draws there afterward. Only
    // with the detail limited: this branch moves a few foliage pixels beside the sky, where the full image must hold.
    if(isFarDepth(gbuffer_depth.depth))
    {
        return vec4(0.0, 0.0, 0.0, 1.0);
    }
#endif
    GBufferData data = ConstructGBuffer(DecodeGBufferColorAndAOTexel(gbuf_texel, s_tex0),
                                        normal_metal_roughness,
                                        DecodeGBufferEmissiveTexel(gbuf_texel, s_tex2),
                                        DecodeLightingSubsurfaceTexel(gbuf_texel),
                                        gbuffer_depth);
    // The pass covers the G-buffer texel for texel, so the interpolated coordinate is the texel's centre.
    vec3 clip = clipTransform(vec3(texcoord0 * 2.0 - 1.0, data.depth));
    vec3 world_offset = clipToWorld(u_invViewProjRelative, clip);
    vec3 V = normalize(-world_offset);
    float visibility = data.ambient_occlusion;
    vec3 bounce_gain = MultiBounceAOGain(visibility, data.diffuse_color);
    vec3 dominant_dir = normalize(GetSpecularDominantDir(N, reflect(-V, N), filtered_roughness));
    SHIndirectTerms environment = eval_sh_cone_and_lobe(s_irradiance, N, visibility, dominant_dir, filtered_roughness);
    vec3 indirect_diffuse = environment.irradiance * bounce_gain * (RECIP_PI * pre_exposure_from_gpu(pre_exposure_gpu));
    float occlusion = SpecularOcclusionGTSO(s_specular_occlusion, N, visibility, dominant_dir, filtered_roughness);
    vec3 environment_specular = environment.radiance * pre_exposure_from_gpu(pre_exposure_gpu);
#if PROBE_LAYER_INLINE
    // What the layer would hold for one probe over its clear: rgb premultiplied by the coverage.
    vec3 world_position = u_camera_position.xyz + world_offset;
    vec4 probe_texel = SampleSphereProbe(s_probe_cube, world_position, reflect(-V, N), data.roughness, u_probe_sphere,
                                         u_probe_capture_offset.xyz, u_probe_sample.x,
                                         u_probe_sample.y * pre_exposure_gpu.x, u_probe_sample.z);
    probe_texel.w *= u_probe_sample.w;
    probe_texel.xyz *= probe_texel.w;
#else
    // By level, as the limited programs read it inside a branch, where derivatives do not hold. The layer has the target's
    // size, so level 0 is the level they would have picked.
    vec4 probe_texel = texture2DLod(s_probe_layer, texcoord0, 0.0);
#endif
    vec3 probe_layer = CompleteProbeLayer(ResolveProbeLayer(probe_texel, u_probe_layer_params), environment_specular);
    vec3 indirect_specular = probe_layer * (occlusion * MultiBounceAOGain(occlusion, data.specular_color));
    // As in the full pass: the subsurface colour joins the diffuse lobe (black without one).
    vec3 indirect_diffuse_color = data.diffuse_color + IndirectSubsurfaceColor(data, N, FOLIAGE_MAX_BACK_SHARE);
    vec3 indirect_lighting = StandardShadingIndirect(indirect_diffuse_color, indirect_diffuse, data.specular_color, indirect_specular, s_tex6, filtered_roughness, V, N);
    return vec4(indirect_lighting + data.emissive_color * pre_exposure_from_gpu(pre_exposure_gpu), 1.0);
}
#endif
#endif

#endif // __PBRLIGHTING_SH__
