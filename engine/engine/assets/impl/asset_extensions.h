#pragma once
#include "engine/scripting/script.h"
#include <engine/engine_export.h>
#include <filesystem/filesystem.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <string>
#include <hpp/string_view.hpp>
#include <vector>

namespace gfx
{
struct texture;
struct shader;
} // namespace gfx

namespace unravel
{
class mesh;
class material;
struct prefab;
struct scene_prefab;
struct animation_clip;
struct animation_controller;
struct physics_material;
struct foliage_type;
class destructible;

/// The version of the physics data a compiled destructible holds: it changes when Box3D's hull or compound format
/// does, so those assets compile again.
ENGINE_EXPORT auto get_destructible_physics_version() -> uint64_t;
class foliage_store;
struct audio_clip;
struct video_clip;
struct script;
struct plugin_library;
struct font;
struct ui_tree;
struct style_sheet;

} // namespace unravel

namespace ex
{

template<typename T>
auto get_suported_formats() -> const std::vector<std::string>&
{
    static_assert(!std::is_same_v<T, T>, "get_suported_formats must be specialized for this type");
    static const std::vector<std::string> result = {};
    return result;
}

template<typename T>
auto get_suported_dependencies_formats() -> const std::vector<std::string>&;


template<>
inline auto get_suported_formats<unravel::font>() -> const std::vector<std::string>&
{
    static std::vector<std::string> formats = {".ttf", ".otf"};
    return formats;
}

/// The texture format that describes a texture a camera renders into (a Render Texture, render_texture.h) instead of
/// holding an image.
inline auto get_render_texture_format() -> const std::string&
{
    static const std::string format = ".rtex";
    return format;
}

template<>
inline auto get_suported_formats<gfx::texture>() -> const std::vector<std::string>&
{
    static std::vector<std::string> formats = {".etex", ".png", ".jpg", ".jpeg", ".tga", ".dds", ".ktx", ".ktx2", ".pvr", ".exr", ".hdr", ".bmp", ".gif", ".psd", get_render_texture_format()};
    return formats;
}

template<>
inline auto get_suported_formats<unravel::mesh>() -> const std::vector<std::string>&
{
    static std::vector<std::string> formats = {".emesh", ".gltf", ".glb", ".obj", ".fbx", ".FBX", ".dae", ".blend", ".3ds"};
    return formats;
}

template<>
inline auto get_suported_formats<unravel::audio_clip>() -> const std::vector<std::string>&
{
    static std::vector<std::string> formats = {".eaudioclip", ".ogg", ".wav", ".flac", ".mp3"};
    return formats;
}

template<>
inline auto get_suported_formats<unravel::video_clip>() -> const std::vector<std::string>&
{
    static std::vector<std::string> formats = {".mp4", ".m4v", ".mov"};
    return formats;
}

template<>
inline auto get_suported_dependencies_formats<gfx::shader>() -> const std::vector<std::string>&
{
    static std::vector<std::string> formats = {".sh"};
    return formats;
}

/// A graph material's shader includes engine shader files (asset_compiler::resolve_graph_material_shader_dependencies)
/// and calls material functions (.mgraph).
template<>
inline auto get_suported_dependencies_formats<unravel::material>() -> const std::vector<std::string>&
{
    static std::vector<std::string> formats = {".sh", ".mgraph"};
    return formats;
}

template<>
inline auto get_suported_dependencies_formats<unravel::ui_tree>() -> const std::vector<std::string>&
{
    static std::vector<std::string> formats = {".rcss"};
    return formats;
}

template<>
inline auto get_suported_formats<gfx::shader>() -> const std::vector<std::string>&
{
    // Deliberately not ".shader" - is_format matches by substring, and that extension would claim ".sh" headers.
    static std::vector<std::string> formats = {".eshader"};
    return formats;
}

template<>
inline auto get_suported_formats<unravel::material>() -> const std::vector<std::string>&
{
    static std::vector<std::string> formats = {".mat", ".ematerial"};
    return formats;
}

template<>
inline auto get_suported_formats<unravel::animation_clip>() -> const std::vector<std::string>&
{
    static std::vector<std::string> formats = {".anim"};
    return formats;
}

template<>
inline auto get_suported_formats<unravel::animation_controller>() -> const std::vector<std::string>&
{
    // Deliberately not ".anim..." - is_format matches by substring, and a controller extension
    // starting with ".anim" would claim clip files.
    static std::vector<std::string> formats = {".actrl"};
    return formats;
}

template<>
inline auto get_suported_formats<unravel::prefab>() -> const std::vector<std::string>&
{
    static std::vector<std::string> formats = {".pfb"};
    return formats;
}

template<>
inline auto get_suported_formats<unravel::scene_prefab>() -> const std::vector<std::string>&
{
    static std::vector<std::string> formats = {".spfb"};
    return formats;
}

template<>
inline auto get_suported_formats<unravel::physics_material>() -> const std::vector<std::string>&
{
    static std::vector<std::string> formats = {".phm", ".ephmaterial"};
    return formats;
}

/// Deliberately sharing no substring with another format: is_format matches by substring.
template<>
inline auto get_suported_formats<unravel::foliage_type>() -> const std::vector<std::string>&
{
    static std::vector<std::string> formats = {".foliage"};
    return formats;
}

/// A model cut into pieces. Deliberately sharing no substring with another format: is_format matches by substring.
template<>
inline auto get_suported_formats<unravel::destructible>() -> const std::vector<std::string>&
{
    static std::vector<std::string> formats = {".destructible"};
    return formats;
}

/// A destructible reads its model's compiled file, so a new compile of the model compiles it again.
template<>
inline auto get_suported_dependencies_formats<unravel::destructible>() -> const std::vector<std::string>&
{
    return get_suported_formats<unravel::mesh>();
}

/// A Foliage component's placed instances, written by the foliage tools.
template<>
inline auto get_suported_formats<unravel::foliage_store>() -> const std::vector<std::string>&
{
    static std::vector<std::string> formats = {".finst"};
    return formats;
}

template<>
inline auto get_suported_formats<unravel::script>() -> const std::vector<std::string>&
{
    static std::vector<std::string> formats = {".cs"};
    return formats;
}

template<>
inline auto get_suported_formats<unravel::plugin_library>() -> const std::vector<std::string>&
{
    static std::vector<std::string> formats = {".dll", ".so", ".dylib"};
    return formats;
}

template<>
inline auto get_suported_formats<unravel::ui_tree>() -> const std::vector<std::string>&
{
    static std::vector<std::string> formats = {".rhtml"};
    return formats;
}

template<>
inline auto get_suported_formats<unravel::style_sheet>() -> const std::vector<std::string>&
{
    static std::vector<std::string> formats = {".rcss"};
    return formats;
}

inline auto get_all_formats() -> const std::vector<std::vector<std::string>>&
{
    static const std::vector<std::vector<std::string>> types = {ex::get_suported_formats<gfx::texture>(),
                                                                ex::get_suported_formats<gfx::shader>(),
                                                                ex::get_suported_formats<unravel::material>(),
                                                                ex::get_suported_formats<unravel::mesh>(),
                                                                ex::get_suported_formats<unravel::animation_clip>(),
                                                                ex::get_suported_formats<unravel::animation_controller>(),
                                                                ex::get_suported_formats<unravel::audio_clip>(),
                                                                ex::get_suported_formats<unravel::video_clip>(),
                                                                ex::get_suported_formats<unravel::font>(),
                                                                ex::get_suported_formats<unravel::prefab>(),
                                                                ex::get_suported_formats<unravel::scene_prefab>(),
                                                                ex::get_suported_formats<unravel::physics_material>(),
                                                                ex::get_suported_formats<unravel::foliage_type>(),
                                                                ex::get_suported_formats<unravel::foliage_store>(),
                                                                ex::get_suported_formats<unravel::destructible>(),
                                                                ex::get_suported_formats<unravel::script>(),
                                                                ex::get_suported_formats<unravel::plugin_library>(),
                                                                ex::get_suported_formats<unravel::ui_tree>(),
                                                                ex::get_suported_formats<unravel::style_sheet>()};

    return types;
}

/**
 * @brief Whether @p extension (with its dot, any case) is a format some asset type imports.
 */
inline auto is_known_format(const std::string& extension) -> bool
{
    std::string lower = extension;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    for(const auto& formats : get_all_formats())
    {
        if(std::find(formats.begin(), formats.end(), lower) != formats.end())
        {
            return true;
        }
    }
    return false;
}

template<typename T>
inline auto is_format(const std::string& ex) -> bool
{
    if(ex.empty())
    {
        return false;
    }

    const auto& supported = ex::get_suported_formats<T>();
    return std::find_if(std::begin(supported),
                        std::end(supported),
                        [&](const std::string& el)
                        {
                            return el.find(ex) != std::string::npos;
                        }) != std::end(supported);
}

/// Whether @p ex is the extension of a texture that holds an image: a texture format other than a Render Texture's.
inline auto is_image_texture_format(const std::string& ex) -> bool
{
    const auto& formats = get_suported_formats<gfx::texture>();
    return ex != get_render_texture_format() && std::find(formats.begin(), formats.end(), ex) != formats.end();
}

template<typename T>
inline auto get_format_version() -> uint64_t
{
    return 0;
}

// Template specializations for format versions
// Increment these versions when the binary serialization format changes for each asset type
template<>
inline auto get_format_version<unravel::mesh>() -> uint64_t
{
    // 8: per-submesh stable_id, per-bone bind-space bounds, per-LOD submesh bbox recompute.
    // 9: mesh bounds are bind-pose only (import-time animation sampling removed; runtime
    //    pose bounds handle animation-driven expansion).
    // 11: baked sparse signed distance field for GI tracing.
    // 13: One SDF per SUBMESH instead of one per mesh. Submeshes are drawn at their own node
    //     transforms, so a single whole-mesh field cannot be placed correctly for a model whose
    //     submeshes differ -- it duplicated the entire model once per transform.
    // 12: SDF adjacency computed on position-welded topology, open surfaces fall back to an
    //     unsigned shell.
    // 14: A submesh's SDF covers that submesh alone. It was selected by data group, which is the
    //     MATERIAL index, so every submesh sharing a material baked that whole group -- each one
    //     carrying its siblings' geometry at its own transform.
    // 15: fields are bounded by a TOTAL voxel budget, not only by a per-axis resolution cap. The
    //     per-axis cap alone permitted 16.7M voxels in one field, so a model split into many
    //     submeshes overran the atlas several times over and the bake cost hours of voxel work.
    // 16: fields bake from LOD 2 by default rather than the base topology. A DEFAULT counts as a
    //     bake-algorithm change for every asset that never overrode it -- their .meta files carry
    //     no value to compare, so nothing else would notice the switch and they would keep the
    //     field baked from full detail.
    // 17: unsigned SHELL fields classify bricks in the field's own space. The stored voxels are
    //     `unsigned - thickness`, but brick classification and the empty-brick distance used the
    //     raw unsigned value, so every empty entry over-reported by exactly the thickness -- an
    //     over-estimate, which is the one direction a conservative field may never err in, and a
    //     trace stepped that far too much and passed through the shell. It also stops the interior
    //     of a thick shell being stored as surface bricks, so a scene of open meshes uses far less
    //     atlas.
    // 18: triangles carrying no surface -- zero-area slivers and non-finite positions -- no longer
    //     reach the bake or the bounds. The renderer discards them, so such a submesh looks empty in
    //     the viewport, but their corners still sized the field: measured extents of 7,000 to 10,000
    //     units on a scene whose buildings are tens across, giving voxels of 40+ units. Since an
    //     unsigned shell is floored at one voxel, those fields traced as solid blocks swallowing
    //     whole streets, sourced from geometry nobody could see.
    // 19: a submesh whose geometry is scattered over more than 32x its largest connected piece is
    //     REFUSED a field rather than given an unusable one. The voxel comes from the bounds, so
    //     parts spread far apart each fall below one voxel and what the bake produced was a blob the
    //     size of the spread, tracing as solid geometry that is not there. Refusing costs the GI
    //     contribution of parts too small to have contributed usefully; the field cost a
    //     neighbourhood. The sliver threshold also moved from 1e-6 to 1e-3 in the same pass.
    // 20: the closedness test now requires every welded edge to be shared by EXACTLY two faces,
    //     and triangles whose corners weld together no longer contribute topology. Double-sided
    //     sheet geometry (the engine's own plane primitive is two coincident, oppositely wound
    //     sheets) previously counted as closed, its cancelling pseudonormals made every voxel's
    //     sign floating-point noise, and the field baked as random brick-quantised walls and
    //     stairs. Such geometry now takes the unsigned-shell path. UV-sphere pole slivers also
    //     stop poisoning the pole pseudonormals.
    // 21: skinned submeshes are refused a field. The bake reads bind-pose vertices and skinning
    //     rewrites the surface every frame, so the field could only ever occlude as a rigid
    //     bind-pose statue pinned to the entity's root transform. The runtime walk also refuses
    //     stale fields, so this bump is what reclaims the disk and atlas space they held.
    // 22: fields carry the baked geometry's own box (mesh_sdf::surface_bounds). The grid rounds up to whole
    //     bricks on the max side only, so the box cannot be recovered from the field bounds, and the composed
    //     distance's per-axis box bound grew by that slack times the placement's scale.
    // 23: a flat axis centres a sample layer on the sheet. Between two layers an unsigned sheet never read below
    //     half a voxel, so the GI trace's half-voxel surface expand let rays pass through scaled planes (floors).
    // 24: a chain's coarser levels sign open surfaces with the finest level's vote reach. Each level's own reach
    //     (four voxel diagonals) signed a 1.6 m layer behind a vault's back faces inside at 0.4 m voxels, which
    //     the GI cascade's coarse-first distance composed above the floor slab another submesh holds.
    // 25: mesh cards are built at compile time and stored in the mesh asset, one set per submesh for its imported
    //     material's sidedness, from LOD 1 by default, instead of on first use at runtime.
    // 26: a skinned submesh reaching more bones than one draw takes is split into submeshes whose palettes fit. Its
    //     bones past the palette size were encoded as an invalid palette index and skinned wrong on every draw path.
    // 27: each skinned vertex keeps its four strongest bone weights, scaled to sum to one. A sum off one moved the
    //     position the shaders shade away from where the vertex is drawn (double-sided normals flipped).
    // 29: a binary document (serialization/binary_archive.h) starting with 32 zero bytes: triangles, bone weights and
    //     the GI source geometry are packed lists, vectors, quaternions and colors single values.
    // 30: every vertex holds a colour (Color0, 4 x Uint8) and a second UV set (TexCoord1): the file's first colour set
    //     or white, its second UV set or a copy of the first; the mesh records which channels the file had.
    // 31: the mesh keeps its morph targets (blend shapes): names, default weights and sparse position and normal
    //     deltas of the vertices they move, which the skin split copies with their vertices.
    // 32: every imported mesh's bitangent points along growing v. The tangents Assimp computes for a mesh without
    //     its own pointed against it, which read a normal map's green channel the other way round on that mesh.
    // 35: generated LODs drop separate pieces smaller than a level's error unless that empties most of a submesh, a
    //     level that is not smaller is left out instead of ending the chain, a submesh split at nearly every vertex
    //     that stalls on its seams is simplified again across them, and Preserve Area thins and grows leaf cards with
    //     vertex copies after the mesh's own vertices; the GI bakes those leaf cards from full detail.
    // 36: a mesh whose coarser levels grow their pieces (Preserve Area) keeps its full-detail level's box (detail_bbox)
    //     beside the box of every level, so its size on screen and its height measure the object as drawn up close.
    // 37: a mesh keeps the box its leaf cards fill, or its own without them (canopy_bbox), and Canopy Normals bends
    //     their normals toward it.
    // 38: a mesh keeps its leaf cards' area at full detail (canopy_leaf_area), which GI spreads through its canopy.
    // 39: a mesh keeps the box of a plant's trunk (trunk_bbox) and the points of its convex hull (hull_points), which a
    //     Foliage Type's colliders are made from.
    // 40: a level of detail keeps how far it lies from full detail (lod_load_data::shape_error, common_shape_error), which
    //     decides how close to the camera it may take over.
    //
    // NOTE: the compiled asset is a function of the BAKE ALGORITHM, not only of the source
    // mesh. Any change to mesh_sdf_baker that alters its output needs a bump here, or existing
    // projects silently keep the field produced by the previous code. The same holds for the card builder.
    return 40;
}

/// The mesh format that describes a shape for a generator (unravel::mesh_shape) instead of holding geometry.
inline auto get_mesh_shape_format() -> const std::string&
{
    static const std::string format = ".emesh";
    return format;
}

/// The version of what the shape generators (unravel::mesh_shape) build from an .emesh description: a new one whenever a
/// generator builds other geometry from the same numbers, so that the shapes compile again and nothing else does.
inline auto get_mesh_shape_generator_version() -> uint64_t
{
    // 1: the generators the built-in shapes first shipped with.
    // 2: the plane's lower sheet is its upper sheet wound the other way, so both sheets hold the same texture
    //    coordinates at each point.
    // 3: a texture reads upright and unmirrored from outside on every face of the cubes and on the rounded cube's
    //    edges and corners, and runs around the axis of the lathed shapes (sphere, cylinder, capsule, cone,
    //    torus), upright on their sides.
    return 3;
}

template<>
inline auto get_format_version<unravel::material>() -> uint64_t
{
    // 5: graph materials (the graph, the hash of its shader's code).
    // 6: compiled graph materials keep copies of the material functions their graph calls.
    // 7: every material is a graph: a PBR material's file compiles as the Standard graph (legacy_pbr_material).
    // 8: the Standard graph's Metalness parameter and map are named Metallic and Metallic Map.
    // 9: compiled graph materials keep their binding (material_graph_binding): loading one compiles nothing.
    // 10: material domains: a binding keeps its domain (surface, decal, post-process) and the domain's traits.
    // 11: a decal writes the channels its output sets by value as well as by link.
    // 12: Blend Mode and Shading Model on the Surface Output, kept in the binding.
    // 13: the translucency pass's options (Order Independent, Cast Shadow, Depth Prepass, Write Velocity) in the binding.
    // 14: lit surfaces of the translucency pass keep whether their shader has the "gi" variant.
    // 15: and whether it has the GI Reflections variants.
    // 18: a binary document starting with 32 zero bytes: the binding's parameters, textures and static switches are
    //     lists, the material function copies one object keyed by function, vectors, quaternions and colors single
    //     values.
    // 19: a binding keeps whether its shader has the particle variants (Particle Use).
    // 20: and whether it reads a terrain's layers (Terrain Layers).
    // 21: and whether a mesh's reads the terrain under it (Terrain Surface, Height Above Terrain).
    // 22: a graph's own vertex shader has the foliage variants.
    // 23: the foliage variants read a plant's index as two 16-bit halves (foliage_gpu_record).
    // 25: the card capture variant clips a masked or dithered surface and runs Discard nodes when the impostor bake asks
    //     it to (u_card_capture_clip).
    // 26: a surface's shader has the "foliage" variant, whose far plants take on the ground under them, and its binding
    //     keeps the stage it reads the ground at.
    // 27: a mesh's pixels read the share of the light a plant's base gets (v_lod_params.z) and not the clip position
    //     (v_pos), which nothing read.
    // 28: and the share of the ambient light a plant's canopy lets through (v_lod_params.w).
    // 29: a graph's own vertex shader has the foliage velocity variants: a plant's World Position Offset that animates
    //     draws its motion.
    // 30: its foliage variants sway by the type's Wind Stiffness and Branch Sway.
    // 31: and lay over by the bend a plant's record carries (foliage_instance_bend).
    // 32: and turn over about the plant's base where bodies press it, its normal and tangents with it.
    // 33: an opaque surface's shader has the "cluster_surface" variant, and its binding keeps where its
    //     parameters hold its Fade and its Camera Fade Distance.
    return 33;
}

template<>
inline auto get_format_version<unravel::animation_clip>() -> uint64_t
{
    // 2: clips carry authored events and curves.
    // 3: channels carry the source rest pose (rest-aligned retargeting).
    // 4: node_index size_t -> uint32_t
    // 6: a binary document starting with 32 zero bytes: the keys are packed lists, vectors, quaternions and colors
    //    single values.
    // 7: clips keep the morph target curves of their file, named after the targets.
    return 7;
}

template<>
inline auto get_format_version<unravel::animation_controller>() -> uint64_t
{
    // 3: a binary document starting with 32 zero bytes: vectors, quaternions and colors are single values.
    return 3;
}

template<>
inline auto get_format_version<unravel::physics_material>() -> uint64_t
{
    // 2: rolling resistance.
    // 4: a binary document starting with 32 zero bytes: vectors, quaternions and colors are single values.
    // 5: fracture and load strength. 6: no contact stiffness and damping.
    return 6;
}

template<>
inline auto get_format_version<unravel::foliage_type>() -> uint64_t
{
    // 3: the impostor settings and the handles of its baked atlases. 4: how it sways in the wind.
    // 5: how it thins out and takes the ground's colour far away. 6: how dark its plants are at their base.
    // 7: how dark the middle of its canopy is in ambient light. 8: where its impostor draws its far form.
    // 9: the far canopy and the colour the impostor's bake gives it. 10: how its plants collide.
    // 11: how stiff it stands in the wind and how far its branches sway. 12: how far bodies lay its plants over.
    // 13: Auto Interaction and Auto Collision.
    return 13;
}

template<>
inline auto get_format_version<unravel::destructible>() -> uint64_t
{
    // 1: the recipe, pieces, bonds, chunks, hulls, the compound and the pieces mesh.
    // 2: the recipe's cut scale.
    // 3: the compound tells its pieces apart and is made at the cut scale. Pieces drop chunk and closed, bonds their
    //    normal, chunks keep only their pieces and hull (hull_points holds piece corners alone), and the report drops
    //    open_mesh.
    // 4: bonds keep their normal, which measures their area at the object's scale.
    // 5: a chunk whose hull is much larger than its pieces keeps no hull.
    // 6: GI parts, each with a distance field and cards in a mesh of their own. The pieces and that mesh are saved as
    //    a mesh is, so a change to the mesh format compiles destructibles again.
    return ((6 ^ unravel::get_destructible_physics_version()) << 32) + get_format_version<unravel::mesh>();
}

template<>
inline auto get_format_version<unravel::foliage_store>() -> uint64_t
{
    // 2: the largest scale of the store a deploy thinned it out of, and the density it thinned it to.
    // 3: the generated plants erased by hand. 4: the fingerprint and placement of what the last Generate grew.
    return 4;
}

template<>
inline auto get_format_version<unravel::audio_clip>() -> uint64_t
{
    // 2: the compiled clip keeps the source codec's bytes (encoded_sound) and decodes at load.
    // 3: a lossless source (WAV, FLAC) is stored as Vorbis by its import settings, Vorbis by default.
    // 5: a binary document starting with 32 zero bytes.
    return 5;
}

template<>
inline auto get_format_version<unravel::video_clip>() -> uint64_t
{
    // 3: the clip's data lies in a file of its own beside the compiled clip.
    // 4: the coded size, read with the bit depth and chroma from the stream's own headers.
    return 4;
}

template<>
inline auto get_format_version<gfx::texture>() -> uint64_t
{
    return 1;
}

template<>
inline auto get_format_version<gfx::shader>() -> uint64_t
{
    // 1: bgfx shader binary version 12 (raw buffer bindings, reflected texture dimensions).
    //    bgfx refuses to load older binaries, and a shader whose sources did not change keeps
    //    its old binary unless this bumps.
    // 2: bgfx shader binary version 13.
    // 3: bgfx shader binary version 14 (16-bit uniform array sizes).
    // 5: the variants are a binary document (serialization/binary_archive.h) starting with 32 zero bytes.
    // 6: SPIR-V and WGSL attribute lists say which i_data each instance input is (bgfx::instanceDataToId).
    return 6;
}

template<>
inline auto get_format_version<unravel::prefab>() -> uint64_t
{
    // 2: compiled as a binary document (serialization/binary_archive.h) starting with 32 zero bytes.
    // 3: fractions that are the short decimal of a float are stored as that float, marked.
    return 3;
}

template<>
inline auto get_format_version<unravel::scene_prefab>() -> uint64_t
{
    // 2: compiled as a binary document (serialization/binary_archive.h) starting with 32 zero bytes.
    // 3: fractions that are the short decimal of a float are stored as that float, marked.
    return 3;
}

inline auto get_format_version(const std::string& extension) -> uint64_t
{
    if(is_format<gfx::texture>(extension))
    {
        return get_format_version<gfx::texture>();
    }

    if(is_format<gfx::shader>(extension))
    {
        return get_format_version<gfx::shader>();
    }

    if(extension == get_mesh_shape_format())
    {
        // A compiled shape is a mesh made by a generator: it changes with either.
        constexpr uint64_t generator_versions = 1000;
        return get_format_version<unravel::mesh>() * generator_versions + get_mesh_shape_generator_version();
    }

    if(is_format<unravel::mesh>(extension))
    {
        return get_format_version<unravel::mesh>();
    }
    
    if(is_format<unravel::material>(extension))
    {
        return get_format_version<unravel::material>();
    }
    
    if(is_format<unravel::animation_clip>(extension))
    {
        return get_format_version<unravel::animation_clip>();
    }
    
    if(is_format<unravel::animation_controller>(extension))
    {
        return get_format_version<unravel::animation_controller>();
    }

    if(is_format<unravel::physics_material>(extension))
    {
        return get_format_version<unravel::physics_material>();
    }

    if(is_format<unravel::foliage_type>(extension))
    {
        return get_format_version<unravel::foliage_type>();
    }

    if(is_format<unravel::foliage_store>(extension))
    {
        return get_format_version<unravel::foliage_store>();
    }

    if(is_format<unravel::destructible>(extension))
    {
        return get_format_version<unravel::destructible>();
    }
    
    if(is_format<unravel::audio_clip>(extension))
    {
        return get_format_version<unravel::audio_clip>();
    }

    if(is_format<unravel::video_clip>(extension))
    {
        return get_format_version<unravel::video_clip>();
    }

    if(is_format<unravel::prefab>(extension))
    {
        return get_format_version<unravel::prefab>();
    }

    if(is_format<unravel::scene_prefab>(extension))
    {
        return get_format_version<unravel::scene_prefab>();
    }

    return 0;
}

template<typename T>
inline auto get_format(bool include_dot = true) -> std::string
{
    auto format = get_suported_formats<T>().front();
    if(include_dot)
    {
        return format;
    }
    return format.substr(1);
}

/**
 * @brief True when the last path segment has a filename extension (e.g. ".spfb").
 *
 * Allocation-free scan from the end. Leading-dot names (".gitignore") are not
 * treated as having an extension.
 */
inline auto has_filename_extension(const std::string& key) noexcept -> bool
{
    if(key.empty())
    {
        return false;
    }
    for(std::size_t i = key.size(); i-- > 0;)
    {
        const char c = key[i];
        if(c == '/' || c == '\\')
        {
            return false;
        }
        if(c == '.')
        {
            const bool has_chars_after = (i + 1) < key.size();
            const bool not_leading_dot =
                (i > 0) && key[i - 1] != '/' && key[i - 1] != '\\';
            return has_chars_after && not_leading_dot;
        }
    }
    return false;
}

/**
 * @brief True for runtime/embedded instance keys such as "engine:/embedded/cube".
 *
 * These keys intentionally have no filename extension and must not be rewritten.
 */
inline auto is_embedded_key(const std::string& key) noexcept -> bool
{
    constexpr const char* k_embedded_marker = ":/embedded/";
    return key.find(k_embedded_marker) != std::string::npos;
}

/**
 * @brief True when @p key should be used as-is (has an extension or is embedded).
 */
/**
 * @brief Source path a compiled artifact was built from: drops the ".asset" suffix and the renderer
 * extension a shader variant appends after it ("a.001_b.png.asset" -> "a.001_b.png",
 * "x.eshader.asset.dxbc" -> "x.eshader"). Every '.' of the source name is kept, which
 * fs::reduce_trailing_extensions cannot do: it cut "a.001_b.png.asset" down to "a.001_b". A path
 * without the compiled suffix is reduced the old way.
 */
inline auto get_source_path_from_compiled(const fs::path& compiled) -> fs::path
{
    constexpr hpp::string_view compiled_suffix = ".asset";
    const std::string name = compiled.filename().string();
    const size_t suffix_pos = name.rfind(compiled_suffix);
    if(suffix_pos != std::string::npos && suffix_pos > 0)
    {
        const hpp::string_view rest = hpp::string_view(name).substr(suffix_pos + compiled_suffix.size());
        const bool is_compiled_suffix =
            rest.empty() || (rest.front() == '.' && rest.find('.', 1) == hpp::string_view::npos);
        if(is_compiled_suffix)
        {
            return compiled.parent_path() / name.substr(0, suffix_pos);
        }
    }
    return fs::reduce_trailing_extensions(compiled);
}

inline auto should_keep_key_as_is(const std::string& key) noexcept -> bool
{
    return has_filename_extension(key) || is_embedded_key(key);
}

/**
 * @brief Appends a supported extension when @p key has none.
 *
 * Call only when @ref should_keep_key_as_is returns false. Tries each supported
 * format for @tparam T against the filesystem; the first existing candidate wins.
 * If none exist, appends the primary format for @tparam T.
 */
template<typename T>
inline auto resolve_key_missing_extension(const std::string& key) -> std::string
{
    fs::error_code err;
    for(const auto& format : get_suported_formats<T>())
    {
        std::string candidate;
        candidate.reserve(key.size() + format.size());
        candidate.assign(key);
        candidate.append(format);
        if(fs::exists(fs::resolve_protocol(candidate), err))
        {
            return candidate;
        }
    }
    return key + get_format<T>();
}

template<typename T>
inline auto get_suported_formats_with_wildcard() -> std::vector<std::string>
{
    auto formats = get_suported_formats<T>();
    for(auto& fmt : formats)
    {
        fmt.insert(fmt.begin(), '*');
    }

    return formats;
}

inline auto get_meta_format() -> const std::string&
{
    static const std::string result = ".meta";
    return result;
}


inline auto get_meta_directory_no_slash(const std::string& prefix = {}) -> std::string
{
    return prefix + "data";
}

inline auto get_data_directory_no_slash(const std::string& prefix = {}) -> std::string
{
    return prefix + "data";
}

inline auto get_compiled_directory_no_slash(const std::string& prefix = {}) -> std::string
{
    return prefix + "compiled";
}

inline auto get_meta_directory(const std::string& prefix = {}) -> std::string
{
    return get_meta_directory_no_slash(prefix + ":/");
}

inline auto get_data_directory(const std::string& prefix = {}) -> std::string
{
    return get_data_directory_no_slash(prefix + ":/");
}

inline auto get_compiled_directory(const std::string& prefix = {}) -> std::string
{
    return get_compiled_directory_no_slash(prefix + ":/");
}

/// The pack, at a protocol's root ("app:/" + this), that a deployed game reads the protocol's compiled
/// assets and asset index from.
inline auto get_pack_file_name() -> std::string
{
    return "content.pak";
}

/// The asset index at a protocol's root ("app:/" + this): every asset's uid, location and import data, which
/// the game loads before any asset. A deployed game reads it from the protocol's pack, or loose.
inline auto get_asset_index_file_name() -> std::string
{
    return "assets.index";
}

/// The patch of level `level` (1, 2, ...) beside a protocol's pack: "content_p1.pak". The game mounts
/// the levels in order after the pack, from 1 up to the first one missing, so a higher level wins.
inline auto get_patch_pack_file_name(std::uint32_t level) -> std::string
{
    return "content_p" + std::to_string(level) + ".pak";
}

/// The names of the texture sets a web build can ship, one per block-compression family a browser's GPU may read.
inline constexpr std::array<const char*, 3> TEXTURE_SET_NAMES = {"bc", "astc", "etc2"};

/// The browser graphics APIs by the names the page, the engine's --graphics and the deploy give them
/// (game/web/wwwroot/graphics.js).
inline constexpr const char* WEBGPU_GRAPHICS_NAME = "webgpu";
inline constexpr const char* WEBGL2_GRAPHICS_NAME = "webgl2";

/// The names of the shader sets a web build can ship: the graphics APIs the page may start the game with.
inline constexpr std::array<const char*, 2> SHADER_SET_NAMES = {WEBGPU_GRAPHICS_NAME, WEBGL2_GRAPHICS_NAME};

/**
 * @brief The pack beside a protocol's pack that holds a web build's set `set`: a texture set (TEXTURE_SET_NAMES,
 * "content_astc.pak") or a shader set (SHADER_SET_NAMES, "content_webgl2.pak"), whose names differ. A web build with
 * several sets of a kind ships those files only in their packs; the page downloads the set it chose, and the game
 * mounts that pack over the protocol's pack.
 */
inline auto get_set_pack_file_name(const std::string& set) -> std::string
{
    return "content_" + set + ".pak";
}

/// The image beside a deployed game's executable that the game shows as its window's icon, where the executable
/// cannot carry one (Linux).
inline auto get_window_icon_file_name() -> std::string
{
    return "icon.png";
}


inline auto get_type(const std::string& ex, bool is_directory = false) -> const std::string&
{
    if(ex == get_render_texture_format())
    {
        static const std::string result = "Render Texture";
        return result;
    }
    if(is_format<gfx::texture>(ex))
    {
        static const std::string result = "Texture";
        return result;
    }
    if(is_format<gfx::shader>(ex))
    {
        static const std::string result = "Shader";
        return result;
    }
    if(is_format<unravel::material>(ex))
    {
        static const std::string result = "Material";
        return result;
    }
    if(is_format<unravel::mesh>(ex))
    {
        static const std::string result = "Mesh";
        return result;
    }
    if(is_format<unravel::animation_clip>(ex))
    {
        static const std::string result = "Animation Clip";
        return result;
    }
    if(is_format<unravel::audio_clip>(ex))
    {
        static const std::string result = "Audio Clip";
        return result;
    }
    if(is_format<unravel::video_clip>(ex))
    {
        static const std::string result = "Video Clip";
        return result;
    }
    if(is_format<unravel::prefab>(ex))
    {
        static const std::string result = "Prefab";
        return result;
    }
    if(is_format<unravel::scene_prefab>(ex))
    {
        static const std::string result = "Scene";
        return result;
    }
    if(is_format<unravel::animation_controller>(ex))
    {
        static const std::string result = "Animation Controller";
        return result;
    }
    if(is_format<unravel::physics_material>(ex))
    {
        static const std::string result = "Physics Material";
        return result;
    }
    if(is_format<unravel::foliage_type>(ex))
    {
        static const std::string result = "Foliage Type";
        return result;
    }
    if(is_format<unravel::destructible>(ex))
    {
        static const std::string result = "Destructible";
        return result;
    }
    if(is_format<unravel::foliage_store>(ex))
    {
        static const std::string result = "Foliage Instances";
        return result;
    }
    if(is_format<unravel::script>(ex))
    {
        static const std::string result = "Script";
        return result;
    }
    if(is_format<unravel::plugin_library>(ex))
    {
        static const std::string result = "Library";
        return result;
    }
    if(is_format<unravel::font>(ex))
    {
        static const std::string result = "Font";
        return result;
    }
    if(is_format<unravel::ui_tree>(ex))
    {
        static const std::string result = "UI Tree";
        return result;
    }
    if(is_format<unravel::style_sheet>(ex))
    {
        static const std::string result = "Style Sheet";
        return result;
    }
    if(is_directory)
    {
        static const std::string result = "Folder";
        return result;
    }

    static const std::string result;
    return result;
}

inline auto is_binary(const std::string& ex) -> bool
{
    // Binary formats (compiled/processed assets). A Render Texture's source is a text description.
    if(ex == get_render_texture_format())
    {
        return false;
    }
    if(is_format<gfx::texture>(ex))
    {
        // Most texture formats are binary, except some like .hdr which can be text-based
        // But for simplicity, we'll consider all texture formats as binary
        return true;
    }
    if(is_format<unravel::mesh>(ex))
    {
        // .emesh is the text of a shape description, and source formats like .obj, .gltf can be text
        // Check for binary formats specifically
        return ex == ".glb" || ex == ".fbx" || ex == ".FBX" || 
               ex == ".blend" || ex == ".3ds" || ex == ".dae";
    }
    if(is_format<unravel::audio_clip>(ex))
    {
        // Audio formats are typically binary
        return true;
    }
    if(is_format<unravel::video_clip>(ex))
    {
        return true;
    }
    if(is_format<gfx::shader>(ex))
    {
        // .eshader files are text-based
        return false;
    }
    if(is_format<unravel::material>(ex))
    {
        // .mat and .ematerial are typically text-based (JSON/XML)
        return false;
    }
    if(is_format<unravel::animation_clip>(ex))
    {
        // .anim files are typically text-based
        return false;
    }
    if(is_format<unravel::prefab>(ex))
    {
        // .pfb files are typically text-based
        return false;
    }
    if(is_format<unravel::scene_prefab>(ex))
    {
        // .spfb files are typically text-based
        return false;
    }
    if(is_format<unravel::animation_controller>(ex))
    {
        // .actrl files are text (associative archive)
        return false;
    }
    if(is_format<unravel::physics_material>(ex))
    {
        // Physics material files are typically text-based
        return false;
    }
    if(is_format<unravel::foliage_type>(ex))
    {
        // .foliage files are text (associative archive)
        return false;
    }
    if(is_format<unravel::destructible>(ex))
    {
        // .destructible files are text (associative archive)
        return false;
    }
    if(is_format<unravel::foliage_store>(ex))
    {
        // .finst files are binary documents
        return true;
    }
    if(is_format<unravel::script>(ex))
    {
        // .cs script files are text-based
        return false;
    }
    if(is_format<unravel::plugin_library>(ex))
    {
        return true;
    }
    if(is_format<unravel::font>(ex))
    {
        // Font files (.ttf, .otf) are binary
        return true;
    }
    if(is_format<unravel::ui_tree>(ex))
    {
        // .rhtml files are text-based
        return false;
    }
    if(is_format<unravel::style_sheet>(ex))
    {
        // .rcss files are text-based
        return false;
    }

    // Unknown format, assume text-based for safety
    return false;
}

template<typename T>
inline auto get_type() -> const std::string&
{
    if constexpr(std::is_same_v<T, gfx::texture>)
    {
        static const std::string result = "Texture";
        return result;
    }
    if constexpr(std::is_same_v<T, gfx::shader>)
    {
        static const std::string result = "Shader";
        return result;
    }
    if constexpr(std::is_same_v<T, unravel::material>)
    {
        static const std::string result = "Material";
        return result;
    }
    if constexpr(std::is_same_v<T, unravel::mesh>)
    {
        static const std::string result = "Mesh";
        return result;
    }
    if constexpr(std::is_same_v<T, unravel::animation_clip>)
    {
        static const std::string result = "Animation Clip";
        return result;
    }
    if constexpr(std::is_same_v<T, unravel::audio_clip>)
    {
        static const std::string result = "Audio Clip";
        return result;
    }
    if constexpr(std::is_same_v<T, unravel::video_clip>)
    {
        static const std::string result = "Video Clip";
        return result;
    }
    if constexpr(std::is_same_v<T, unravel::prefab>)
    {
        static const std::string result = "Prefab";
        return result;
    }
    if constexpr(std::is_same_v<T, unravel::scene_prefab>)
    {
        static const std::string result = "Scene";
        return result;
    }
    if constexpr(std::is_same_v<T, unravel::animation_controller>)
    {
        static const std::string result = "Animation Controller";
        return result;
    }
    if constexpr(std::is_same_v<T, unravel::physics_material>)
    {
        static const std::string result = "Physics Material";
        return result;
    }
    if constexpr(std::is_same_v<T, unravel::foliage_type>)
    {
        static const std::string result = "Foliage Type";
        return result;
    }
    if constexpr(std::is_same_v<T, unravel::destructible>)
    {
        static const std::string result = "Destructible";
        return result;
    }
    if constexpr(std::is_same_v<T, unravel::foliage_store>)
    {
        static const std::string result = "Foliage Instances";
        return result;
    }
    if constexpr(std::is_same_v<T, unravel::script>)
    {
        static const std::string result = "Script";
        return result;
    }
    if constexpr(std::is_same_v<T, unravel::plugin_library>)
    {
        static const std::string result = "Library";
        return result;
    }
    if constexpr(std::is_same_v<T, unravel::script_library>)
    {
        static const std::string result = "Scripts";
        return result;
    }
    if constexpr(std::is_same_v<T, unravel::font>)
    {
        static const std::string result = "Font";
        return result;
    }
    if constexpr(std::is_same_v<T, unravel::ui_tree>)
    {
        static const std::string result = "UI Tree";
        return result;
    }
    if constexpr(std::is_same_v<T, unravel::style_sheet>)
    {
        static const std::string result = "Style Sheet";
        return result;
    }

    static const std::string result;
    return result;
}

} // namespace ex
