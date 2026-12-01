#ifndef __LIGHTING_SH__
#define __LIGHTING_SH__

#include <bgfx_shader.sh>
#include "light_attenuation.sh"

// Shared sRGB <-> linear conversion (exact piecewise curve). Guarded so files
// that also include tonemapping.sh get exactly one definition.
#ifndef SRGB_CONVERSION_SH_GUARD
#define SRGB_CONVERSION_SH_GUARD

vec3 linear_to_srgb(vec3 color)
{
    vec3 x = color * 12.92f;
    vec3 y = 1.055f * pow(saturate(color), vec3_splat(1.0f / 2.4f)) - 0.055f;

    vec3 clr = color;
    clr.r = color.r < 0.0031308f ? x.r : y.r;
    clr.g = color.g < 0.0031308f ? x.g : y.g;
    clr.b = color.b < 0.0031308f ? x.b : y.b;

    return clr;
}

vec3 srgb_to_linear(vec3 color)
{
    vec3 lo = color / 12.92f;
    vec3 hi = pow((color + 0.055f) / 1.055f, vec3_splat(2.4f));

    vec3 result;
    result.r = color.r <= 0.04045f ? lo.r : hi.r;
    result.g = color.g <= 0.04045f ? lo.g : hi.g;
    result.b = color.b <= 0.04045f ? lo.b : hi.b;

    return result;
}

#endif // SRGB_CONVERSION_SH_GUARD


struct GBufferDataColorAndAO
{
    vec3 base_color;
    float ambient_occlusion;
};

struct GBufferDataNormalMetalRoughness
{
    vec3 world_normal;
    float metallic;
    float roughness;
};

struct GBufferDataEmissive
{
    vec3 emissive_color;
};

struct GBufferDataSubsurface
{
    vec3 subsurface_color;
    float subsurface_opacity;
    /// 1 for a surface of the Foliage shading model, else 0.
    float foliage;
};

struct GBufferDataDepth
{
    float depth;
    float depth01;
};

struct GBufferData
{
    vec3 base_color;
    float ambient_occlusion;

    vec3 world_normal;
    float roughness;
    vec3 emissive_color;
    float metallic;
    vec3 subsurface_color;
    float subsurface_opacity;
    /// 1 for a surface of the Foliage shading model, else 0.
    float foliage;
    float depth;
    float depth01;

    vec3 diffuse_color;
    vec3 specular_color;
};

float DielectricSpecularToF0(float Specular)
{
    return float(0.08f * Specular);
}

vec3 ComputeF0(float Specular, vec3 BaseColor, float Metallic)
{
    return mix(vec3_splat(DielectricSpecularToF0(Specular)), BaseColor, Metallic);
}

vec3 ComputeF90(vec3 F0, vec3 EdgeColor, float Metallic)
{
    return mix(vec3_splat(1.0), EdgeColor, Metallic);
}

vec3 ComputeDiffuseColor(vec3 BaseColor, float Metallic)
{
    return BaseColor - BaseColor * Metallic;
}

///////////////////////////////////////////////////////////////////////////////
// Shading parameterisation utilities

float F0ToDielectricSpecular(float F0)
{
    return saturate(F0 / 0.08f);
}

float F0RGBToF0(vec3 F0)
{
    return max(max(F0.x, F0.y), F0.z);
}

float F0RGBToDielectricSpecular(vec3 F0)
{
    return F0ToDielectricSpecular(F0RGBToF0(F0));
}

// A dielectric's index of refraction from its F0: the inverse of DielectricIorToF0 (F0 capped at 0.99).
float DielectricF0ToIor(float F0)
{
    return 2.0f / (1.0f - sqrt(min(F0, 0.99f))) - 1.0f;
}

float DielectricIorToF0(float Ior)
{
    float F0Sqrt = (Ior - 1.0f) / (Ior + 1.0f);
    return F0Sqrt * F0Sqrt;
}

// Anything with F0 less than 2% is physically impossible and is instead considered to be shadowing.
// See F_Schlick implementation.
float F0ToMicroOcclusion(float F0)
{
    return saturate(50.0f * F0);
}

vec3 F0ToMicroOcclusion(vec3 F0)
{
    return saturate(50.0f * F0);
}

float F0RGBToMicroOcclusion(vec3 F0)
{
    return F0ToMicroOcclusion(F0RGBToF0(F0));
}

float MakeRoughnessSafe(float Roughness)
{
    return max(Roughness, 0.002f);
}

/// Perceptual roughness analytic (delta) lights evaluate GGX at, at least: on a smoother surface their highlight
/// shrinks below a pixel and aliases. The G-buffer keeps the authored roughness for every other consumer.
#define DIRECT_LIGHTING_MIN_ROUGHNESS 0.05f

/// The lowest perceptual roughness direct lighting evaluates (DIRECT_LIGHTING_MIN_ROUGHNESS).
float GetMinLightingRoughness()
{
    return DIRECT_LIGHTING_MIN_ROUGHNESS;
}

/// The roughness direct lighting evaluates for an authored (G-buffer) @p roughness: clamped to
/// [GetMinLightingRoughness(), 1]. Reflections, probes and the environment BRDF read the authored value.
float GetLightingRoughness(float roughness)
{
    return clamp(roughness, GetMinLightingRoughness(), 1.0f);
}

// Geometric Specular Anti-Aliasing.
//
// Uses screen-space derivatives of the world normal to estimate the geometric
// normal variance within a pixel. Increases roughness proportionally so the NDF
// lobe covers the range of normals, eliminating sub-pixel specular flicker
// (e.g. Fresnel highlights at grazing angles, tiny specular hot-spots).
//
// Works in alpha-space (perceptualRoughness^2) to match the GGX parameterisation.
// SCREEN_SPACE_VARIANCE scales the measured variance; THRESHOLD^2 caps what it adds to alpha.
float GeometricSpecularAAFromDerivatives(vec3 dNdx, vec3 dNdy, float perceptualRoughness)
{
    float variance = dot(dNdx, dNdx) + dot(dNdy, dNdy);

    const float SCREEN_SPACE_VARIANCE = 0.85f;
    const float THRESHOLD = 0.22f;

    float kernelRoughnessSq = min(variance * SCREEN_SPACE_VARIANCE, THRESHOLD * THRESHOLD);
    float alpha = perceptualRoughness * perceptualRoughness;
    float filteredAlpha = saturate(alpha + kernelRoughnessSq);
    return sqrt(filteredAlpha);
}

#if BGFX_SHADER_TYPE_FRAGMENT
float GeometricSpecularAA(vec3 worldNormal, float perceptualRoughness)
{
    return GeometricSpecularAAFromDerivatives(dFdx(worldNormal), dFdy(worldNormal), perceptualRoughness);
}
#endif
float F0ToMetallic(float F0)
{
    // Approximate the metallic input from F0 with a small lerp region
    float FullMetalBeginF0 = 0.08f;
    float FullMetalEndF0   = 0.4f;
    return saturate((F0 - FullMetalBeginF0) / (FullMetalEndF0 - FullMetalBeginF0));
}

float F0RGBToMetallic(vec3 F0)
{
    return F0ToMetallic(F0RGBToF0(F0));
}

/// The subsurface attachment's alpha (8 bits) holds the shading model and the subsurface opacity, as 1 - sqrt(1 - opacity)
/// (finest near an opacity of 1, where the subsurface shadow's density, SubsurfaceDensityFromOpacity, changes fastest):
/// 0 to 127 a Default Lit surface's in 127 steps, 128 to 254 a Foliage one's in 126, and 255 Default Lit at an opacity
/// of 1, so both values the target is cleared to (0 and 255) read Default Lit.
#define GBUFFER_SUBSURFACE_ALPHA_STEPS 127.0
#define GBUFFER_SUBSURFACE_FOLIAGE_BASE 128.0
#define GBUFFER_SUBSURFACE_FOLIAGE_STEPS 126.0

/// The subsurface attachment's alpha for @p opacity on a surface of the Foliage shading model (@p foliage 1) or not (0).
float EncodeGBufferSubsurfaceAlpha(float opacity, float foliage)
{
    float curve = 1.0 - sqrt(1.0 - saturate(opacity));
    float steps = foliage > 0.5 ? GBUFFER_SUBSURFACE_FOLIAGE_BASE + floor(curve * GBUFFER_SUBSURFACE_FOLIAGE_STEPS + 0.5)
                                : floor(curve * GBUFFER_SUBSURFACE_ALPHA_STEPS + 0.5);
    return steps / 255.0;
}

/// The subsurface opacity (x) and the Foliage shading model (y: 1, or 0 for Default Lit) the subsurface attachment's
/// @p alpha holds. Returned by value: shaderc miscompiles out-parameters.
vec2 DecodeGBufferSubsurfaceAlpha(float alpha)
{
    float steps = floor(alpha * 255.0 + 0.5);
    float foliage = step(GBUFFER_SUBSURFACE_FOLIAGE_BASE - 0.5, steps) * step(steps, 254.5);
    float curve = foliage > 0.5 ? (steps - GBUFFER_SUBSURFACE_FOLIAGE_BASE) / GBUFFER_SUBSURFACE_FOLIAGE_STEPS
                                : min(steps, GBUFFER_SUBSURFACE_ALPHA_STEPS) / GBUFFER_SUBSURFACE_ALPHA_STEPS;
    float remaining = 1.0 - curve;
    return vec2(1.0 - remaining * remaining, foliage);
}

// base_color enters LINEAR (materials sample sRGB-flagged textures, hardware
// decodes) and is stored sRGB-encoded: the target is an sRGB RGBA8 format, which
// encodes on write and decodes on every read in the texture unit (8-bit linear
// would band visibly in the darks, and a decode in the shader costs every
// lighting pass three pow per pixel). AO in alpha stays linear.
void EncodeGBuffer(in GBufferData data, inout vec4 result[4])
{
    result[0] = vec4(saturate(data.base_color), data.ambient_occlusion);
    result[1] = vec4(encodeNormalOctahedron(data.world_normal), data.metallic, data.roughness);
    result[2] = vec4(data.emissive_color, 0.0f);
    result[3] = vec4(data.subsurface_color, EncodeGBufferSubsurfaceAlpha(data.subsurface_opacity, data.foliage));
}


GBufferDataColorAndAO DecodeGBufferColorAndAO(
    vec2 texcoord,
    sampler2D colorTex)
{
    GBufferDataColorAndAO data;
    vec4 data0 = texture2D(colorTex, texcoord);   // base_color (linear from the sRGB target), ao

    data.base_color = data0.xyz;
    data.ambient_occlusion = data0.w;

    return data;
}

GBufferDataColorAndAO DecodeGBufferColorAndAOLod(
    vec2 texcoord,
    sampler2D colorTex,
    float lod)
{
    GBufferDataColorAndAO data;
    vec4 data0 = texture2DLod(colorTex, texcoord, lod);   // base_color (sRGB-encoded), ao

    data.base_color = srgb_to_linear(data0.xyz);
    data.ambient_occlusion = data0.w;

    return data;
}

GBufferDataColorAndAO DecodeGBufferColorAndAOTexel(
    ivec2 texel,
    sampler2D colorTex)
{
    GBufferDataColorAndAO data;
    vec4 data0 = texelFetch(colorTex, texel, 0);   // base_color (linear from the sRGB target), ao

    data.base_color = data0.xyz;
    data.ambient_occlusion = data0.w;

    return data;
}

GBufferDataNormalMetalRoughness DecodeGBufferNormalMetalRoughness(
    vec2 texcoord,
    sampler2D normalMetalRoughnessTex)
{
    GBufferDataNormalMetalRoughness data;
    vec4 data1 = texture2D(normalMetalRoughnessTex, texcoord);   // normal, metallic, roughness

    data.world_normal = decodeNormalOctahedron(data1.xy);
    data.metallic = data1.z;
    data.roughness = data1.w;

    return data;
}

GBufferDataNormalMetalRoughness DecodeGBufferNormalMetalRoughnessLod(
    vec2 texcoord,
    sampler2D normalMetalRoughnessTex,
    float lod)
{
    GBufferDataNormalMetalRoughness data;
    vec4 data1 = texture2DLod(normalMetalRoughnessTex, texcoord, lod);   // normal, metallic, roughness

    data.world_normal = decodeNormalOctahedron(data1.xy);
    data.metallic = data1.z;
    data.roughness = data1.w;

    return data;
}

GBufferDataNormalMetalRoughness DecodeGBufferNormalMetalRoughnessTexel(
    ivec2 texel,
    sampler2D normalMetalRoughnessTex)
{
    GBufferDataNormalMetalRoughness data;
    vec4 data1 = texelFetch(normalMetalRoughnessTex, texel, 0);   // normal, metallic, roughness

    data.world_normal = decodeNormalOctahedron(data1.xy);
    data.metallic = data1.z;
    data.roughness = data1.w;

    return data;
}

GBufferDataEmissive DecodeGBufferEmissive(
    vec2 texcoord,
    sampler2D emissiveTex)
{
    GBufferDataEmissive data;
    vec4 data2 = texture2D(emissiveTex, texcoord);   // emissive_color

    data.emissive_color = data2.xyz;

    return data;
}

GBufferDataEmissive DecodeGBufferEmissiveLod(
    vec2 texcoord,
    sampler2D emissiveTex,
    float lod)
{
    GBufferDataEmissive data;
    vec4 data2 = texture2DLod(emissiveTex, texcoord, lod);   // emissive_color

    data.emissive_color = data2.xyz;

    return data;
}

GBufferDataEmissive DecodeGBufferEmissiveTexel(
    ivec2 texel,
    sampler2D emissiveTex)
{
    GBufferDataEmissive data;
    vec4 data2 = texelFetch(emissiveTex, texel, 0);   // emissive_color

    data.emissive_color = data2.xyz;

    return data;
}

// Integer texel for UV; clamps so texcoord==1 stays on the last texel (avoids out-of-range with floor).
ivec2 GBufferTexelCoord(vec2 texcoord, sampler2D sizeRefSampler)
{
    ivec2 dim = textureSize(sizeRefSampler, 0);
    vec2 f = texcoord * vec2(dim) - vec2_splat(1e-4);
    return clamp(ivec2(floor(f)), ivec2(0, 0), dim - ivec2(1, 1));
}

GBufferDataSubsurface DecodeGBufferSubsurface(
    vec2 texcoord,
    sampler2D subsurfaceTex)
{
    GBufferDataSubsurface data;
    // The nearest texel: its alpha packs the opacity with the shading model, which a filtered read would blend.
    vec4 data3 = texelFetch(subsurfaceTex, GBufferTexelCoord(texcoord, subsurfaceTex), 0);   // subsurface_color, subsurface_opacity and shading model

    data.subsurface_color = data3.xyz;
    vec2 opacity_and_model = DecodeGBufferSubsurfaceAlpha(data3.w);
    data.subsurface_opacity = opacity_and_model.x;
    data.foliage = opacity_and_model.y;

    return data;
}

GBufferDataSubsurface DecodeGBufferSubsurfaceTexel(
    ivec2 texel,
    sampler2D subsurfaceTex)
{
    GBufferDataSubsurface data;
    vec4 data3 = texelFetch(subsurfaceTex, texel, 0);   // subsurface_color, subsurface_opacity and shading model

    data.subsurface_color = data3.xyz;
    vec2 opacity_and_model = DecodeGBufferSubsurfaceAlpha(data3.w);
    data.subsurface_opacity = opacity_and_model.x;
    data.foliage = opacity_and_model.y;

    return data;
}

GBufferDataDepth DecodeGBufferDepth(
    vec2 texcoord,
    sampler2D depthTex) 
{
    GBufferDataDepth data;
    float deviceDepth = texture2D(depthTex, texcoord).x;

    data.depth = deviceDepth;
    data.depth01 = deviceDepth;

    return data;
}

GBufferDataDepth DecodeGBufferDepthLod(
    vec2 texcoord,
    sampler2D depthTex,
    float lod) 
{
    GBufferDataDepth data;
    float deviceDepth = texture2DLod(depthTex, texcoord, lod).x;

    data.depth = deviceDepth;
    data.depth01 = deviceDepth;

    return data;
}

GBufferDataDepth DecodeGBufferDepthTexel(
    ivec2 texel,
    sampler2D depthTex)
{
    GBufferDataDepth data;
    float deviceDepth = texelFetch(depthTex, texel, 0).x;

    data.depth = deviceDepth;
    data.depth01 = deviceDepth;

    return data;
}

// The G-buffer of one pixel from its attachments, decoded one by one: a pass can decode the attachments it needs
// first and the others only where it goes on (pbr_light).
GBufferData ConstructGBuffer(
    GBufferDataColorAndAO colorAndAO,
    GBufferDataNormalMetalRoughness normalMetalRoughness,
    GBufferDataEmissive emissive,
    GBufferDataSubsurface subsurface,
    GBufferDataDepth depth)
{
    GBufferData data;
    data.base_color = colorAndAO.base_color;
    data.ambient_occlusion = colorAndAO.ambient_occlusion;
    data.world_normal = normalMetalRoughness.world_normal;
    data.metallic = normalMetalRoughness.metallic;
    data.roughness = normalMetalRoughness.roughness;
    data.emissive_color = emissive.emissive_color;
    data.subsurface_color = subsurface.subsurface_color;
    data.subsurface_opacity = subsurface.subsurface_opacity;
    data.foliage = subsurface.foliage;
    data.depth01 = depth.depth01;
    data.depth = depth.depth;
    data.diffuse_color = ComputeDiffuseColor(data.base_color, data.metallic);
    data.specular_color = ComputeF0(0.5f, data.base_color, data.metallic);
    return data;
}

GBufferData DecodeGBuffer(vec2 texcoord, sampler2D tex0, sampler2D tex1, sampler2D tex2, sampler2D tex3, sampler2D tex4)
{
    return ConstructGBuffer(DecodeGBufferColorAndAO(texcoord, tex0),
                            DecodeGBufferNormalMetalRoughness(texcoord, tex1),
                            DecodeGBufferEmissive(texcoord, tex2),
                            DecodeGBufferSubsurface(texcoord, tex3),
                            DecodeGBufferDepth(texcoord, tex4));
}

// Deferred lighting: sample each G-buffer attachment at a single texel (no bilinear blend).
// At depth discontinuities, bilinear mixing of two surfaces yields a bogus "average" normal and material
// parameters, which makes GGX specular spike on one-pixel-wide silhouettes. texelFetch is the standard
// production fix (often described as "nearest" G-buffer sampling for lighting).
GBufferData DecodeGBufferTexel(
    ivec2 texel,
    sampler2D tex0,
    sampler2D tex1,
    sampler2D tex2,
    sampler2D tex3,
    sampler2D tex4)
{
    return ConstructGBuffer(DecodeGBufferColorAndAOTexel(texel, tex0),
                            DecodeGBufferNormalMetalRoughnessTexel(texel, tex1),
                            DecodeGBufferEmissiveTexel(texel, tex2),
                            DecodeGBufferSubsurfaceTexel(texel, tex3),
                            DecodeGBufferDepthTexel(texel, tex4));
}

// GeometricSpecularAA at G-buffer @p texel without screen derivatives: the normal's differences to its row and
// column partners in the 2x2 pixel quad, read from the G-buffer. The same values fine derivatives give, but no quad
// operation: valid where other pixels of the quad have already left (discard), whose values a derivative would read.
float GeometricSpecularAATexel(
    ivec2 texel,
    vec3 worldNormal,
    float perceptualRoughness,
    sampler2D normalMetalRoughnessTex)
{
    ivec2 lastTexel = textureSize(normalMetalRoughnessTex, 0) - ivec2(1, 1);
    ivec2 partner = min(texel ^ ivec2(1, 1), lastTexel);
    vec3 rowPartnerNormal = DecodeGBufferNormalMetalRoughnessTexel(ivec2(partner.x, texel.y), normalMetalRoughnessTex).world_normal;
    vec3 columnPartnerNormal = DecodeGBufferNormalMetalRoughnessTexel(ivec2(texel.x, partner.y), normalMetalRoughnessTex).world_normal;
    return GeometricSpecularAAFromDerivatives(rowPartnerNormal - worldNormal, columnPartnerNormal - worldNormal, perceptualRoughness);
}

// G-buffer texel for the current framebuffer pixel (assumes lighting pass viewport matches G-buffer size).
ivec2 GBufferTexelFromFragCoord(vec2 fragCoord, sampler2D dimSampler)
{
    ivec2 dim = textureSize(dimSampler, 0);
    ivec2 t = ivec2(floor(fragCoord));
    return clamp(t, ivec2(0, 0), dim - ivec2(1, 1));
}

// UV at texel center - use for depth rays / SSIL so they match the same pixel as texelFetch.
vec2 GBufferUvCenterFromTexel(ivec2 texel, sampler2D dimSampler)
{
    vec2 dim = vec2(textureSize(dimSampler, 0));
    return (vec2(texel) + vec2(0.5, 0.5)) / dim;
}

// clip.xy must come from the same texel as normal/depth: otherwise V = normalize(camera - P) disagrees with N
// from the G-buffer and GGX produces bright one-pixel rims on silhouettes.
vec3 ReconstructClipFromGBufferTexel(ivec2 texel, float clipSpaceDepth, sampler2D dimSampler)
{
    vec2 uv = GBufferUvCenterFromTexel(texel, dimSampler);
    return clipTransform(vec3(uv * 2.0 - 1.0, clipSpaceDepth));
}

/**
 * Simplified GBuffer decode for SSR and similar passes.
 * Only uses color, normal, and depth samplers.
 *
 * @param texcoord   Texture coordinates
 * @param colorTex   GBuffer color/ao texture (tex0)
 * @param normalTex  GBuffer normal/metallic/roughness texture (tex1)
 * @param depthTex   GBuffer depth texture (tex4)
 * @return           GBufferData with only fields that can be filled from these samplers
 */
GBufferData DecodeGBufferSimple(
    vec2 texcoord,
    sampler2D tex0,
    sampler2D tex1,
    sampler2D tex4) // depth texture    
{
    GBufferData data;
    GBufferDataColorAndAO data0 = DecodeGBufferColorAndAO(texcoord, tex0);
    GBufferDataNormalMetalRoughness data1 = DecodeGBufferNormalMetalRoughness(texcoord, tex1);
    GBufferDataDepth data4 = DecodeGBufferDepth(texcoord, tex4);

    data.base_color = data0.base_color;
    data.ambient_occlusion = data0.ambient_occlusion;
    data.world_normal = data1.world_normal;
    data.metallic = data1.metallic;
    data.roughness = data1.roughness;
    data.depth01 = data4.depth01;
    data.depth = data4.depth;
    data.diffuse_color = ComputeDiffuseColor(data.base_color, data.metallic);
    data.specular_color = ComputeF0(0.5f, data.base_color, data.metallic);
    // The following fields are not filled: emissive_color, subsurface_color, subsurface_opacity, foliage
    return data;
}



float BiasedNDotL(float NDotLWithoutSaturate )
{
    return saturate(NDotLWithoutSaturate * 1.08f - 0.08f);
}

float Square( float x )
{
    return x*x;
}

float Pow4( float x )
{
    float xx = x*x;
    return xx * xx;
}

vec2 Square( vec2 x )
{
    return x*x;
}

vec3 Square( vec3 x )
{
    return x*x;
}

vec4 Square( vec4 x )
{
    return x*x;
}

float Pow5( float x )
{
    float xx = x*x;
    return xx * xx * x;
}

vec2 Pow5( vec2 x )
{
    vec2 xx = x*x;
    return xx * xx * x;
}

vec3 Pow5( vec3 x )
{
    vec3 xx = x*x;
    return xx * xx * x;
}

vec4 Pow5( vec4 x )
{
    vec4 xx = x*x;
    return xx * xx * x;
}

float UnClampedPow(float X, float Y)
{
    return pow(X, Y);
}

float ClampedPow(float X,float Y)
{
    return pow(max(abs(X),0.000001f),Y);
}
float PhongShadingPow(float X, float Y)
{
    // The following clamping is done to prevent NaN being the result of the specular power computation.
    // Clamping has a minor performance cost.

    // In HLSL pow(a, b) is implemented as exp2(log2(a) * b).

    // For a=0 this becomes exp2(-inf * 0) = exp2(NaN) = NaN.

    // In order to avoid platform differences and rarely occuring image atrifacts we clamp the base.

    // Note: clamping the base, not the exponent, fixes the root cause, at a minor performance cost.

    return ClampedPow(X, Y);
}

struct BxDFContext
{
    float NoV;
    float NoL;
    float VoL;
    float NoH;
    float VoH;
    float XoV;
    float XoL;
    float XoH;
    float YoV;
    float YoL;
    float YoH;
};

// Unsaturated NoL/NoV so NoH/VoL stay consistent with N*H = (N*V + N*L) / |V+L|. Clamp cosines only
// where the microfacet model assumes the upper hemisphere.
void Init( inout BxDFContext Context, vec3 N, vec3 V, vec3 L )
{
    Context.NoL = dot(N, L);
    Context.NoV = dot(N, V);
    Context.VoL = dot(V, L);
    float LenHSq = max(2.0f + 2.0f * Context.VoL, 1e-8f);
    float InvLenH = inversesqrt(LenHSq);
    Context.NoH = saturate((Context.NoL + Context.NoV) * InvLenH);
    Context.VoH = saturate(InvLenH + InvLenH * Context.VoL);

    Context.XoV = 0.0f;
    Context.XoL = 0.0f;
    Context.XoH = 0.0f;
    Context.YoV = 0.0f;
    Context.YoL = 0.0f;
    Context.YoH = 0.0f;
}

void Init( inout BxDFContext Context, vec3 N, vec3 X, vec3 Y, vec3 V, vec3 L )
{
    Context.NoL = dot(N, L);
    Context.NoV = dot(N, V);
    Context.VoL = dot(V, L);
    float LenHSq = max(2.0f + 2.0f * Context.VoL, 1e-8f);
    float InvLenH = inversesqrt(LenHSq);
    Context.NoH = saturate((Context.NoL + Context.NoV) * InvLenH);
    Context.VoH = saturate(InvLenH + InvLenH * Context.VoL);

    Context.XoV = dot(X, V);
    Context.XoL = dot(X, L);
    Context.XoH = (Context.XoL + Context.XoV) * InvLenH;
    Context.YoV = dot(Y, V);
    Context.YoL = dot(Y, L);
    Context.YoH = (Context.YoL + Context.YoV) * InvLenH;
}

void InitMobile(inout BxDFContext Context, vec3 N, vec3 V, vec3 L, float NoL)
{
    Context.NoL = NoL;
    Context.NoV = dot(N, V);
    Context.VoL = dot(V, L);
    vec3 Hsum = V + L;
    float hLen2 = max(dot(Hsum, Hsum), 1e-8f);
    vec3 H = Hsum * inversesqrt(hLen2);
    Context.NoH = max(0.0f, dot(N, H));
    Context.VoH = max(0.0f, dot(V, H));

    Context.XoV = 0.0f;
    Context.XoL = 0.0f;
    Context.XoH = 0.0f;
    Context.YoV = 0.0f;
    Context.YoL = 0.0f;
    Context.YoH = 0.0f;
}

/*=============================================================================
    Area lights: the emitter's shape in the direct lighting. Returned by value: shaderc
    miscompiles out-parameters.
=============================================================================*/

/// What direct shading needs to know about a light's emitter (sphere and segment extents; no rect emitters).
struct AreaLight
{
    /// Sine of the half angle the emitting sphere subtends, reduced on rough surfaces. 0 for a point.
    float SphereSinAlpha;
    /// Cosine of the angle the emitting segment subtends. 1 without one.
    float LineCosSubtended;
    /// Unit direction the diffuse light arrives from.
    vec3 DiffuseL;
    /// Unit direction to the emitter point closest to the reflection ray.
    vec3 SpecularL;
    /// The clamped cosine the diffuse and specular terms take (horizon-wrapped by a sphere).
    float NoL;
    /// Inverse-squared falloff; 1 for a directional light.
    float Falloff;
};

/// A directional light: no extent, no falloff.
AreaLight MakeDirectionalAreaLight(vec3 N, vec3 L)
{
    AreaLight Light;
    Light.SphereSinAlpha = 0.0;
    Light.LineCosSubtended = 1.0;
    Light.DiffuseL = L;
    Light.SpecularL = L;
    Light.NoL = saturate(dot(N, L));
    Light.Falloff = 1.0;
    return Light;
}

/// The point of the segment Line0 - Line1 closest to the ray along the unit direction @p R.
vec3 ClosestPointLineToRay(vec3 Line0, vec3 Line1, float Length, vec3 R)
{
    vec3 Line01 = Line1 - Line0;
    float A = Length * Length;
    float B = dot(R, Line01);
    // A - B^2 >= 0 for a unit R; it reaches 0 only for a ray parallel to the segment.
    float t = saturate(dot(Line0, B * R - Line01) / max(A - B * B, 1e-8));
    return Line0 + t * Line01;
}

/**
 * A point or spot light's capsule emitter as direct shading sees it.
 * @param Roughness Perceptual roughness the specular lobe is evaluated at.
 */
AreaLight MakeCapsuleAreaLight(CapsuleLight Capsule, float Roughness, vec3 N, vec3 V)
{
    CapsuleIrradiance Irradiance = EvaluateCapsuleIrradiance(Capsule, N);
    AreaLight Light;
    Light.LineCosSubtended = Irradiance.CosSubtended;
    Light.DiffuseL = Irradiance.DiffuseL;
    Light.NoL = Irradiance.NoL;
    Light.Falloff = Irradiance.Falloff;
    // The highlight aims at the segment point closest to the reflection ray. A sphere keeps its
    // centre here; SphereMaxNoH folds its extent into the half vector instead.
    vec3 ToLight = Capsule.Line0;
    BRANCH
    if(Capsule.Length > 0.0)
    {
        ToLight = ClosestPointLineToRay(Capsule.Line0, Capsule.Line1, Capsule.Length, reflect(-V, N));
    }
    float InvDistance = inversesqrt(dot(ToLight, ToLight));
    Light.SpecularL = ToLight * InvDistance;
    // A rough lobe is already wide, so the sphere widens it less (by 1 - alpha).
    float Alpha = Roughness * Roughness;
    Light.SphereSinAlpha = saturate(Capsule.Radius * InvDistance * (1.0 - Alpha));
    return Light;
}

/**
 * The context of the direction inside the emitting sphere (sine half angle @p SinAlpha) that
 * maximizes N.H, refined by one Newton step, so the highlight reflects the whole sphere, not its
 * centre. The context is returned unchanged for a point.
 */
BxDFContext SphereMaxNoH(BxDFContext Context, float SinAlpha)
{
    BxDFContext Result = Context;
    if(SinAlpha > 0.0)
    {
        float CosAlpha = sqrt(1.0 - SinAlpha * SinAlpha);
        float RoL = 2.0 * Context.NoL * Context.NoV - Context.VoL;
        if(RoL >= CosAlpha)
        {
            // The reflection ray hits the sphere: the mirror direction is available.
            Result.NoH = 1.0;
            Result.VoH = abs(Context.NoV);
        }
        else
        {
            float InvLengthT = SinAlpha * inversesqrt(1.0 - RoL * RoL);
            float NoTr = InvLengthT * (Context.NoV - RoL * Context.NoL);
            float VoTr = InvLengthT * (2.0 * Context.NoV * Context.NoV - 1.0 - RoL * Context.VoL);
            // dot(cross(N, L), V): the out-of-plane axis of the Newton step.
            float NxLoV = sqrt(saturate(1.0 - Context.NoL * Context.NoL - Context.NoV * Context.NoV -
                                        Context.VoL * Context.VoL + 2.0 * Context.NoL * Context.NoV * Context.VoL));
            float NoBr = InvLengthT * NxLoV;
            float VoBr = InvLengthT * NxLoV * 2.0 * Context.NoV;
            float NoLVTr = Context.NoL * CosAlpha + Context.NoV + NoTr;
            float VoLVTr = Context.VoL * CosAlpha + 1.0 + VoTr;
            float p = NoBr * VoLVTr;
            float q = NoLVTr * VoLVTr;
            float s = VoBr * NoLVTr;
            float XNum = q * (-0.5 * p + 0.25 * VoBr * NoLVTr);
            float XDenom = p * p + s * (s - 2.0 * p) +
                           NoLVTr * ((Context.NoL * CosAlpha + Context.NoV) * VoLVTr * VoLVTr +
                                     q * (-0.5 * (VoLVTr + Context.VoL * CosAlpha) - 0.5));
            float TwoX1 = 2.0 * XNum / (XDenom * XDenom + XNum * XNum);
            float SinTheta = TwoX1 * XDenom;
            float CosTheta = 1.0 - TwoX1 * XNum;
            NoTr = CosTheta * NoTr + SinTheta * NoBr;
            VoTr = CosTheta * VoTr + SinTheta * VoBr;
            Result.NoL = Context.NoL * CosAlpha + NoTr;
            Result.VoL = clamp(Context.VoL * CosAlpha + VoTr, -1.0, 1.0);
            float InvLenH = inversesqrt(max(2.0 + 2.0 * Result.VoL, 1e-8));
            Result.NoH = saturate((Result.NoL + Context.NoV) * InvLenH);
            Result.VoH = saturate(InvLenH + InvLenH * Result.VoL);
        }
    }
    return Result;
}

/// The GGX alpha^2 of a lobe widened to cover a source of sine half angle @p SinAlpha.
float New_a2(float a2, float SinAlpha, float VoH)
{
    return a2 + 0.25 * SinAlpha * (3.0 * sqrt(a2) + SinAlpha) / (VoH + 0.001);
}

/**
 * The factor on GGX D (evaluated at @p a2) that keeps a widened highlight's
 * energy the light's - a larger source spreads the same light over a wider, dimmer highlight
 * instead of adding light.
 */
float EnergyNormalization(float a2, float VoH, AreaLight Light)
{
    float SphereA2 = a2;
    float Energy = 1.0;
    if(Light.SphereSinAlpha > 0.0)
    {
        SphereA2 = New_a2(a2, Light.SphereSinAlpha, VoH);
        Energy = a2 / SphereA2;
    }
    if(Light.LineCosSubtended < 1.0)
    {
        float LineCosTwoAlpha = Light.LineCosSubtended;
        float LineTanAlpha = sqrt((1.0001 - LineCosTwoAlpha) / max(1.0 + LineCosTwoAlpha, 1e-5));
        float LineA2 = New_a2(SphereA2, LineTanAlpha, VoH);
        Energy *= sqrt(SphereA2 / max(LineA2, 1e-5));
    }
    return Energy;
}


/*=============================================================================
    BRDF: Bidirectional reflectance distribution functions.
=============================================================================*/
// Physically based shading model
// parameterized with the below options

// E = Random sample for BRDF.
// N = Normal of the macro surface.
// H = Normal of the micro surface.
// V = View vector going from surface's position towards the view's origin.
// L = Light ray direction

// D = Microfacet NDF
// G = Shadowing and masking
// F = Fresnel

// Vis = G / (4*NoL*NoV)
// f = Microfacet specular BRDF = D*G*F / (4*NoL*NoV) = D*Vis*F

// Diffuse model
// 0: Lambert
// 1: Burley
// 2: Oren-Nayar
// 3: Gotanda
// 4: GGX_Rough
// Foliage's diffuse (FoliageShadingDirect) is Lambert's: keep it in step with a model changed here.
#define PHYSICAL_DIFFUSE	0

// Microfacet distribution function
// 0: Blinn
// 1: Beckmann
// 2: GGX
#define PHYSICAL_SPEC_D		2

// Geometric attenuation or shadowing
// 0: Implicit
// 1: Neumann
// 2: Kelemen
// 3: Schlick
// 4: Smith (matched to GGX)
// 5: SmithJointApprox
// 6: CookTorrance
// 7: Cloth
// 8: Asikhimin
// 9: Charlie
#define PHYSICAL_SPEC_V		5

// Fresnel
// 0: None
// 1: Schlick
// 2: Fresnel
#define PHYSICAL_SPEC_F		1


// Energy
// 0: None
// 1: Simple Analytical Fit(avoids building a table)
#define USE_ENERGY_CONSERVATION 1


#ifndef APPLY_AO_TO_DIRECT
#define APPLY_AO_TO_DIRECT 0
#endif

#define PI 3.1415926535
#define RECIP_PI (1.0 / PI)
#define RADIANS_PER_DEGREE 0.0174532925
#define DEGREES_PER_RADIAN 57.2957795

// Evaluate irradiance from SH coefficients (9 coeffs per channel) stored in 2D texture.
// Layout: texel (k, 0) = coeff k, rgb = channels R,G,B. Cosine lobe (Lambert) with A0=PI, A1=2*PI/3,
// A2=PI*0.25, each band's constant scaled by band_scale (x = band 0, y = band 1, z = band 2).
vec3 eval_irradiance_sh_scaled(sampler2D coeff_tex, vec3 N, vec3 band_scale)
{
    float x = N.x, y = N.y, z = N.z;
    float A0 = PI * band_scale.x, A1 = (2.0 * PI) / 3.0 * band_scale.y, A2 = PI * 0.25 * band_scale.z;
    float lobe[9];
    lobe[0] = A0 * 0.282095;
    lobe[1] = A1 * 0.488603 * y;
    lobe[2] = A1 * 0.488603 * z;
    lobe[3] = A1 * 0.488603 * x;
    lobe[4] = A2 * 1.092548 * x * z;
    lobe[5] = A2 * 1.092548 * y * z;
    lobe[6] = A2 * 1.092548 * x * y;
    lobe[7] = A2 * 0.315392 * (3.0 * z * z - 1.0);
    lobe[8] = A2 * 0.546274 * (x * x - y * y);
    vec3 irradiance = vec3(0.0, 0.0, 0.0);
    for(int k = 0; k < 9; k++)
        irradiance += texelFetch(coeff_tex, ivec2(k, 0), 0).rgb * lobe[k];
    return irradiance;
}

// Irradiance of the full cosine lobe around N.
vec3 eval_irradiance_sh(sampler2D coeff_tex, vec3 N)
{
    return eval_irradiance_sh_scaled(coeff_tex, N, vec3_splat(1.0));
}

/// The irradiance of the full cosine lobes around N (front) and around -N (back).
struct SHIrradianceBothSides
{
    vec3 front;
    vec3 back;
};

/// SHIrradianceBothSides from one read of the SH: the back's odd band (band 1) changes sign, its even bands do not.
/// Returned by value: shaderc miscompiles out-parameters.
SHIrradianceBothSides eval_irradiance_sh_both_sides(sampler2D coeff_tex, vec3 N)
{
    float x = N.x, y = N.y, z = N.z;
    float A0 = PI, A1 = (2.0 * PI) / 3.0, A2 = PI * 0.25;
    vec3 even = texelFetch(coeff_tex, ivec2(0, 0), 0).rgb * (A0 * 0.282095);
    vec3 odd = texelFetch(coeff_tex, ivec2(1, 0), 0).rgb * (A1 * 0.488603 * y) + texelFetch(coeff_tex, ivec2(2, 0), 0).rgb * (A1 * 0.488603 * z) +
               texelFetch(coeff_tex, ivec2(3, 0), 0).rgb * (A1 * 0.488603 * x);
    even += texelFetch(coeff_tex, ivec2(4, 0), 0).rgb * (A2 * 1.092548 * x * z) + texelFetch(coeff_tex, ivec2(5, 0), 0).rgb * (A2 * 1.092548 * y * z) +
            texelFetch(coeff_tex, ivec2(6, 0), 0).rgb * (A2 * 1.092548 * x * y) +
            texelFetch(coeff_tex, ivec2(7, 0), 0).rgb * (A2 * 0.315392 * (3.0 * z * z - 1.0)) +
            texelFetch(coeff_tex, ivec2(8, 0), 0).rgb * (A2 * 0.546274 * (x * x - y * y));
    SHIrradianceBothSides result;
    result.front = even + odd;
    result.back = even - odd;
    return result;
}

/// The band factors of eval_irradiance_sh_cone: the cosine lobe restricted to the cone whose cosine-weighted solid
/// angle is @p visibility.
vec3 sh_cone_band_scale(float visibility)
{
    float cos_aperture = sqrt(saturate(1.0 - visibility));
    float sin2_aperture = 1.0 - cos_aperture * cos_aperture;
    return vec3(sin2_aperture,
                1.0 - cos_aperture * cos_aperture * cos_aperture,
                sin2_aperture * (1.0 + 3.0 * cos_aperture * cos_aperture));
}

/// Irradiance over a visibility cone: the cosine lobe around @p axis restricted to the cone
/// whose cosine-weighted solid angle is @p visibility, i.e. AO = sin^2(aperture). Relative to the full lobe the zonal factors are
/// Z0 = sin^2 a, Z1 = 1 - cos^3 a and Z2 = sin^2 a (1 + 3 cos^2 a): band 0 carries exactly the
/// visibility, so a uniform environment returns AO * E, and the higher bands keep more of the
/// light arriving along the axis than a plain AO multiply does.
vec3 eval_irradiance_sh_cone(sampler2D coeff_tex, vec3 axis, float visibility)
{
    return max(eval_irradiance_sh_scaled(coeff_tex, axis, sh_cone_band_scale(visibility)), vec3_splat(0.0));
}

// Evaluate environment RADIANCE L(dir) from the same SH coefficients used by
// eval_irradiance_sh, but WITHOUT the cosine-lobe convolution constants (A_l). This is
// the raw radiance reconstruction L(dir) = sum_k coeff_k * Y_k(dir) and is the value a
// ray "sees" along an arbitrary direction (used as the screen-space miss fallback so a
// trace that escapes geometry still integrates the environment instead of a hole).
// SH radiance can ring negative; clamp to a non-negative value.
vec3 eval_radiance_sh(sampler2D coeff_tex, vec3 dir)
{
    float x = dir.x, y = dir.y, z = dir.z;
    float basis[9];
    basis[0] = 0.282095;
    basis[1] = 0.488603 * y;
    basis[2] = 0.488603 * z;
    basis[3] = 0.488603 * x;
    basis[4] = 1.092548 * x * z;
    basis[5] = 1.092548 * y * z;
    basis[6] = 1.092548 * x * y;
    basis[7] = 0.315392 * (3.0 * z * z - 1.0);
    basis[8] = 0.546274 * (x * x - y * y);
    vec3 radiance = vec3(0.0, 0.0, 0.0);
    for(int k = 0; k < 9; k++)
        radiance += texelFetch(coeff_tex, ivec2(k, 0), 0).rgb * basis[k];
    return max(radiance, vec3_splat(0.0));
}

/// The band factors of eval_radiance_sh_lobe: the zonal factors of the GGX reflected-direction
/// distribution of perceptual @p roughness at normal incidence (the split-sum assumption the
/// prefiltered probes make), measured by importance sampling it (the specular_occlusion_lut lobe)
/// and fitted as rational functions of alpha: max error 0.004 in band 1, 0.01 in band 2. A mirror
/// reads the SH radiance itself; alpha 1 gives 0.63 / 0.19 (a cosine lobe: 0.67 / 0.25).
vec3 sh_lobe_band_scale(float roughness)
{
    float alpha = roughness * roughness;
    float alpha_squared = alpha * alpha;
    float band1 = (1.0 + 0.32098 * alpha + 4.57985 * alpha_squared) / (1.0 + 0.69684 * alpha + 7.67135 * alpha_squared);
    float band2 = (1.0 - 0.19861 * alpha + 1.21497 * alpha_squared) / (1.0 + 0.81477 * alpha + 9.02891 * alpha_squared);
    // eval_irradiance_sh_scaled weights band l by its cosine constant A_l; divide it out.
    return vec3(1.0, band1, band2) / vec3(PI, (2.0 * PI) / 3.0, PI * 0.25);
}

/// Environment radiance prefiltered by the GGX lobe of perceptual @p roughness around @p dir -
/// what a reflection sees of the environment where no probe covers it (the sky light fills that
/// weight).
vec3 eval_radiance_sh_lobe(sampler2D coeff_tex, vec3 dir, float roughness)
{
    return max(eval_irradiance_sh_scaled(coeff_tex, dir, sh_lobe_band_scale(roughness)), vec3_splat(0.0));
}

// 0 in the "_low_detail" indirect programs, which the pipeline picks when the run's limits leave the detail out
// (feature_limits::detailed_indirect_lighting): eval_sh_cone_and_lobe stops at the first two SH bands, and pbr_indirect
// (fs_pbr_lighting.sh) skips the background.
#ifndef PBR_INDIRECT_DETAIL
#define PBR_INDIRECT_DETAIL 1
#endif

/// The two environment SH terms of the indirect lighting.
struct SHIndirectTerms
{
    /// eval_irradiance_sh_cone of the diffuse axis.
    vec3 irradiance;
    /// eval_radiance_sh_lobe of the specular direction.
    vec3 radiance;
};

/// eval_irradiance_sh_cone and eval_radiance_sh_lobe together, each coefficient fetched once and used at once. Two
/// separate evaluations read the same nine coefficients: the compiler shares the fetches and keeps all nine live from
/// the first evaluation to the second, which pushes the indirect lighting shader past a phone GPU's register budget
/// (5-7x slower on a Mali-G78).
SHIndirectTerms eval_sh_cone_and_lobe(sampler2D coeff_tex, vec3 axis, float visibility, vec3 dir, float roughness)
{
    // The cosine constants A_l times each term's band factors, as eval_irradiance_sh_scaled weights them.
    vec3 cone = vec3(PI, (2.0 * PI) / 3.0, PI * 0.25) * sh_cone_band_scale(visibility);
    vec3 lobe = vec3(PI, (2.0 * PI) / 3.0, PI * 0.25) * sh_lobe_band_scale(roughness);
    SHIndirectTerms terms;
    vec3 c = texelFetch(coeff_tex, ivec2(0, 0), 0).rgb;
    terms.irradiance = c * (cone.x * 0.282095);
    terms.radiance = c * (lobe.x * 0.282095);
    c = texelFetch(coeff_tex, ivec2(1, 0), 0).rgb;
    terms.irradiance += c * (cone.y * 0.488603 * axis.y);
    terms.radiance += c * (lobe.y * 0.488603 * dir.y);
    c = texelFetch(coeff_tex, ivec2(2, 0), 0).rgb;
    terms.irradiance += c * (cone.y * 0.488603 * axis.z);
    terms.radiance += c * (lobe.y * 0.488603 * dir.z);
    c = texelFetch(coeff_tex, ivec2(3, 0), 0).rgb;
    terms.irradiance += c * (cone.y * 0.488603 * axis.x);
    terms.radiance += c * (lobe.y * 0.488603 * dir.x);
#if PBR_INDIRECT_DETAIL
    c = texelFetch(coeff_tex, ivec2(4, 0), 0).rgb;
    terms.irradiance += c * (cone.z * 1.092548 * axis.x * axis.z);
    terms.radiance += c * (lobe.z * 1.092548 * dir.x * dir.z);
    c = texelFetch(coeff_tex, ivec2(5, 0), 0).rgb;
    terms.irradiance += c * (cone.z * 1.092548 * axis.y * axis.z);
    terms.radiance += c * (lobe.z * 1.092548 * dir.y * dir.z);
    c = texelFetch(coeff_tex, ivec2(6, 0), 0).rgb;
    terms.irradiance += c * (cone.z * 1.092548 * axis.x * axis.y);
    terms.radiance += c * (lobe.z * 1.092548 * dir.x * dir.y);
    c = texelFetch(coeff_tex, ivec2(7, 0), 0).rgb;
    terms.irradiance += c * (cone.z * 0.315392 * (3.0 * axis.z * axis.z - 1.0));
    terms.radiance += c * (lobe.z * 0.315392 * (3.0 * dir.z * dir.z - 1.0));
    c = texelFetch(coeff_tex, ivec2(8, 0), 0).rgb;
    terms.irradiance += c * (cone.z * 0.546274 * (axis.x * axis.x - axis.y * axis.y));
    terms.radiance += c * (lobe.z * 0.546274 * (dir.x * dir.x - dir.y * dir.y));
#endif
    terms.irradiance = max(terms.irradiance, vec3_splat(0.0));
    terms.radiance = max(terms.radiance, vec3_splat(0.0));
    return terms;
}

/*=============================================================================
    BRDF: Diffuse functions.
=============================================================================*/
vec3 Diffuse_Lambert( vec3 DiffuseColor )
{
    return DiffuseColor * RECIP_PI;
}

vec3 Diffuse_Burley( vec3 DiffuseColor, float Roughness, float NoV, float NoL, float VoH )
{
    float FD90 = 0.5f + 2.0f * VoH * VoH * Roughness;
    float FdV = 1.0f + (FD90 - 1.0f) * Pow5( 1.0f - NoV );
    float FdL = 1.0f + (FD90 - 1.0f) * Pow5( 1.0f - NoL );
    return DiffuseColor * ( (1.0f / PI) * FdV * FdL );
}

vec3 Diffuse_OrenNayar( vec3 DiffuseColor, float Roughness, float NoV, float NoL, float VoH )
{
    float a = Roughness * Roughness;
    float s = a;// / ( 1.29 + 0.5 * a );
    float s2 = s * s;
    float VoL = 2.0f * VoH * VoH - 1.0f;		// double angle identity
    float Cosri = VoL - NoV * NoL;
    float C1 = 1.0f - 0.5f * s2 / (s2 + 0.33f);
    float C2 = 0.45f * s2 / (s2 + 0.09f) * Cosri * ( Cosri >= 0.0f ? rcp( max( NoL, NoV ) ) : 1.0f );
    return DiffuseColor / PI * ( C1 + C2 ) * ( 1 + Roughness * 0.5f );
}

vec3 Diffuse_Gotanda( vec3 DiffuseColor, float Roughness, float NoV, float NoL, float VoH )
{
    float a = Roughness * Roughness;
    float a2 = a * a;
    float F0 = 0.04;
    float VoL = 2 * VoH * VoH - 1;		// double angle identity
    float Cosri = VoL - NoV * NoL;
#if 1
    float a2_13 = a2 + 1.36053;
    float Fr = ( 1 - ( 0.542026*a2 + 0.303573*a ) / a2_13 ) * ( 1 - pow( 1 - NoV, 5 - 4*a2 ) / a2_13 ) * ( ( -0.733996*a2*a + 1.50912*a2 - 1.16402*a ) * pow( 1 - NoV, 1 + rcp(39*a2*a2+1) ) + 1 );
    //float Fr = ( 1 - 0.36 * a ) * ( 1 - pow( 1 - NoV, 5 - 4*a2 ) / a2_13 ) * ( -2.5 * Roughness * ( 1 - NoV ) + 1 );
    float Lm = ( max( 1 - 2*a, 0 ) * ( 1 - Pow5( 1 - NoL ) ) + min( 2*a, 1 ) ) * ( 1 - 0.5*a * (NoL - 1) ) * NoL;
    float Vd = ( a2 / ( (a2 + 0.09) * (1.31072 + 0.995584 * NoV) ) ) * ( 1 - pow( 1 - NoL, ( 1 - 0.3726732 * NoV * NoV ) / ( 0.188566 + 0.38841 * NoV ) ) );
    float Bp = Cosri < 0 ? 1.4 * NoV * NoL * Cosri : Cosri;
    float Lr = (21.0 / 20.0) * (1 - F0) * ( Fr * Lm + Vd + Bp );
    return DiffuseColor / PI * Lr;
#else
    float a2_13 = a2 + 1.36053;
    float Fr = ( 1 - ( 0.542026*a2 + 0.303573*a ) / a2_13 ) * ( 1 - pow( 1 - NoV, 5 - 4*a2 ) / a2_13 ) * ( ( -0.733996*a2*a + 1.50912*a2 - 1.16402*a ) * pow( 1 - NoV, 1 + rcp(39*a2*a2+1) ) + 1 );
    float Lm = ( max( 1 - 2*a, 0 ) * ( 1 - Pow5( 1 - NoL ) ) + min( 2*a, 1 ) ) * ( 1 - 0.5*a + 0.5*a * NoL );
    float Vd = ( a2 / ( (a2 + 0.09) * (1.31072 + 0.995584 * NoV) ) ) * ( 1 - pow( 1 - NoL, ( 1 - 0.3726732 * NoV * NoV ) / ( 0.188566 + 0.38841 * NoV ) ) );
    float Bp = Cosri < 0 ? 1.4 * NoV * Cosri : Cosri / max( NoL, 1e-8 );
    float Lr = (21.0 / 20.0) * (1 - F0) * ( Fr * Lm + Vd + Bp );
    return DiffuseColor / PI * Lr;
#endif
}

// EON: an energy-preserving rough diffuse BRDF built on the Oren-Nayar model.
vec3 Diffuse_EON( vec3 DiffuseColor, float Roughness, float NoV, float NoL, float VoL )
{
	// Albedo inversion for EON model to maintain a consistent color with lambert
	vec3 Rho = DiffuseColor * (1.0 + (0.189468 - 0.189468 * DiffuseColor) * Roughness);

	// This is the main shaping term of the Oren-Nayar model, in its FON (Fujii Oren-Nayar) form
	float S = VoL - NoV * NoL;
	float SOverT = max(S * rcp(max(1e-6, max(NoV, NoL))), S);
	const float constant1_FON = 0.5f - 2.0f / (3.0f * PI);
	// AF = rcp(1 + Roughness * constant1_FON) is nearly a straight line, so approximate it as such
	float AF = 1 - Roughness * (1 - 1 / (1 + constant1_FON));
	float f_ss = AF * (1 + Roughness * SOverT);

	// First order approximation of G / pi: 4th order is a bit too heavy, first order seems to work just as well
	const float g1 = 0.262048f;
	float GoverPi_V = g1 - g1 * NoV;
	// Use (1 - Eo) only as a non-reciprocal approach to energy conservation
	float f_ms = 1.0f - AF * (1 + Roughness * GoverPi_V);
	// The multiple-scattering albedo Rho_ms is approximated as just Rho^2
	return Rho * (f_ss + Rho * f_ms) * (1.0 / PI);
}

#define ROUGH_DIFFUSE_BRDF_VERSION 2
// This models a rough surface that has a GGX NDF where each microfacet has a lambertian response. Various models have been proposed
// to try and approximate this behavior.
vec3 Diffuse_GGX_Rough( vec3 DiffuseColor, float Roughness, float NoV, float NoL, float VoH, float NoH, float RetroReflectivityWeight )
{
	// We saturate each input to avoid out of range negative values which would result in weird darkening at the edge of meshes (resulting from tangent space interpolation).
	NoV = saturate(NoV);
	NoL = saturate(NoL);
	VoH = saturate(VoH);
	NoH = saturate(NoH);
#if ROUGH_DIFFUSE_BRDF_VERSION == 3
	// It turns out the EON model in the range [0, 0.4] is nearly a perfect match to a ground truth
	// simulation of diffuse microfacets oriented with a GGX NDF.
	float VoL = 2 * VoH * VoH - 1;		// double angle identity to keep signature above consistent with other models
	return Diffuse_EON(DiffuseColor, RetroReflectivityWeight * Roughness * 0.4, NoV, NoL, VoL);
#elif ROUGH_DIFFUSE_BRDF_VERSION == 2
	// Multiscattering rough diffuse: a smooth-to-rough single-scattering blend plus a multiple-scattering term.
	Roughness *= RetroReflectivityWeight;
	float Alpha = Roughness * Roughness;
	// FSmooth is a plain lambertian for the Roughness=0 limit: the energy balance between diffuse and spec is
	// handled outside this function.
	float FSmooth = 1;
	float Scale = max(0.55 - 0.2 * Roughness, 1.25 - 1.6 * Roughness);
	float Bias = saturate(4 * Alpha);
	float FRough = Scale * (NoH + Bias) * rcp(NoH + 0.025) * VoH * VoH;
	float DiffuseSS = mix(FSmooth, FRough, Roughness);
	float DiffuseMS = Alpha * 0.38;
	return (1 / PI) * DiffuseColor * (DiffuseSS + DiffuseMS);
#else
	// Rough diffuse: a smooth-to-rough response plus a retro reflectivity lobe, faded out for area lights to avoid
	// visual artefacts.
	float a2 = Pow4(Roughness);
	// a2 = 2 / ( 1 + exp2( 18 * g )
	float g = saturate( (1.0 / 18.0) * log2( 2 * rcp(a2) - 1 ) );

	float F0 = VoH + Pow5( 1 - VoH );
	float FdV = 1 - 0.75 * Pow5( 1 - NoV );
	float FdL = 1 - 0.75 * Pow5( 1 - NoL );

	// Rough (F0) to smooth (FdV * FdL) response interpolation
	float Fd = mix( F0, FdV * FdL, saturate( 2.2 * g - 0.5 ) );

	// Retro reflectivity contribution.
	float Fb = ( (34.5 * g - 59 ) * g + 24.5 ) * VoH * exp2( -max( 73.2 * g - 21.2, 8.9 ) * sqrt( NoH ) );
	// It fades out when lights become area lights in order to avoid visual artefacts.
	Fb *= RetroReflectivityWeight;

	float Lobe = (1 / PI) * (Fd + Fb);

	// We clamp the BRDF lobe value to an arbitrary value of 1 to get some practical benefits at high roughness:
	// - This is to avoid too bright edges when using normal map on a mesh and the local bases, L, N and V ends up in an top emisphere setup.
	// - This maintains the full proper rough look of a sphere when not using normal maps.
	// - This also fixes the furnace test returning too much energy at the edge of a mesh.
	Lobe = min(1.0, Lobe);

	return DiffuseColor * Lobe;
#endif
}

vec3 Diffuse( vec3 DiffuseColor, float Roughness, float NoV, float NoL, float VoH, float NoH, float RetroReflectivityWeight )
{
#if   PHYSICAL_DIFFUSE == 0
    return Diffuse_Lambert( DiffuseColor );
#elif PHYSICAL_DIFFUSE == 1
    return Diffuse_Burley( DiffuseColor, Roughness, NoV, NoL, VoH );
#elif PHYSICAL_DIFFUSE == 2
    return Diffuse_OrenNayar( DiffuseColor, Roughness, NoV, NoL, VoH );
#elif PHYSICAL_DIFFUSE == 3
    return Diffuse_Gotanda( DiffuseColor, Roughness, NoV, NoL, VoH );
#elif PHYSICAL_DIFFUSE == 4
    return Diffuse_GGX_Rough( DiffuseColor, Roughness, NoV, NoL, VoH, NoH, RetroReflectivityWeight );
#endif
}

/*=============================================================================
    BRDF: Distribution functions.
=============================================================================*/

float D_Blinn( float Roughness, float NoH )
{
    float m = Roughness * Roughness;
    float m2 = m * m;
    float n = 2.0f / m2 - 2.0f;
    return (n+2) / (2.0f*PI) * PhongShadingPow( NoH, n );		// 1 mad, 1 exp, 1 mul, 1 log
}

float D_Beckmann( float Roughness, float NoH )
{
    float m = Roughness * Roughness;
    float m2 = m * m;
    float NoH2 = NoH * NoH;
    return exp( (NoH2 - 1.0f) / (m2 * NoH2) ) / ( PI * m2 * NoH2 * NoH2 );
}

// GGX / Trowbridge-Reitz
float D_GGX( float Roughness, float NoH )
{
    float m = Roughness * Roughness;
    float m2 = m * m;
    float d = ( NoH * m2 - NoH ) * NoH + 1.0f;	// 2 mad
    return m2 / ( PI*d*d );					// 4 mul, 1 rcp
}

// Anisotropic GGX
float D_GGXaniso( float RoughnessX, float RoughnessY, float NoH, vec3 H, vec3 X, vec3 Y )
{
    float mx = RoughnessX * RoughnessX;
    float my = RoughnessY * RoughnessY;
    float XoH = dot( X, H );
    float YoH = dot( Y, H );
    float d = XoH*XoH / (mx*mx) + YoH*YoH / (my*my) + NoH*NoH;
    return 1.0f / ( PI * mx*my * d*d );
}

float Distribution( float Roughness, float NoH )
{
#if   PHYSICAL_SPEC_D == 0
    return D_Blinn( Roughness, NoH );
#elif PHYSICAL_SPEC_D == 1
    return D_Beckmann( Roughness, NoH );
#elif PHYSICAL_SPEC_D == 2
    return D_GGX( Roughness, NoH );
#endif
}

/*=============================================================================
    BRDF: Visibility functions.
=============================================================================*/

float Vis_Implicit( )
{
    return 0.25f;
}

float Vis_Neumann( float NoV, float NoL )
{
    return 1.0f / ( 4.0f * max( NoL, NoV ) );
}

float Vis_Kelemen( float VoH )
{
    // +1e-5 to prevent NaN when VoH == 0
    return rcp( 4.0f * VoH * VoH + 1e-5 );
}

// Tuned to match behavior of the Smith term (Vis_Smith)
float Vis_Schlick( float Roughness, float NoV, float NoL )
{
    float k = Square( Roughness ) * 0.5f;
    float Vis_SchlickV = NoV * (1.0f - k) + k;
    float Vis_SchlickL = NoL * (1.0f - k) + k;
    return 0.25f / ( Vis_SchlickV * Vis_SchlickL );
}

// Smith term for GGX, modified to be less "hot" for small roughness values
float Vis_Smith( float Roughness, float NoV, float NoL )
{
    float a = Square( Roughness );
    float a2 = a*a;

    float Vis_SmithV = NoV + sqrt( NoV * (NoV - NoV * a2) + a2 );
    float Vis_SmithL = NoL + sqrt( NoL * (NoL - NoL * a2) + a2 );
    return rcp( Vis_SmithV * Vis_SmithL );
}

// Appoximation of joint Smith term for GGX
float Vis_SmithJointApprox( float Roughness, float NoV, float NoL )
{
    float a = Square( Roughness );
    float Vis_SmithV = NoL * ( NoV * ( 1.0f - a ) + a );
    float Vis_SmithL = NoV * ( NoL * ( 1.0f - a ) + a );
    return 0.5f * rcp( Vis_SmithV + Vis_SmithL );
}

float Vis_CookTorrance(float Roughness, float NoV, float NoL, float VoH, float NoH )
{
    // Original Cook-Torrance geometric attenuation.
    // The G term does not depend on roughness; roughness enters via the NDF (D term).
    // Vis = G / (4 * NoV * NoL) to match the other Vis_* functions.
    // Guard against division by zero at the terminator (NoL=0).
    float G = min(1.0f, min((2.0f * NoH * NoV) / VoH, (2.0f * NoH * NoL) / VoH));
    return G / (4.0f * max(NoV * NoL, 1e-8f));
}


float Vis_Cloth( float NoV, float NoL )
{
    return rcp( 4 * ( NoL + NoV - NoL * NoV ) );
}

// The Charlie sheen visibility's fitted L(x) term, its coefficients interpolated over roughness.
float Vis_Charlie_L(float x, float r)
{
    r = saturate(r);
    r = 1.0 - (1. - r) * (1. - r);

    float a = mix(25.3245 , 21.5473 , r);
    float b = mix( 3.32435,  3.82987, r);
    float c = mix( 0.16801,  0.19823, r);
    float d = mix(-1.27393, -1.97760, r);
    float e = mix(-4.85967, -4.32054, r);

    return a * rcp( (1 + b * pow(x, c)) + d * x + e);
}
float Vis_Charlie(float Roughness, float NoV, float NoL)
{
    float VisV = NoV < 0.5 ? exp(Vis_Charlie_L(NoV, Roughness)) : exp(2 * Vis_Charlie_L(0.5, Roughness) - Vis_Charlie_L(1 - NoV, Roughness));
    float VisL = NoL < 0.5 ? exp(Vis_Charlie_L(NoL, Roughness)) : exp(2 * Vis_Charlie_L(0.5, Roughness) - Vis_Charlie_L(1 - NoL, Roughness));

    return rcp(((1 + VisV + VisL) * (4 * NoV * NoL)));
}

float Vis_Ashikhmin(float NoV, float NoL)
{
    return rcp(4 * (NoL + NoV - NoL * NoV));
}

// Vis = G / (4*NoL*NoV)
float Visibility( float Roughness, float NoV, float NoL, float VoH, float NoH )
{
#if   PHYSICAL_SPEC_V == 0
    return Vis_Implicit( );
#elif PHYSICAL_SPEC_V == 1
    return Vis_Neumann( NoV, NoL );
#elif PHYSICAL_SPEC_V == 2
    return Vis_Kelemen( VoH );
#elif PHYSICAL_SPEC_V == 3
    return Vis_Schlick( Roughness, NoV, NoL );
#elif PHYSICAL_SPEC_V == 4
    return Vis_Smith( Roughness, NoV, NoL );
#elif PHYSICAL_SPEC_V == 5
    return Vis_SmithJointApprox( Roughness, NoV, NoL );
#elif PHYSICAL_SPEC_V == 6
    return Vis_CookTorrance( Roughness, NoV, NoL, VoH, NoH );
#elif PHYSICAL_SPEC_V == 7
    return Vis_Cloth( NoV, NoL );
#elif PHYSICAL_SPEC_V == 8
    return Vis_Ashikhmin( NoV, NoL );
#elif PHYSICAL_SPEC_V == 9
    return Vis_Charlie( Roughness, NoV, NoL );
#endif
}

/*=============================================================================
    BRDF: Fresnel functions.
=============================================================================*/
vec3 F_None( vec3 SpecularColor )
{
    return SpecularColor;
}

vec3 F_Schlick( vec3 SpecularColor, float VoH )
{
    float Fc = Pow5( 1.0f - VoH );					// 1 sub, 3 mul
    //return Fc + (1 - Fc) * SpecularColor;		// 1 add, 3 mad

    // Anything less than 2% is physically impossible and is instead considered to be shadowing
    return F0RGBToMicroOcclusion(SpecularColor) * Fc + (1.0f - Fc) * SpecularColor;
}

vec3 F_Fresnel( vec3 SpecularColor, float VoH )
{

    vec3 SpecularColorSqrt = sqrt( clamp( SpecularColor, vec3(0.0f, 0.0f, 0.0f), vec3(0.99f, 0.99f, 0.99f) ) );
    vec3 n = ( 1.0f + SpecularColorSqrt ) / ( 1.0f - SpecularColorSqrt );
    vec3 g = sqrt( n*n + VoH*VoH - 1.0f );
    return 0.5f * Square( (g - VoH) / (g + VoH) ) * ( 1.0f + Square( ((g+VoH)*VoH - 1.0f) / ((g-VoH)*VoH + 1.0f) ) );
}

vec3 F_AdobeF82(vec3 F0, vec3 F82, float VoH)
{
    // Schlick Fresnel with an edge tint: F82 is the reflectance near 82 degrees (cos theta = 1/7).
    // The constants below are derived by just constant folding the terms dependent on CosThetaMax=1/7
    float Fc = Pow5(1 - VoH);
    float K = 49.0 / 46656.0;
    vec3 b = (K - K * F82) * (7776.0 + 9031.0 * F0);
    return saturate(F0 + Fc * ((1 - F0) - b * (VoH - VoH * VoH)));
}
// ----------------------------------------------------------------------------

vec3 F_Roughness(vec3 SpecularColor, float Roughness, float VoH)
{
    // Sclick using roughness to attenuate fresnel.
    return (SpecularColor + (max(vec3(1.0f-Roughness, 1.0f-Roughness, 1.0f-Roughness), SpecularColor) - SpecularColor) * pow((1.0f - VoH), 5.0f));
}


vec3 Fresnel( vec3 SpecularColor, float VoH )
{
#if   PHYSICAL_SPEC_F == 0
    return F_None( SpecularColor );
#elif PHYSICAL_SPEC_F == 1
    return F_Schlick( SpecularColor, VoH );
#elif PHYSICAL_SPEC_F == 2
    return F_Fresnel( SpecularColor, VoH );
#endif
}

/*=============================================================================
    BRDF: Env functions.
=============================================================================*/
vec3 EnvBRDF(vec3 F0, vec3 F90, float Roughness, float NoV, sampler2D BRDFIntegrationMap)
{
    // Importance sampled preintegrated G * F
    vec2 AB = texture2DLod( BRDFIntegrationMap, vec2( NoV, Roughness ), 0 ).xy;
    vec3 GF = F0 * AB.x + F90 * AB.y;
    return GF;
}

vec3 EnvBRDF( vec3 SpecularColor, float Roughness, float NoV, sampler2D BRDFIntegrationMap )
{
    // Anything less than 2% is physically impossible and is instead considered to be shadowing
    // Note: a SpecularColor of 0 then reflects nothing, not even at grazing angles
    float F90 = F0RGBToMicroOcclusion(SpecularColor);

    return EnvBRDF(SpecularColor, vec3_splat(F90), Roughness, NoV, BRDFIntegrationMap);
}


vec2 EnvBRDFApproxLazarov(float Roughness, float NoV)
{
    // Analytic fit of the preintegrated environment BRDF (A, B), adapted to fit our G term.
    const vec4 c0 = vec4(-1, -0.0275, -0.572, 0.022);
    const vec4 c1 = vec4(1, 0.0425, 1.04, -0.04);
    vec4 r = Roughness * c0 + c1;
    float a004 = min(r.x * r.x, exp2(-9.28 * NoV)) * r.x + r.y;
    vec2 AB = vec2(-1.04, 1.04) * a004 + r.zw;
    return AB;
}


vec3 EnvBRDFApprox(vec3 F0, vec3 F90, float Roughness, float NoV)
{
    vec2 AB = EnvBRDFApproxLazarov(Roughness, NoV);
    return F0 * AB.x + F90 * AB.y;
}


vec3 EnvBRDFApprox( vec3 SpecularColor, float Roughness, float NoV )
{
    // Anything less than 2% is physically impossible and is instead considered to be shadowing
    // Note: a SpecularColor of 0 then reflects nothing, not even at grazing angles
    float F90 = F0RGBToMicroOcclusion(SpecularColor);

    return EnvBRDFApprox(SpecularColor, vec3_splat(F90), Roughness, NoV);
}

float EnvBRDFApproxNonmetal( float Roughness, float NoV )
{
    // Same as EnvBRDFApprox( 0.04, Roughness, NoV )
    const vec2 c0 = vec2( -1, -0.0275 );
    const vec2 c1 = vec2( 1, 0.0425 );
    vec2 r = Roughness * c0 + c1;
    return min( r.x * r.x, exp2( -9.28 * NoV ) ) * r.x + r.y;
}

void EnvBRDFApproxFullyRough(inout vec3 DiffuseColor, inout vec3 SpecularColor)
{
    // Factors derived from EnvBRDFApprox( SpecularColor, 1, 1 ) == SpecularColor * 0.4524 - 0.0024
    DiffuseColor += SpecularColor * 0.45;
    SpecularColor = vec3_splat(0);
    // We do not modify Roughness here as this is done differently at different places.
}
void EnvBRDFApproxFullyRough(inout vec3 DiffuseColor, inout float SpecularColor)
{
    DiffuseColor += SpecularColor * 0.45;
    SpecularColor = 0;
}
void EnvBRDFApproxFullyRough(inout vec3 DiffuseColor, inout vec3 F0, inout vec3 F90)
{
    DiffuseColor += F0 * 0.45;
    F0 = F90 = vec3_splat(0);
}


vec3 GetEnvBRDF(vec3 SpecularColor, float Roughness, float NoV, sampler2D BRDFIntegrationMap)
{
#if FULLY_ROUGH
    return vec3_splat(0.0f);
#elif MOBILE_USE_PREINTEGRATED_GF
    return EnvBRDF(SpecularColor, Roughness, NoV, BRDFIntegrationMap);
#elif NONMETAL
    // If nothing is hooked up to Metalic and Specular,
    // then defaults are the same as a non-metal,
    // so this define is safe.
    return EnvBRDFApproxNonmetal(Roughness, NoV).xxx;
#else
    return EnvBRDFApprox(SpecularColor, Roughness, NoV);
#endif
}

float GetSpecularOcclusion(float NoV, float RoughnessSq, float AO)
{
    return saturate( pow( NoV + AO, RoughnessSq ) - 1 + AO );
}

vec2 GGXEnergyLookup(float Roughness, float NoV)
{
#if USE_ENERGY_CONSERVATION == 1
    float r = Roughness;
    float c = NoV;
    float E = 1.0 - saturate(pow(r, c / r) * ((r * c + 0.0266916) / (0.466495 + c)));
    float Ef = Pow5(1 - c) * pow(2.36651 * pow(c, 4.7703 * r) + 0.0387332, r);
    return vec2(E, Ef);
#else
    return vec2(1, 0);
#endif
}

float DiffuseEnergyLookup(float Roughness, float NoV)
{
#if USE_ENERGY_CONSERVATION == 1
    // No diffuse energy table: Chan diffuse energy preservation is not applied on diffuse ambient.
    // Chan is built for F=0.04, which causes ambient to darken at grazing angles.
    // TODO: apply the inverse of Fresnel with F=0.04 on Chan when building such a table.
    return 1.0f;
#elif USE_ENERGY_CONSERVATION == 2
    // TODO
    return 1.0f;
#else
    return 1.0f;
#endif
}

struct FBxDFEnergyTerms
{
    vec3 W; // overall weight to scale the lobe BxDF by to ensure energy conservation
    vec3 E; // Directional albedo of the lobe for energy preservation and lobe picking
};

vec3 GetF0F90(vec3 InF0)
{
#if IS_BXDF_ENERGY_TYPE_ACHROMATIC
    return max3(InF0.x, InF0.y, InF0.z);
#else
    return InF0;
#endif
}

// Given a split-sum approximation of directional albedo for a BxDF, compute multiple scattering weight and multiple scattering directional albedo
// while taking into account the fresnel term (assumed to be F_Schlick)
FBxDFEnergyTerms ComputeFresnelEnergyTerms(vec2 E, vec3 InF0, vec3 InF90)
{
    vec3 F0  = GetF0F90(InF0);
    vec3 F90 = GetF0F90(InF90);

    FBxDFEnergyTerms Result;
    // This restores the missing energy of the bsdf, while also accounting for the fact that the fresnel term causes some energy to be absorbed
    // NOTE: using F0 here is an approximation, but for schlick fresnel Favg is almost exactly equal to F0
    float Eavg = max(E.x, 1e-3f);
    Result.W = 1.0 + F0 * ((1.0f - E.x) / Eavg);

    // Now estimate the amount of energy reflected off this specular lobe so that we can remove it from underlying BxDF layers (like diffuse)
    // This relies on the split-sum approximation.
    // This term can also be useful to compute the probability of choosing among lobes
    Result.E = Result.W * (E.x * F0 + E.y * (F90 - F0));
    return Result;
}

FBxDFEnergyTerms ComputeGGXSpecEnergyTerms(float Roughness, float NoV, vec3 F0, vec3 F90)
{
    FBxDFEnergyTerms Out;
#if USE_ENERGY_CONSERVATION > 0
    {
        Out = ComputeFresnelEnergyTerms(GGXEnergyLookup(Roughness, NoV), F0, F90);
    }
#else
    {
        Out.W = vec3(1.0f, 1.0f, 1.0f);
        Out.E = GetF0F90(F0);
    }
#endif
    return Out;
}

FBxDFEnergyTerms ComputeGGXSpecEnergyTerms(float Roughness, float NoV, vec3 F0)
{
    float F90 = F0RGBToMicroOcclusion(F0);
    return ComputeGGXSpecEnergyTerms(Roughness, NoV, F0, vec3_splat(F90));
}

float Luminance( vec3 LinearColor )
{
    // Rec.709 luminance weights, consistent with the tonemapper, bloom, and
    // exposure histogram (previously NTSC 0.3/0.59/0.11).
    return dot( LinearColor, vec3( 0.2126, 0.7152, 0.0722 ) );
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Energy Preservation/Conservation

// Return the energy absorbed by upper layer (e.g., for the specular layer attenuation onto diffuse)
// Note: Use the directional albedo luminance to avoid color-shift due to metallic specular (for which the energy should be absorbed, not transmitted)
float ComputeEnergyPreservation(FBxDFEnergyTerms EnergyTerms)
{
#if USE_ENERGY_CONSERVATION > 0

    return 1.0f - Luminance(EnergyTerms.E);
#else
    return 1.0f;
#endif
}

// Return the energy conservation weight factor for account energy loss in the BSDF model (i.e. due to micro-facet multiple scattering)
vec3 ComputeEnergyConservation(FBxDFEnergyTerms EnergyTerms)
{
    return EnergyTerms.W;
}

// Direct lighting - analytic (delta) lights.
// Specular AA: use GeometricSpecularAA on roughness before this path.
// Multiple-scattering energy weight W from directional-albedo fits is intended for integrated lighting (IBL / prefiltered
// probes); for delta lights the standard evaluation is the single-scatter microfacet BRDF (W = 1): W matches the
// environment, not point lights.
// AO is applied to diffuse; SpecularOcclusion (NoV, Roughness, AO) scales specular.
// The emitter's shape: the highlight aims at Light.SpecularL with N.H maximized over the emitting sphere
// and D energy-normalized for the widened lobe; both terms take Light.NoL. The caller applies Light.NoL
// and Light.Falloff to the result.
vec3 StandardShadingDirect(
 vec3 DiffuseColor,
 vec3 SpecularColor,
 float LightingRoughness,
 AreaLight Light,
 vec3 V,
 vec3 N,
 float AO )
{
    // Deferred / filtered G-buffer normals are often not unit length; BRDF half-vector identities require |N|==1.
    N = normalize(N);
    BxDFContext context;
    Init(context, N, V, Light.SpecularL);
    // The diffuse term keeps the half vector of the emitter's centre.
    float DiffuseVoH = context.VoH;
    float DiffuseNoH = context.NoH;
    context = SphereMaxNoH(context, Light.SphereSinAlpha);

    float Roughness = MakeRoughnessSafe(LightingRoughness);
    float RoughnessSq = Roughness * Roughness;
    // Upper-hemisphere cosines for GGX visibility, diffuse, and occlusion.
    const float kNoVEpsilon = 1e-5f;
    float NoL = Light.NoL;
    float NoV = max(context.NoV, kNoVEpsilon);

    float SpecularOcclusion = 1.0f;
#if APPLY_AO_TO_DIRECT
    SpecularOcclusion = GetSpecularOcclusion(NoV, RoughnessSq, AO);
#endif

    // Keep NoH strictly inside (0,1): at exactly 1 the GGX denominator can lose precision for low roughness.
    float NoH_D = min(context.NoH, 1.0f - 1e-5f);
    float D = Distribution( Roughness, NoH_D ) * EnergyNormalization( RoughnessSq * RoughnessSq, context.VoH, Light );
    float Vis = Visibility( Roughness, NoV, NoL, context.VoH, context.NoH );
    vec3 F = Fresnel( SpecularColor, context.VoH );

	float RetroReflectivityWeight = 1.0;
    vec3 DiffuseLighting = Diffuse( DiffuseColor, Roughness, NoV, NoL, DiffuseVoH, DiffuseNoH, RetroReflectivityWeight );

    // Do not apply IBL/multiscatter directional-albedo energy preservation to diffuse under delta lights.
    // ComputeGGXSpecEnergyTerms + ComputeFresnelEnergyTerms can drive W and E to extreme values at grazing
    // NoV / low roughness (and for metals), so (1 - Luminance(E)) becomes negative, NaN, or otherwise unstable;
    // that scales the whole diffuse column and looks like white fireflies even when Diffuse() is Lambert.
    // Specular already uses EnergyConservationFactor = 1 for direct lights; keep diffuse consistent.
    float EnergyPreservationFactor = 1.0f;
    vec3 EnergyConservationFactor = vec3_splat(1.0f);

    // Specular terminator fade: smoothly attenuate specular near the shadow terminator
    // to prevent the bright fringe artifact caused by D spiking at grazing light angles.
    float specularTerminatorFade = saturate(NoL / 0.04f);
    specularTerminatorFade = specularTerminatorFade * specularTerminatorFade;

#if APPLY_AO_TO_DIRECT
    float DirectAO = AO;
#else
    float DirectAO = 1.0f;
#endif

    vec3 specular = (D * Vis) * F * EnergyConservationFactor * specularTerminatorFade * SpecularOcclusion;
    return (DiffuseLighting * EnergyPreservationFactor * DirectAO) + specular;
}

/// How far either side of the terminator a Foliage surface's diffuse light softens, as a cosine: N.L of -0.3 still
/// gets a little, and from 0.3 up it is Lambert's.
#define FOLIAGE_DIFFUSE_WRAP 0.3

/// The diffuse cosine of a Foliage surface lit by @p Light: the light's own (its shape included), or where it is less,
/// the cosine to the light's direction wrapped past the terminator as a sphere's horizon wraps it
/// (SphereHorizonCosWrap: a parabola meeting Lambert's N.L with the same slope at FOLIAGE_DIFFUSE_WRAP, 0 at its
/// negative), at the light's own scale (a segment's vector irradiance is shorter than 1). A lit leaf keeps its light, a
/// card turning away darkens smoothly.
float FoliageSoftNoL(AreaLight Light, vec3 N)
{
    float Scale = sqrt(0.5 + 0.5 * Light.LineCosSubtended);
    float Wrapped = SphereHorizonCosWrap(dot(N, Light.DiffuseL), Square(FOLIAGE_DIFFUSE_WRAP));
    return max(Light.NoL, Scale * Wrapped);
}

/// The direct light on a Foliage surface's own side, its cosine terms included: Default Lit's diffuse with a soft
/// terminator (FoliageSoftNoL), and the Default Lit highlight dimmed by the specular occlusion of its Ambient Occlusion
/// (a canopy's inner leaves).
vec3 FoliageShadingDirect(vec3 DiffuseColor, vec3 SpecularColor, float LightingRoughness, AreaLight Light, vec3 V, vec3 N, float AO)
{
    N = normalize(N);
#if APPLY_AO_TO_DIRECT
    DiffuseColor *= AO;
#endif
    vec3 DiffuseLighting = Diffuse_Lambert(DiffuseColor) * FoliageSoftNoL(Light, N);
    vec3 SpecularLighting = StandardShadingDirect(vec3_splat(0.0), SpecularColor, LightingRoughness, Light, V, N, 1.0) * Light.NoL;
    float Roughness = MakeRoughnessSafe(LightingRoughness);
    float SpecularOcclusion = GetSpecularOcclusion(max(dot(N, V), 1e-5), Roughness * Roughness, AO);
    return DiffuseLighting + SpecularLighting * SpecularOcclusion;
}

/// The screen-space ambient occlusion (GTAO, or ASSAO when GTAO is off) at its intensity.
/// Without either pass the texture reads white (visibility 1).
float ScreenSpaceAO(float Visibility, float Intensity)
{
    return mix(1.0, Visibility, Intensity);
}

/// The axis of the visibility cone: the screen-space AO's bent normal (rgb * 2 - 1, GTAO only),
/// pulled toward N as far as the pixel is open - an unoccluded pixel's bent normal carries no
/// information - or N when the texture has no bent normal.
vec3 ScreenSpaceOcclusionAxis(vec4 ScreenAOSample, float HasBentNormal, float ScreenAO, vec3 N)
{
    if(HasBentNormal < 0.5)
    {
        return N;
    }
    vec3 BentNormal = normalize(ScreenAOSample.xyz * 2.0 - 1.0);
    return normalize(mix(BentNormal, N, ScreenAO));
}

/// The dominant (off-specular peak) direction of the GGX lobe, from the mirror direction R
/// toward N as the lobe widens (@p Roughness is perceptual).
vec3 GetSpecularDominantDir(vec3 N, vec3 R, float Roughness)
{
    float a = Roughness * Roughness;
    return mix(N, R, (1.0 - a) * (sqrt(1.0 - a) + a));
}

/// Specular occlusion (GTSO): the share of the GGX lobe around
/// @p DominantDir (GetSpecularDominantDir) inside the visibility cone of @p Visibility around
/// @p ConeAxis, read from the table built by specular_occlusion_lut (x = cos(cone axis, dominant
/// direction) from [-1, 1], y = perceptual roughness, z = visibility, at texel centres).
float SpecularOcclusionGTSO(sampler3D Table, vec3 ConeAxis, float Visibility, vec3 DominantDir, float Roughness)
{
    vec3 Coord = saturate(vec3(dot(ConeAxis, DominantDir) * 0.5 + 0.5, Roughness, Visibility));
    vec3 TableSize = vec3(textureSize(Table, 0));
    Coord = Coord * ((TableSize - 1.0) / TableSize) + 0.5 / TableSize;
    return texture3DLod(Table, Coord, 0.0).x;
}

/// Indirect lighting - the environment BRDF over the indirect specular plus the indirect
/// diffuse, evaluated once per pixel. Both inputs arrive occluded: the diffuse occlusion is
/// folded into IndirectDiffuse and the specular occlusion into IndirectSpecular
/// (ComposeIndirectSpecular).
vec3 StandardShadingIndirect(
 vec3 DiffuseColor,
 vec3 IndirectDiffuse,
 vec3 SpecularColor,
 vec3 IndirectSpecular,
 sampler2D BRDFIntegrationMap,
 float Roughness,
 vec3 V,
 vec3 N )
{
    N = normalize(N);
    Roughness = MakeRoughnessSafe(Roughness);
    const float kNoVEpsilon = 1e-5f;
    float NoV = max(saturate(dot(N, V)), kNoVEpsilon);

#if USE_ENERGY_CONSERVATION > 0
    FBxDFEnergyTerms SpecularEnergyTerms = ComputeGGXSpecEnergyTerms(Roughness, NoV, SpecularColor);
    vec3 EnvBRDFValue = SpecularEnergyTerms.E;
    // The specular layer's share of the energy never reaches the diffuse layer.
    float EnergyPreservationFactor = ComputeEnergyPreservation(SpecularEnergyTerms);
#else
    vec3 EnvBRDFValue = GetEnvBRDF(SpecularColor, Roughness, NoV, BRDFIntegrationMap);
    float EnergyPreservationFactor = 1.0f;
#endif

    return (DiffuseColor * IndirectDiffuse * EnergyPreservationFactor)
         + (IndirectSpecular * EnvBRDFValue);
}

/// Multi-bounce ambient occlusion as a gain over the single-bounce visibility: the fit of a
/// path-traced interreflection ground truth that brightens the occlusion on light albedos - the
/// light a crevice loses to occlusion partly comes back from its own walls, and white walls give
/// more of it back than dark ones. Per channel, never below 1. The fit maps a point's whole visibility, so it applies once, to the combined term.
vec3 MultiBounceAOGain(float visibility, vec3 albedo)
{
    vec3 a = 2.0404 * albedo - vec3_splat(0.3324);
    vec3 b = -4.7951 * albedo + vec3_splat(0.6417);
    vec3 c = 2.7552 * albedo + vec3_splat(0.6903);
    return max(vec3_splat(1.0), (visibility * a + b) * visibility + c);
}

/// The albedo the multi-bounce fit uses: the diffuse albedo, capped at @p Cap when it is positive (the
/// GI's short-range AO sets a cap).
vec3 MultiBounceAlbedo(vec3 DiffuseColor, float Cap)
{
    return Cap > 0.0 ? min(DiffuseColor, vec3_splat(Cap)) : DiffuseColor;
}

/// The occlusion the indirect diffuse estimate (GI resolve or SSIL) takes in pbr_indirect: the material AO times the
/// screen-space AO with the multi-bounce gain of @p Albedo - over the combined visibility when @p ScreenMultiBounce is
/// on, over the material AO alone otherwise. An estimate that resolved the screen-space visibility itself
/// (@p ResolvedScreenVisibility: SSIL) takes the material AO alone.
vec3 IndirectDiffuseOcclusion(float MaterialAO, float ScreenAO, float ScreenMultiBounce, bool ResolvedScreenVisibility,
                              vec3 Albedo)
{
    if(ResolvedScreenVisibility)
    {
        return MaterialAO * MultiBounceAOGain(MaterialAO, Albedo);
    }
    float Visibility = MaterialAO * ScreenAO;
    return Visibility * MultiBounceAOGain(ScreenMultiBounce > 0.5 ? Visibility : MaterialAO, Albedo);
}

/// The share of the energy the specular layer leaves the indirect diffuse (StandardShadingIndirect's
/// EnergyPreservationFactor).
float IndirectDiffuseEnergyPreservation(vec3 SpecularColor, float Roughness, vec3 V, vec3 N)
{
#if USE_ENERGY_CONSERVATION > 0
    float NoV = max(saturate(dot(normalize(N), V)), 1e-5);
    return ComputeEnergyPreservation(ComputeGGXSpecEnergyTerms(MakeRoughnessSafe(Roughness), NoV, SpecularColor));
#else
    return 1.0;
#endif
}

/// The specular occlusion of the two reflection layers (ComposeIndirectSpecular). A trace saw
/// its occluders, so the traced layers take only the material AO's cavities, which no tracer's
/// geometry holds (axis N); the untraced layer takes the material AO times the screen-space AO
/// around the cone axis. Each carries the multi-bounce fit with F0 as the albedo: a cavity's walls
/// reflect part of what they occlude back into the lobe - little for dielectrics, most of it for
/// bright metals. The screen term's multi-bounce follows GTAO's toggle; the material AO always
/// takes it (the gain then comes from the material term alone, as on the diffuse).
struct IndirectSpecularOcclusion
{
    vec3 traced;
    vec3 untraced;
};

IndirectSpecularOcclusion ComputeIndirectSpecularOcclusion(sampler3D Table, vec3 N, vec3 DominantDir, float Roughness,
                                                           vec3 SpecularColor, float MaterialAO, float Visibility,
                                                           vec3 ConeAxis, float ScreenMultiBounce)
{
    float MaterialOcclusion = SpecularOcclusionGTSO(Table, N, MaterialAO, DominantDir, Roughness);
    float Occlusion = SpecularOcclusionGTSO(Table, ConeAxis, Visibility, DominantDir, Roughness);
    float BounceOcclusion = ScreenMultiBounce > 0.5 ? Occlusion : MaterialOcclusion;
    IndirectSpecularOcclusion Result;
    Result.traced = MaterialOcclusion * MultiBounceAOGain(MaterialOcclusion, SpecularColor);
    Result.untraced = Occlusion * MultiBounceAOGain(BounceOcclusion, SpecularColor);
    return Result;
}

/// The untraced reflection layer as a texel of its source: PBUFFER as the probe pass drew it
/// (@p Params.x = 0), or the GI's rough specular history (@p Params.x = 1), which covers the pixel
/// in full at @p Params.y times its value - none at all when it does not exist (@p Params.z = 0).
vec4 ResolveProbeLayer(vec4 Texel, vec4 Params)
{
    vec4 Rough = Params.z > 0.5 ? vec4(Texel.xyz * Params.y, 1.0) : vec4(0.0, 0.0, 0.0, 0.0);
    return Params.x > 0.5 ? Rough : Texel;
}

/// The untraced reflection layer, completed where it does not cover the pixel: the probes (or the
/// GI rough tier) premultiplied, their union coverage in alpha, and the rest of the lobe sees the
/// environment (the sky light fills the weight the probes leave). @p EnvironmentRadiance:
/// eval_radiance_sh_lobe, in the buffers' pre-exposed space.
vec3 CompleteProbeLayer(vec4 ProbeLayer, vec3 EnvironmentRadiance)
{
    return ProbeLayer.xyz + EnvironmentRadiance * (1.0 - saturate(ProbeLayer.w));
}

/// The indirect specular radiance ahead of the environment BRDF. RBUFFER (Traced) holds the
/// traced layers - GI reflections, then SSR - premultiplied in rgb, with the share they leave
/// uncovered in alpha; ProbeLayer is the completed untraced layer (CompleteProbeLayer).
vec3 ComposeIndirectSpecular(vec4 Traced, vec3 ProbeLayer, IndirectSpecularOcclusion Occlusion)
{
    return Traced.xyz * Occlusion.traced + ProbeLayer * (Traced.w * Occlusion.untraced);
}


/// The thickness, in metres, at which the subsurface colour is read as the material's transmittance,
/// for the hue light takes on through thick material.
#define SUBSURFACE_COLOR_TRANSMITTANCE_DISTANCE 0.15
/// Lower bounds of the transmittance <-> extinction conversion (no log of 0, no division by 0).
#define PARTICIPATING_MEDIA_MIN_TRANSMITTANCE 1e-12
#define PARTICIPATING_MEDIA_MIN_MFP_METER 1e-12

/// Hue, chroma and value of a linear RGB colour.
vec3 RGB_2_HCV(vec3 RGB)
{
    vec4 P = (RGB.g < RGB.b) ? vec4(RGB.bg, -1.0, 2.0 / 3.0) : vec4(RGB.gb, 0.0, -1.0 / 3.0);
    vec4 Q = (RGB.r < P.x) ? vec4(P.xyw, RGB.r) : vec4(RGB.r, P.yzx);
    float Chroma = Q.x - min(Q.w, Q.y);
    float Hue = abs((Q.w - Q.y) / (6.0 * Chroma + 1e-10) + Q.z);
    return vec3(Hue, Chroma, Q.x);
}

vec3 LinearRGB_2_HSV(vec3 RGB)
{
    vec3 HCV = RGB_2_HCV(RGB);
    float Saturation = HCV.y / (HCV.z + 1e-10);
    return vec3(HCV.x, Saturation, HCV.z);
}

vec3 HUE_2_LinearRGB(float H)
{
    float R = abs(H * 6.0 - 3.0) - 1.0;
    float G = 2.0 - abs(H * 6.0 - 2.0);
    float B = 2.0 - abs(H * 6.0 - 4.0);
    return saturate(vec3(R, G, B));
}

vec3 HSV_2_LinearRGB(vec3 HSV)
{
    vec3 RGB = HUE_2_LinearRGB(HSV.x);
    return ((RGB - 1.0) * HSV.y + 1.0) * HSV.z;
}

/// The extinction, per metre, the subsurface shadow gives the material in front of a receiver: opacity 0.5 keeps
/// 71% of the light through 10 cm and almost none through a metre.
float SubsurfaceDensityFromOpacity(float Opacity)
{
    return -5.0 * log(1.0 - min(Opacity, 0.99));
}

/// The colour light takes on through thick material: the subsurface colour read as a transmittance over
/// SUBSURFACE_COLOR_TRANSMITTANCE_DISTANCE and extended to one metre gives the hue and saturation
/// (Beer-Lambert), the subsurface colour keeps its HSV value.
vec3 SubsurfaceTransmittedColor(vec3 SubsurfaceColor)
{
    vec3 Extinction = -log(clamp(SubsurfaceColor, vec3_splat(PARTICIPATING_MEDIA_MIN_TRANSMITTANCE), vec3_splat(1.0)))
                    / max(PARTICIPATING_MEDIA_MIN_MFP_METER, SUBSURFACE_COLOR_TRANSMITTANCE_DISTANCE);
    vec3 RawTransmittedColor = exp(-Extinction);
    return HSV_2_LinearRGB(vec3(LinearRGB_2_HSV(RawTransmittedColor).xy, LinearRGB_2_HSV(SubsurfaceColor).z));
}

/// Subsurface transmission, without the light's colour, falloff and transmission shadow (the caller
/// applies them). Transmittance is the shadow map's subsurface transmittance: 1 where the light crossed little
/// material (the plain subsurface colour), toward 0 through thick material (the transmitted colour's hue).
vec3 SubsurfaceShading(vec3 SubsurfaceColor, float Opacity, float AO, vec3 L, vec3 V, vec3 N, float Transmittance)
{
    // Seeing the light through the material: a narrow view-dependent lobe, strongest for thin (low opacity)
    // material. Not clamped: past 1 it lifts the term above the back-scatter.
    float InScatter = pow(saturate(dot(L, -V)), 12.0) * mix(3.0, 0.1, Opacity);
    // Wrapped diffuse (w = 0.5, n = 1.5); opacity 0 removes the normal dependence, 1 gives it in full.
    float WrappedDiffuse = pow(saturate(dot(N, L) * (1.0 / 1.5) + (0.5 / 1.5)), 1.5) * (2.5 / 1.5);
    float NormalContribution = mix(1.0, WrappedDiffuse, Opacity);
    // / (2 PI): the scattered light leaves over the whole sphere.
    float BackScatter = AO * NormalContribution / (PI * 2.0);
    vec3 TransmittedColor = SubsurfaceTransmittedColor(SubsurfaceColor);
    return mix(TransmittedColor, SubsurfaceColor, Transmittance) * mix(BackScatter, 1.0, InScatter);
}

vec3 SubsurfaceShadingTwoSided( vec3 SubsurfaceColor, vec3 L, vec3 V, vec3 N )
{
    // Energy-conserving wrapped diffuse on the back face: (N.L + w) / (1 + w)^2.
    float Wrap = 0.5f;
    float NoL = saturate( ( dot(-N, L) + Wrap ) / Square( 1.0f + Wrap ) );

    // GGX scatter distribution
    float VoL = saturate( dot(V, -L) );
    float a = 0.6f;
    float a2 = a * a;
    float d = ( VoL * a2 - VoL ) * VoL + 1.0f;	// 2 mad
    float GGX = (a2 / PI) / (d * d);		// 2 mul, 1 rcp
    return NoL * GGX * SubsurfaceColor;
}

/// The colour a thin Foliage surface lets light through in: its Subsurface Color less what its Subsurface Opacity
/// blocks.
vec3 FoliageTransmittedColor(vec3 SubsurfaceColor, float Opacity)
{
    return SubsurfaceColor * (1.0 - saturate(Opacity));
}

/// The light a thin Foliage surface lets through from its other side (two-sided transmission), its cosine terms
/// included: its transmitted colour over the back side's wrapped cosine and a scatter lobe around the light seen
/// through it.
vec3 FoliageTransmission(vec3 SubsurfaceColor, float Opacity, vec3 L, vec3 V, vec3 N)
{
    return SubsurfaceShadingTwoSided(FoliageTransmittedColor(SubsurfaceColor, Opacity), L, V, normalize(N));
}

/// The share of the ambient light reaching a Foliage surface's back where the environment says nothing (it is black).
#define FOLIAGE_UNKNOWN_BACK_SHARE 0.5
/// The most light a Foliage surface's back takes on, as a multiple of what reaches its front: a leaf facing the dark
/// ground has the sky at its back, but a front lit by almost nothing would turn the ratio into noise.
#define FOLIAGE_MAX_BACK_SHARE 4.0

/// The ambient light reaching a Foliage surface's back as a share of what reaches its front, per channel, up to
/// FOLIAGE_MAX_BACK_SHARE: the environment's irradiance about -N over that about N (FOLIAGE_UNKNOWN_BACK_SHARE without
/// an environment). The indirect light is resolved for the front alone.
vec3 FoliageBackIrradianceShare(sampler2D coeff_tex, vec3 N)
{
    SHIrradianceBothSides sides = eval_irradiance_sh_both_sides(coeff_tex, N);
    vec3 share = clamp(max(sides.back, vec3_splat(0.0)) / max(sides.front, vec3_splat(1e-4)), vec3_splat(0.0), vec3_splat(FOLIAGE_MAX_BACK_SHARE));
    float has_environment = step(1e-4, max(sides.front.x, max(sides.front.y, sides.front.z)));
    return mix(vec3_splat(FOLIAGE_UNKNOWN_BACK_SHARE), share, has_environment);
}

#define REFLECTION_CAPTURE_ROUGHEST_MIP 1.0
#define REFLECTION_CAPTURE_ROUGHNESS_MIP_SCALE 1.2
// Roughness<->mip mapping uses a fixed reference mip count, not the
// texture's actual mip count. Higher-resolution cubemaps only provide sharper mip 0.
#define REFLECTION_CAPTURE_REFERENCE_MIPS 7.0

float ComputeReflectionCaptureMipFromRoughness(float Roughness, float ActualMipLevels)
{
    float LevelFrom1x1 = REFLECTION_CAPTURE_ROUGHEST_MIP - REFLECTION_CAPTURE_ROUGHNESS_MIP_SCALE * log2(max(Roughness, 0.001));
    float mip = REFLECTION_CAPTURE_REFERENCE_MIPS - 1.0 - LevelFrom1x1;
    return clamp(mip, 0.0, ActualMipLevels - 1.0);
}

// Box-filter cubemap mips (prefilter disabled): linear remap of the GGX mip curve
// so low roughness matches GGX (ggxMip 0 -> box 0) and ~0.85 hits the coarsest mip.
float ComputeReflectionCaptureMipFromRoughnessBox(float Roughness, float ActualMipLevels)
{
    float ggxMip = ComputeReflectionCaptureMipFromRoughness(Roughness, ActualMipLevels);
    const float BOX_FULL_ROUGHNESS = 0.70;
    float ggxMipAtFullRoughness = ComputeReflectionCaptureMipFromRoughness(BOX_FULL_ROUGHNESS, ActualMipLevels);
    float maxMip = ActualMipLevels - 1.0;
    return clamp(ggxMip / max(ggxMipAtFullRoughness, 1e-4) * maxMip, 0.0, maxMip);
}

float ComputeReflectionProbeSampleMip(float Roughness, float ActualMipLevels, float UsePrefilteredMips)
{
    float ggxMip = ComputeReflectionCaptureMipFromRoughness(Roughness, ActualMipLevels);
    float boxMip = ComputeReflectionCaptureMipFromRoughnessBox(Roughness, ActualMipLevels);
    return mix(boxMip, ggxMip, step(0.5, UsePrefilteredMips));
}

float ComputeReflectionCaptureRoughnessFromMip(float Mip)
{
    float LevelFrom1x1 = REFLECTION_CAPTURE_REFERENCE_MIPS - 1.0 - Mip;
    return exp2((REFLECTION_CAPTURE_ROUGHEST_MIP - LevelFrom1x1) / REFLECTION_CAPTURE_ROUGHNESS_MIP_SCALE);
}

#endif // __LIGHTING_SH__
