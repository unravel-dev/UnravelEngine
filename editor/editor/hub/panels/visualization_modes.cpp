#include "visualization_modes.h"

#include <editor/imgui/integration/fonts/icons/icons_material_design_icons.h>
#include <engine/rendering/pipeline/deferred/pipeline.h>

#include <algorithm>
#include <array>

namespace unravel
{
namespace
{

// -----------------------------------------------------------------------------
// Legends
//
// Every color below is the literal value the corresponding debug shader writes, so the
// swatch in the menu matches the pixel on screen. Sources:
//   engine_data/data/shaders/gbuffer/fs_gbuffer_visualize.eshader   (G-Buffer / lighting / GTAO)
//   engine_data/data/shaders/velocity/fs_velocity_debug.eshader     (motion vectors)
//   engine_data/data/shaders/gi/fs_gi_scene_debug.eshader           (GI views)
//   engine_data/data/shaders/particles/fs_particle_overdraw_debug.eshader (particle overdraw)
//   engine_data/data/shaders/terrain/fs_terrain_sun_shadow_debug.eshader (terrain sun shadow)
//   engine_data/data/shaders/clusters/fs_cluster.eshader            (cluster levels)
// Continuous readouts (roughness, depth, ...) carry no legend; their range is stated in the
// description instead.
// -----------------------------------------------------------------------------

constexpr std::array<visualization_swatch, 1> k_legend_diffuse_color = {{
    {{0.0f, 0.0f, 0.0f}, "Pure metal - metallic 1 leaves no diffuse lobe"},
}};

/// ComputeF0(0.5, base, metallic) gives every dielectric F0 = 0.04 LINEAR, and this view
/// sRGB-encodes before writing, so the constant reads as ~0.22 grey on screen - not near-black.
constexpr std::array<visualization_swatch, 1> k_legend_specular_color = {{
    {{0.22f, 0.22f, 0.22f}, "Dielectric - the one flat F0 every non-metal shares (0.04 linear)"},
}};

constexpr std::array<visualization_swatch, 4> k_legend_normals = {{
    {{1.0f, 0.0f, 0.0f}, "Facing +X"},
    {{0.0f, 1.0f, 0.0f}, "Facing +Y (up)"},
    {{0.0f, 0.0f, 1.0f}, "Facing +Z"},
    {{0.0f, 0.0f, 0.0f}, "Facing -X / -Y / -Z: negatives are written raw and clamp to black"},
}};

constexpr std::array<visualization_swatch, 2> k_legend_velocity = {{
    {{0.0f, 0.0f, 0.0f}, "Still - no screen motion this frame"},
    {{1.0f, 0.0f, 1.0f}, "NaN or infinite velocity - a broken previous transform"},
}};

constexpr std::array<visualization_swatch, 8> k_legend_particle_overdraw = {{
    {{0.0f, 0.05f, 0.3f}, "A quarter layer: one half-resolution particle"},
    {{0.0f, 0.25f, 1.0f}, "1 layer"},
    {{0.0f, 0.8f, 0.8f}, "2 layers"},
    {{0.2f, 0.9f, 0.1f}, "4 layers"},
    {{1.0f, 0.85f, 0.0f}, "8 layers"},
    {{1.0f, 0.15f, 0.0f}, "16 layers"},
    {{1.0f, 1.0f, 1.0f}, "32 layers or more"},
    {{0.0f, 0.0f, 0.0f}, "No particle: the image darkened to a fifth"},
}};

/// The legend of a view drawn with the overdraw heat ramp (fs_particle_overdraw_debug.eshader) that counts whole things:
/// @p labels for 1, 2, 4, 8, 16 and 32 of them, then for none.
constexpr auto make_overdraw_legend(const std::array<const char*, 7>& labels) -> std::array<visualization_swatch, 7>
{
    return {{
        {{0.0f, 0.25f, 1.0f}, labels[0]},
        {{0.0f, 0.8f, 0.8f}, labels[1]},
        {{0.2f, 0.9f, 0.1f}, labels[2]},
        {{1.0f, 0.85f, 0.0f}, labels[3]},
        {{1.0f, 0.15f, 0.0f}, labels[4]},
        {{1.0f, 1.0f, 1.0f}, labels[5]},
        {{0.0f, 0.0f, 0.0f}, labels[6]},
    }};
}

constexpr auto k_legend_decal_overdraw = make_overdraw_legend({{
    "1 decal box",
    "2 boxes",
    "4 boxes",
    "8 boxes",
    "16 boxes",
    "32 boxes or more",
    "No decal: the image darkened to a fifth",
}});

constexpr auto k_legend_surface_overdraw = make_overdraw_legend({{
    "1 surface",
    "2 surfaces",
    "4 surfaces",
    "8 surfaces",
    "16 surfaces",
    "32 surfaces or more",
    "No surface: the image darkened to a fifth",
}});

constexpr std::array<visualization_swatch, 3> k_legend_terrain_sun_shadow = {{
    {{1.0f, 1.0f, 1.0f}, "Lit by the sun past every terrain"},
    {{0.0f, 0.0f, 0.0f}, "In a terrain's shadow"},
    {{0.5f, 0.5f, 0.5f}, "Half the sun's disc hidden: the soft edge of a far shadow"},
}};

constexpr std::array<visualization_swatch, 5> k_legend_cluster_levels = {{
    {{1.0f, 0.0f, 0.0f}, "Full detail"},
    {{0.4f, 1.0f, 0.0f}, "Level 4: about a sixteenth of the triangles"},
    {{0.0f, 0.8f, 1.0f}, "Level 8"},
    {{0.8f, 0.0f, 1.0f}, "Level 12 or coarser"},
    {{0.0f, 0.0f, 0.0f}, "No model drawn from clusters: the image darkened to a fifth"},
}};

constexpr std::array<visualization_swatch, 1> k_legend_clusters = {{
    {{0.0f, 0.0f, 0.0f}, "No model drawn from clusters: the image darkened to a fifth"},
}};

constexpr std::array<visualization_swatch, 6> k_legend_exposure = {{
    {{0.20f, 0.95f, 0.35f}, "Trace: log2 adapted exposure over the last 256 frames (oldest left)"},
    {{0.95f, 0.85f, 0.15f}, "Trace: log2 target exposure - a gap to green is adaptation in flight"},
    {{0.35f, 0.45f, 0.60f}, "Histogram: the bin's share of the metered weight (full bar = 5%)"},
    {{1.0f, 1.0f, 1.0f}, "The metered log2 luminance the percentile trim produced"},
    {{0.15f, 0.80f, 0.90f}, "The neutral point: EV100 == compensation, where exposure is 1"},
    {{0.85f, 0.15f, 0.10f}, "The min / max EV100 clamps; the metered marker resting on one = held"},
}};

// GI views: engine_data/data/shaders/gi/fs_gi_scene_debug.eshader (the scene views) and
// engine_data/data/shaders/gi/fs_gi_visualize_screen.eshader (the dedicated reflection rays, the screen probe
// frames). The debug colours of the scene views go through the lit image's tone map, so on screen they
// read slightly darker than these swatches. A colour the view's label in the viewport names
// (gi_visualize_pass.cpp get_view_label) leads its row with the label's words.

constexpr std::array<visualization_swatch, 1> k_legend_gi_scene = {{
    {{0.0f, 0.0f, 0.0f}, "No card covers the hit: a ray that ends here finds nothing in the surface cache."},
}};

constexpr std::array<visualization_swatch, 2> k_legend_gi_surface_cache = {{
    {{1.0f, 0.0f, 1.0f},
     "Missing Surface Cache coverage: the objects at the hit have cards, but none of the cards covers this point."},
    {{1.0f, 1.0f, 0.0f},
     "Culled Surface Cache: none of the objects at the hit has cards. They were left out of the surface cache, for "
     "example because they are too small for the card resolution at their distance."},
}};

constexpr std::array<visualization_swatch, 6> k_legend_gi_object_grid = {{
    {{0.0f, 1.0f, 0.0f}, "A card of a listed object covers the hit."},
    {{1.0f, 0.0f, 1.0f}, "A card's page is captured, but the card's depth disagrees with the hit."},
    {{0.0f, 1.0f, 1.0f}, "The hit lies inside a card's bounds, but the card's page is not captured yet."},
    {{1.0f, 1.0f, 0.0f}, "A card faces the hit's normal, but the hit lies outside the card's bounds."},
    {{1.0f, 0.0f, 0.0f}, "No card of the listed objects faces the hit's normal."},
    {{0.3f, 0.3f, 0.3f}, "The object grid lists no object at this point."},
}};

constexpr std::array<visualization_swatch, 3> k_legend_gi_reflection_rays = {{
    {{1.0f, 0.0f, 0.0f}, "Traced: the pixel traces dedicated reflection rays. Full red on a perfectly smooth surface."},
    {{0.68f, 0.0f, 0.0f}, "Traced, just below MaxRoughness: the red darkens as the roughness nears the limit."},
    {{0.5f, 0.5f, 0.5f},
     "Not traced: a rougher surface, shaded in grey. It takes its specular reflection from the screen probes."},
}};

constexpr std::array<visualization_swatch, 3> k_legend_gi_direct_lighting_updates = {{
    {{1.0f, 1.0f, 1.0f}, "The page's direct lighting was updated this frame."},
    {{1.0f, 0.0f, 0.0f}, "Updated last frame; the colour turns blue as the frames since pile up."},
    {{0.0f, 0.0f, 1.0f}, "Not updated for 8 frames or more."},
}};

constexpr std::array<visualization_swatch, 3> k_legend_gi_indirect_lighting_updates = {{
    {{1.0f, 1.0f, 1.0f}, "The page's indirect lighting was updated this frame."},
    {{1.0f, 0.0f, 0.0f}, "Updated last frame; the colour turns blue as the frames since pile up."},
    {{0.0f, 0.0f, 1.0f}, "Not updated for 16 frames or more."},
}};

constexpr std::array<visualization_swatch, 4> k_legend_gi_radiosity_frames = {{
    {{1.0f, 1.0f, 1.0f}, "The tile's radiosity has accumulated 4 frames, the most it keeps."},
    {{0.0f, 0.0f, 0.0f}, "No frames yet, and the outline of every 8x8 tile."},
    {{1.0f, 0.0f, 1.0f}, "Missing Surface Cache coverage, as in the Surface Cache view."},
    {{1.0f, 1.0f, 0.0f}, "Culled Surface Cache, as in the Surface Cache view."},
}};

constexpr std::array<visualization_swatch, 2> k_legend_gi_screen_probe_frames = {{
    {{1.0f, 0.0f, 0.0f}, "The gather's temporal filter accumulates its maximum number of frames here."},
    {{0.5f, 0.5f, 0.5f}, "Grey shows through where it accumulates fewer, down to none: a new or disoccluded pixel."},
}};

constexpr std::array<visualization_swatch, 7> k_legend_gi_card_coverage = {{
    {{0.0f, 1.0f, 0.0f}, "A captured card covers the hit and agrees with its depth."},
    {{1.0f, 0.0f, 1.0f}, "A card's page is captured, but the card's depth disagrees with the hit."},
    {{0.0f, 1.0f, 1.0f}, "The hit lies inside a card's bounds, but the card's page is not captured yet."},
    {{1.0f, 1.0f, 0.0f}, "A card faces the hit's normal, but the hit lies outside the card's bounds."},
    {{1.0f, 0.0f, 0.0f}, "None of the object's resident cards faces the hit's normal."},
    {{0.0f, 0.0f, 1.0f}, "The object has no cards: none were built, or none survived the build."},
    {{0.3f, 0.3f, 0.3f}, "The hit belongs to no object the surface cache tracks."},
}};

// -----------------------------------------------------------------------------
// Groups
// -----------------------------------------------------------------------------

constexpr std::array<visualization_group_entry, 7> k_visualization_groups = {{
    {visualization_group::surface,
     "surface",
     ICON_MDI_LAYERS,
     "G-Buffer",
     "Surface attributes exactly as the geometry pass wrote them, before any lighting."},
    {visualization_group::occlusion,
     "occlusion",
     ICON_MDI_BLUR,
     "Ambient Occlusion",
     "The occlusion chain: the material AO times the screen-space AO (GTAO, or ASSAO when GTAO "
     "is off), and the specular term derived from it. These feed the indirect lighting only, "
     "never direct light."},
    {visualization_group::lighting,
     "lighting",
     ICON_MDI_LIGHTBULB,
     "Lighting",
     "The intermediate lighting buffers the deferred passes produce and the indirect pass "
     "consumes."},
    {visualization_group::motion,
     "motion",
     ICON_MDI_RUN_FAST,
     "Motion",
     "Screen-space motion. Selecting a view here forces the velocity buffer to be produced "
     "even when no other consumer (TAA) is active."},
    {visualization_group::gi,
     "gi",
     ICON_MDI_CARDS_OUTLINE,
     "Global Illumination",
     "The scene as the global illumination traces it: the global distance field its rays march, and the surface "
     "cache of mesh cards that shades their hits. These views need global illumination enabled on the camera or a "
     "volume, because the surface cache updates only while it runs."},
    {visualization_group::particles,
     "particles",
     ICON_MDI_CREATION,
     "Particles",
     "What the particle draws cost, counted by the particle pass of the frame."},
    {visualization_group::clusters,
     "clusters",
     ICON_MDI_VECTOR_TRIANGLE,
     "Clusters",
     "The meshes drawn from clusters of up to 128 triangles, which the GPU culls and picks the level of detail of, while "
     "the project's Clusters setting is on. A mesh is cut into clusters the first time a view shows it, and the result is "
     "kept beside its compiled file. The pictures show the counts of the frame. The rest of the scene does not hide what "
     "lies behind it, and opacity masks do not apply."},
}};

// -----------------------------------------------------------------------------
// Modes
//
// Menu order: "full" first, then each group's modes contiguously in group order.
// get_visualization_modes(group) relies on that contiguity.
// -----------------------------------------------------------------------------

constexpr auto k_visualization_modes = std::to_array<visualization_mode_entry>({
    {visualization_mode::full,
     visualization_group::none,
     "full",
     "Lit",
     "The lit image. Turns every debug view off.",
     {}},

    // -- G-Buffer -------------------------------------------------------------
    {visualization_mode::base_color,
     visualization_group::surface,
     "base_color",
     "Base Color",
     "Material albedo, shown sRGB-encoded. No lighting, no ambient occlusion.",
     {}},
    {visualization_mode::diffuse_color,
     visualization_group::surface,
     "diffuse_color",
     "Diffuse Color",
     "Base color with the metal fraction removed: base_color * (1 - metallic). What the "
     "diffuse lobe is tinted by.",
     k_legend_diffuse_color},
    {visualization_mode::specular_color,
     visualization_group::surface,
     "specular_color",
     "Specular Color (F0)",
     "Normal-incidence reflectance F0, sRGB-encoded. Metals show their own base color; every "
     "dielectric shares one flat grey.",
     k_legend_specular_color},
    {visualization_mode::normals,
     visualization_group::surface,
     "normals",
     "World Normal",
     "The G-Buffer world-space normal written RAW (-1..1), not remapped to 0..1.",
     k_legend_normals},
    {visualization_mode::roughness,
     visualization_group::surface,
     "roughness",
     "Roughness",
     "Perceptual roughness as greyscale: black = 0 (mirror), white = 1 (fully rough).",
     {}},
    {visualization_mode::metallic,
     visualization_group::surface,
     "metallic",
     "Metallic",
     "Metallic as greyscale: black = 0 (dielectric), white = 1 (metal).",
     {}},
    {visualization_mode::emissive_color,
     visualization_group::surface,
     "emissive_color",
     "Emissive Color",
     "Emissive radiance written by the geometry pass. Black where a surface emits nothing.",
     {}},
    {visualization_mode::subsurface_color,
     visualization_group::surface,
     "subsurface_color",
     "Subsurface Color",
     "The subsurface tint channel, sRGB-encoded. Black on materials without subsurface.",
     {}},
    {visualization_mode::depth,
     visualization_group::surface,
     "depth",
     "Depth (Raw)",
     "Raw device depth as greyscale: white at the near plane, black at the far plane and the sky. Non-linear: "
     "near geometry spans most of the range and distance compresses hard, so far detail is expected to look flat.",
     {}},
    {visualization_mode::decal_overdraw,
     visualization_group::surface,
     "decal_overdraw",
     "Decal Overdraw",
     "How many decal boxes each pixel shaded this frame, over the darkened image: a decal shades every pixel of its "
     "box's faces before it tests whether the surface there lies inside it. A box much deeper or wider than its "
     "picture, or decals stacked on one spot, cost more. Fade Screen Size and Max Distance drop far decals.",
     k_legend_decal_overdraw},
    {visualization_mode::surface_overdraw,
     visualization_group::surface,
     "surface_overdraw",
     "Surface Overdraw",
     "How many times each pixel was shaded into the G-Buffer this frame, over the darkened image. A surface counts where "
     "nothing nearer was drawn before it, so the order of the draws matters. Models drawn from clusters flicker here, "
     "because the GPU draws their clusters in another order each frame: the finished image does not depend on it. Pixels "
     "that a material cuts out are shaded too, but this view cannot count them, and it does not show what very small "
     "triangles cost.",
     k_legend_surface_overdraw},
    {visualization_mode::surface_layers,
     visualization_group::surface,
     "surface_layers",
     "Surface Layers",
     "How many surfaces were drawn at each pixel this frame, those hidden behind nearer ones included, over the darkened "
     "image. Hidden surfaces are not shaded, but the GPU still transforms and rasterizes their triangles. Many layers "
     "show where culling hidden objects would save the most.",
     k_legend_surface_overdraw},

    // -- Ambient Occlusion ----------------------------------------------------
    {visualization_mode::ambient_occlusion,
     visualization_group::occlusion,
     "ambient_occlusion",
     "Ambient Occlusion",
     "The occlusion of the untraced indirect lighting (environment SH, reflection probes): the "
     "material AO from the G-Buffer times the screen-space AO (the short-range AO of the global "
     "illumination while it runs, otherwise GTAO, or ASSAO when GTAO is off), before the diffuse multi-bounce. The "
     "GI takes the same; SSIL and traced reflections take only the material AO. White = unoccluded.",
     {}},
    {visualization_mode::ao_bent_normals,
     visualization_group::occlusion,
     "ao_bent_normals",
     "AO Bent Normals",
     "The world-space bent normal of the screen-space AO, encoded n * 0.5 + 0.5, so an "
     "unoccluded surface reads as its normal shifted into the 0..1 range. Flat WHITE = no bent "
     "normal: neither GTAO nor the global illumination's short-range AO runs (ASSAO has none).",
     {}},
    {visualization_mode::specular_occlusion,
     visualization_group::occlusion,
     "specular_occlusion",
     "Specular Occlusion",
     "The specular occlusion of the untraced reflections (probes, sky, the rough specular of the global "
     "illumination): the "
     "share of the GGX lobe inside the visibility cone of the ambient occlusion, around its bent "
     "normal, with the multi-bounce of F0 (tinted on metals). SSR and the traced reflections "
     "take only the material AO's. White = reflections arrive unoccluded.",
     {}},

    // -- Lighting -------------------------------------------------------------
    {visualization_mode::irradiance,
     visualization_group::lighting,
     "irradiance",
     "Environment Irradiance (SH)",
     "Sky and reflection-probe irradiance evaluated from the SH probe along each pixel's "
     "world normal - the ambient term before GI replaces it.",
     {}},
    {visualization_mode::indirect_diffuse,
     visualization_group::lighting,
     "indirect_diffuse",
     "Indirect Diffuse (GI / SSIL)",
     "What the indirect diffuse adds to an 18% grey surface: the GI resolve (SSIL when no GI runs) times its "
     "diffuse occlusion, at the frame's exposure through the tone mapper. Black = neither ran.",
     {}},
    {visualization_mode::reflections,
     visualization_group::lighting,
     "reflections",
     "Reflections",
     "The indirect specular radiance, ahead of the environment BRDF: the traced layers (SSR, or the "
     "traced reflections of the global illumination) plus the share they leave of the probe layer (the "
     "reflection probes, or its rough specular) - completed with the environment SH where nothing covers it - each "
     "under its specular occlusion. This is what the indirect pass mixes in as specular.",
     {}},
    {visualization_mode::reflection_coverage,
     visualization_group::lighting,
     "reflection_coverage",
     "Reflection Coverage",
     "The share of the specular the traced reflections (SSR, or the global illumination's) cover; "
     "the rest comes from the probe layer. White = fully traced, black = probe layer only.",
     {}},
    {visualization_mode::exposure,
     visualization_group::lighting,
     "exposure",
     "Exposure (Visualize HDR)",
     "Auto exposure's own state, drawn as a panel over the lit image: the 256-frame trace of "
     "adapted against target exposure, and this frame's metering histogram on a log2 luminance "
     "axis with the metered value, the neutral point and the EV100 clamps marked.",
     k_legend_exposure},
    {visualization_mode::terrain_sun_shadow,
     visualization_group::lighting,
     "terrain_sun_shadow",
     "Terrain Sun Shadow",
     "How much of the sun the terrains that cast shadows leave each surface, from ground at any distance past the "
     "nearest two texels of the map (nearer ground is left to other shadows): white is lit, black is in a terrain's "
     "shadow, and the soft edge widens with the distance to the ground that casts it. "
     "Water and other surfaces drawn after the lighting show the surface behind them. The sky and surfaces beyond "
     "the terrains show the image darkened.",
     k_legend_terrain_sun_shadow},

    // -- Motion ---------------------------------------------------------------
    {visualization_mode::velocity,
     visualization_group::motion,
     "velocity",
     "Motion Vectors",
     "The velocity buffer: hue = direction of screen motion, brightness = magnitude, with 8 "
     "pixels of motion mapped to full brightness.",
     k_legend_velocity},

    // -- Global Illumination --------------------------------------------------
    // The overviews and the main views first, then the GI Scene channels, the update and accumulation views,
    // and the card and object grid views. The overviews list the colours their tiles' labels name.
    {visualization_mode::gi_overview,
     visualization_group::gi,
     "gi_overview",
     "Overview",
     "The lit image with three global illumination views tiled along its top and named in each tile: Geometry "
     "Normals, "
     "Reflection View and Surface Cache.",
     k_legend_gi_surface_cache},
    {visualization_mode::gi_performance_overview,
     visualization_group::gi,
     "gi_performance_overview",
     "Performance Overview",
     "The lit image with the Dedicated Reflection Rays view tiled in its top-left corner.",
     k_legend_gi_reflection_rays},
    {visualization_mode::gi_scene,
     visualization_group::gi,
     "gi_scene",
     "GI Scene",
     "The scene as the global illumination's rays see it. The global distance field is traced from the camera, and "
     "each hit is "
     "shaded from the cards of the objects that the object grid lists there, exactly as the gather and "
     "reflection rays shade their own hits. A ray that hits nothing shows the sky.",
     k_legend_gi_scene},
    {visualization_mode::gi_reflection_view,
     visualization_group::gi,
     "gi_reflection_view",
     "Reflection View",
     "The GI Scene as the reflections see it: traced only as far as the reflection rays trace (the Global "
     "Illumination component's Max Trace Distance, 200 m by default).",
     k_legend_gi_scene},
    {visualization_mode::gi_surface_cache,
     visualization_group::gi,
     "gi_surface_cache",
     "Surface Cache",
     "The GI Scene lighting, with every hit the surface cache cannot shade marked in a solid color, so "
     "that gaps in the card coverage stand out.",
     k_legend_gi_surface_cache},
    {visualization_mode::gi_geometry_normals,
     visualization_group::gi,
     "gi_geometry_normals",
     "Geometry Normals",
     "The normal of the global distance field at each GI Scene hit: the geometry as the rays see it, "
     "with x, y and z mapped from -1..1 to 0..1.",
     {}},
    {visualization_mode::gi_reflection_rays,
     visualization_group::gi,
     "gi_reflection_rays",
     "Dedicated Reflection Rays",
     "Pixels tracing dedicated reflection rays: every surface smoother than MaxRoughness (the Global Illumination "
     "component's Max Roughness To Trace, 0.4 by default) is drawn in red, brighter the smoother it is; the sky "
     "shows behind the scene.",
     k_legend_gi_reflection_rays},
    {visualization_mode::gi_scene_albedo,
     visualization_group::gi,
     "gi_scene_albedo",
     "GI Scene Albedo",
     "The albedo the surface cache stores at each GI Scene hit, in place of its lighting. Use it to check "
     "that the cards captured each material's color.",
     k_legend_gi_scene},
    {visualization_mode::gi_scene_normals,
     visualization_group::gi,
     "gi_scene_normals",
     "GI Scene Normals",
     "The normals the surface cache cards captured at each GI Scene hit, with x, y and z mapped from -1..1 "
     "to 0..1. Compare with Geometry Normals to see where a card's surface differs from the distance field's.",
     k_legend_gi_scene},
    {visualization_mode::gi_scene_emissive,
     visualization_group::gi,
     "gi_scene_emissive",
     "Emissive",
     "The emissive light the surface cache cards captured at each GI Scene hit.",
     k_legend_gi_scene},
    {visualization_mode::gi_card_weights,
     visualization_group::gi,
     "gi_card_weights",
     "Card Weights",
     "Which cards shade each GI Scene hit: one color per card, blended by each card's weight where several "
     "cover the hit, with dark lines through the centers of the card's 8x8 atlas tiles.",
     k_legend_gi_scene},
    {visualization_mode::gi_scene_direct,
     visualization_group::gi,
     "gi_scene_direct",
     "Direct Lighting",
     "The direct lighting the surface cache cards hold at each GI Scene hit: the light that reaches the "
     "surface straight from the sun and the local lights, with their shadows.",
     k_legend_gi_scene},
    {visualization_mode::gi_scene_indirect,
     visualization_group::gi,
     "gi_scene_indirect",
     "Indirect Lighting",
     "The indirect lighting the surface cache cards hold at each GI Scene hit: the light that has bounced "
     "between surfaces at least once.",
     k_legend_gi_scene},
    {visualization_mode::gi_direct_lighting_updates,
     visualization_group::gi,
     "gi_direct_lighting_updates",
     "Direct Lighting Updates",
     "How recently each card page's direct lighting was updated. Pages near the camera and in view are updated "
     "most often; the frame's budget decides the rest.",
     k_legend_gi_direct_lighting_updates},
    {visualization_mode::gi_indirect_lighting_updates,
     visualization_group::gi,
     "gi_indirect_lighting_updates",
     "Indirect Lighting Updates",
     "How recently each card page's indirect lighting (radiosity) was updated, on twice the time scale of the "
     "direct lighting updates.",
     k_legend_gi_indirect_lighting_updates},
    {visualization_mode::gi_screen_probe_frames,
     visualization_group::gi,
     "gi_screen_probe_frames",
     "Screen Probe Frames Accumulated",
     "How many frames the screen probe gather's temporal filter has accumulated at each pixel, in red over a "
     "grey copy of the image: full red at its maximum.",
     k_legend_gi_screen_probe_frames},
    {visualization_mode::gi_radiosity_frames,
     visualization_group::gi,
     "gi_radiosity_frames",
     "Radiosity Num Frames Accumulated",
     "How many frames the radiosity of each 8x8 tile of the cards has accumulated, from black (none) to white "
     "(4, the most), with every tile outlined.",
     k_legend_gi_radiosity_frames},
    {visualization_mode::gi_card_atlas,
     visualization_group::gi,
     "gi_card_atlas",
     "Card Atlas",
     "The surface cache's physical atlas, fitted to the viewport: the albedo of every resident card page as "
     "it was captured.",
     {}},
    {visualization_mode::gi_card_coverage,
     visualization_group::gi,
     "gi_card_coverage",
     "Card Coverage",
     "Each object's own mesh distance field, traced from the camera. Every hit is colored by how close that "
     "object's cards come to covering it, which shows where and why the cards miss a surface.",
     k_legend_gi_card_coverage},
    {visualization_mode::gi_object_grid,
     visualization_group::gi,
     "gi_object_grid",
     "Object Grid",
     "Each GI Scene hit, colored by how close the objects that the object grid lists there come to "
     "covering it with their cards. A hit that Card Coverage shows as covered but this view does not points "
     "to an object missing from the grid.",
     k_legend_gi_object_grid},

    // -- Particles ------------------------------------------------------------
    {visualization_mode::particle_overdraw,
     visualization_group::particles,
     "particle_overdraw",
     "Overdraw",
     "How many particle layers each pixel shaded this frame, over the darkened image: every fragment a particle "
     "rasterizes counts, including the texels its texture leaves transparent, a half-resolution particle as a "
     "quarter and a Write Velocity emitter's motion draw as one more. Octagon primitives, a smaller Max Screen Size "
     "and half resolution bring it down.",
     k_legend_particle_overdraw},

    // -- Clusters -------------------------------------------------------------
    {visualization_mode::cluster_levels,
     visualization_group::clusters,
     "cluster_levels",
     "Levels of Detail",
     "The level of detail of the cluster each pixel shows. Each level holds about half the triangles of the one before "
     "it, and a model shows several at once: the coarsest whose error covers less than a pixel of the image.",
     k_legend_cluster_levels},
    {visualization_mode::clusters,
     visualization_group::clusters,
     "clusters",
     "Clusters",
     "The cluster each pixel shows, in a color of its own. Clusters should cover about the same number of pixels near and "
     "far.",
     k_legend_clusters},
    {visualization_mode::cluster_triangles,
     visualization_group::clusters,
     "cluster_triangles",
     "Triangles",
     "The triangle each pixel shows, in a color of its own.",
     k_legend_clusters},
});

/// Whether every group's modes stand together in the table, as get_visualization_modes(group) reads them.
constexpr auto are_groups_contiguous() -> bool
{
    for(size_t i = 0; i < k_visualization_modes.size(); ++i)
    {
        for(size_t j = i + 1; j < k_visualization_modes.size(); ++j)
        {
            if(k_visualization_modes[j].group != k_visualization_modes[i].group)
            {
                continue;
            }
            for(size_t k = i + 1; k < j; ++k)
            {
                if(k_visualization_modes[k].group != k_visualization_modes[i].group)
                {
                    return false;
                }
            }
        }
    }
    return true;
}
static_assert(are_groups_contiguous(), "Each group's visualization modes stand together in the table.");

// Drift guards: the enum is the editor-side mirror of the engine's debug pass ids.
static_assert(static_cast<int>(visualization_mode::velocity) == rendering::deferred::debug_pass_velocity,
              "visualization_mode drifted from deferred::debug_pass_velocity");
static_assert(static_cast<int>(visualization_mode::ao_bent_normals) == rendering::deferred::debug_pass_ao_bent_normals,
              "visualization_mode drifted from deferred::debug_pass_ao_bent_normals");
static_assert(static_cast<int>(visualization_mode::exposure) == rendering::deferred::debug_pass_exposure,
              "visualization_mode drifted from deferred::debug_pass_exposure");
static_assert(static_cast<int>(visualization_mode::gi_scene) == rendering::deferred::debug_pass_gi_scene,
              "visualization_mode drifted from deferred::debug_pass_gi_scene");
static_assert(static_cast<int>(visualization_mode::gi_card_atlas) ==
                  rendering::deferred::debug_pass_gi_card_atlas,
              "visualization_mode drifted from deferred::debug_pass_gi_card_atlas");
static_assert(static_cast<int>(visualization_mode::gi_card_coverage) ==
                  rendering::deferred::debug_pass_gi_card_coverage,
              "visualization_mode drifted from deferred::debug_pass_gi_card_coverage");
static_assert(static_cast<int>(visualization_mode::gi_scene_albedo) ==
                  rendering::deferred::debug_pass_gi_scene_albedo,
              "visualization_mode drifted from deferred::debug_pass_gi_scene_albedo");
static_assert(static_cast<int>(visualization_mode::gi_object_grid) == rendering::deferred::debug_pass_gi_object_grid,
              "visualization_mode drifted from deferred::debug_pass_gi_object_grid");
static_assert(static_cast<int>(visualization_mode::gi_surface_cache) ==
                  rendering::deferred::debug_pass_gi_surface_cache,
              "visualization_mode drifted from deferred::debug_pass_gi_surface_cache");
static_assert(static_cast<int>(visualization_mode::gi_scene_direct) ==
                  rendering::deferred::debug_pass_gi_scene_direct,
              "visualization_mode drifted from deferred::debug_pass_gi_scene_direct");
static_assert(static_cast<int>(visualization_mode::gi_scene_indirect) ==
                  rendering::deferred::debug_pass_gi_scene_indirect,
              "visualization_mode drifted from deferred::debug_pass_gi_scene_indirect");
static_assert(static_cast<int>(visualization_mode::gi_reflection_rays) ==
                  rendering::deferred::debug_pass_gi_reflection_rays,
              "visualization_mode drifted from deferred::debug_pass_gi_reflection_rays");
static_assert(static_cast<int>(visualization_mode::gi_reflection_view) ==
                  rendering::deferred::debug_pass_gi_reflection_view,
              "visualization_mode drifted from deferred::debug_pass_gi_reflection_view");
static_assert(static_cast<int>(visualization_mode::gi_geometry_normals) ==
                  rendering::deferred::debug_pass_gi_geometry_normals,
              "visualization_mode drifted from deferred::debug_pass_gi_geometry_normals");
static_assert(static_cast<int>(visualization_mode::gi_scene_normals) ==
                  rendering::deferred::debug_pass_gi_scene_normals,
              "visualization_mode drifted from deferred::debug_pass_gi_scene_normals");
static_assert(static_cast<int>(visualization_mode::gi_scene_emissive) ==
                  rendering::deferred::debug_pass_gi_scene_emissive,
              "visualization_mode drifted from deferred::debug_pass_gi_scene_emissive");
static_assert(static_cast<int>(visualization_mode::gi_card_weights) ==
                  rendering::deferred::debug_pass_gi_card_weights,
              "visualization_mode drifted from deferred::debug_pass_gi_card_weights");
static_assert(static_cast<int>(visualization_mode::gi_direct_lighting_updates) ==
                  rendering::deferred::debug_pass_gi_direct_lighting_updates,
              "visualization_mode drifted from deferred::debug_pass_gi_direct_lighting_updates");
static_assert(static_cast<int>(visualization_mode::gi_indirect_lighting_updates) ==
                  rendering::deferred::debug_pass_gi_indirect_lighting_updates,
              "visualization_mode drifted from deferred::debug_pass_gi_indirect_lighting_updates");
static_assert(static_cast<int>(visualization_mode::gi_radiosity_frames) ==
                  rendering::deferred::debug_pass_gi_radiosity_frames,
              "visualization_mode drifted from deferred::debug_pass_gi_radiosity_frames");
static_assert(static_cast<int>(visualization_mode::gi_screen_probe_frames) ==
                  rendering::deferred::debug_pass_gi_screen_probe_frames,
              "visualization_mode drifted from deferred::debug_pass_gi_screen_probe_frames");
static_assert(static_cast<int>(visualization_mode::gi_overview) == rendering::deferred::debug_pass_gi_overview,
              "visualization_mode drifted from deferred::debug_pass_gi_overview");
static_assert(static_cast<int>(visualization_mode::gi_performance_overview) ==
                  rendering::deferred::debug_pass_gi_performance_overview,
              "visualization_mode drifted from deferred::debug_pass_gi_performance_overview");
static_assert(static_cast<int>(visualization_mode::particle_overdraw) ==
                  rendering::deferred::debug_pass_particle_overdraw,
              "visualization_mode drifted from deferred::debug_pass_particle_overdraw");
static_assert(static_cast<int>(visualization_mode::decal_overdraw) == rendering::deferred::debug_pass_decal_overdraw,
              "visualization_mode drifted from deferred::debug_pass_decal_overdraw");
static_assert(static_cast<int>(visualization_mode::surface_overdraw) == rendering::deferred::debug_pass_surface_overdraw,
              "visualization_mode drifted from deferred::debug_pass_surface_overdraw");
static_assert(static_cast<int>(visualization_mode::surface_layers) == rendering::deferred::debug_pass_surface_layers,
              "visualization_mode drifted from deferred::debug_pass_surface_layers");
static_assert(static_cast<int>(visualization_mode::cluster_triangles) == rendering::deferred::debug_pass_cluster_triangles,
              "visualization_mode drifted from deferred::debug_pass_cluster_triangles");
static_assert(static_cast<int>(visualization_mode::clusters) == rendering::deferred::debug_pass_clusters,
              "visualization_mode drifted from deferred::debug_pass_clusters");
static_assert(static_cast<int>(visualization_mode::cluster_levels) == rendering::deferred::debug_pass_cluster_levels,
              "visualization_mode drifted from deferred::debug_pass_cluster_levels");
static_assert(static_cast<int>(visualization_mode::terrain_sun_shadow) ==
                  rendering::deferred::debug_pass_terrain_sun_shadow,
              "visualization_mode drifted from deferred::debug_pass_terrain_sun_shadow");

} // namespace

auto get_visualization_modes() -> hpp::span<const visualization_mode_entry>
{
    return {k_visualization_modes.data(), k_visualization_modes.size()};
}

auto get_visualization_groups() -> hpp::span<const visualization_group_entry>
{
    return {k_visualization_groups.data(), k_visualization_groups.size()};
}

auto get_visualization_modes(visualization_group group) -> hpp::span<const visualization_mode_entry>
{
    // The table stores each group's modes contiguously, so the run is [first, last).
    size_t first = k_visualization_modes.size();
    size_t last = 0;
    for(size_t i = 0; i < k_visualization_modes.size(); ++i)
    {
        if(k_visualization_modes[i].group != group)
        {
            continue;
        }
        first = std::min(first, i);
        last = i + 1;
    }
    if(first >= last)
    {
        return {};
    }
    return {k_visualization_modes.data() + first, last - first};
}

auto find_visualization_group(visualization_group group) -> const visualization_group_entry*
{
    for(const auto& entry : k_visualization_groups)
    {
        if(entry.group == group)
        {
            return &entry;
        }
    }
    return nullptr;
}

auto find_visualization_group(hpp::string_view name) -> const visualization_group_entry*
{
    for(const auto& entry : k_visualization_groups)
    {
        if(name == entry.name)
        {
            return &entry;
        }
    }
    return nullptr;
}

auto find_visualization_mode(int value) -> const visualization_mode_entry*
{
    for(const auto& entry : k_visualization_modes)
    {
        if(static_cast<int>(entry.mode) == value)
        {
            return &entry;
        }
    }
    return nullptr;
}

auto find_visualization_mode(hpp::string_view name) -> const visualization_mode_entry*
{
    for(const auto& entry : k_visualization_modes)
    {
        if(name == entry.name)
        {
            return &entry;
        }
    }
    return nullptr;
}

auto to_string(visualization_mode mode) -> const char*
{
    const auto* entry = find_visualization_mode(static_cast<int>(mode));
    return entry != nullptr ? entry->name : "unknown";
}

} // namespace unravel
