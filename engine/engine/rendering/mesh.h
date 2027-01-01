#pragma once
#include <engine/engine_export.h>
#include <engine/animation/animation_humanoid.h>
#include <engine/assets/asset_handle.h>
#include <engine/rendering/gi/gi_mesh_cards.h>
#include <engine/rendering/gi/mesh_sdf.h>
#include <engine/rendering/gi/mesh_sdf_baker.h>
#include <engine/rendering/lod_screen_sizes.h>
#include <engine/rendering/material.h>
#include <engine/rendering/morph_targets.h>
#include <base/basetypes.hpp>
#include <graphics/eviction.h>
#include <graphics/graphics.h>
#include <hpp/optional.hpp>
#include <hpp/span.hpp>
#include <hpp/uuid.hpp>
#include <math/math.h>

#include <limits>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace gfx
{
struct vertex_buffer;
struct index_buffer;
} // namespace gfx

namespace unravel
{
class camera;

namespace triangle_flags
{
enum e
{
    none = 0,
    degenerate = 0x1,
};
} // namespace triangle_flags

enum class mesh_status
{
    not_prepared,
    preparing,
    prepared
};

/**
 * @brief Structure describing how a skinned mesh should be bound to any bones
 * that influence its vertices.
 */
class skin_bind_data
{
public:
    /**
     * @brief Describes how a bone influences a specific vertex.
     */
    struct vertex_influence
    {
        ///< The index of the vertex influenced by the bone.
        uint32_t vertex_index = 0;
        ///< The weight of the influence.
        float weight = 0.0f;
    };
    using vertex_influence_array_t = std::vector<vertex_influence>;

    /**
     * @brief Describes the vertices that are connected to the referenced bone and how much influence it has on them.
     */
    struct bone_influence
    {
        ///< The unique identifier of the bone.
        std::string bone_id;
        ///< The "bind pose" or "offset" transform of the bone.
        math::transform bind_pose_transform;
        ///< List of vertices influenced by the bone.
        vertex_influence_array_t influences;
        ///< Bone-space bounds of all vertices influenced by this bone (vertex positions
        ///< pre-multiplied by the bind pose transform). Transforming this box by the bone's
        ///< world transform yields a conservative world-space bound of the skinned vertices,
        ///< enabling frustum culling of animated meshes. May be unpopulated for legacy assets.
        math::bbox bounds{};
    };
    using bone_influence_array_t = std::vector<bone_influence>;

    /**
     * @brief Contains per-vertex influence and weight information.
     */
    struct vertex_data
    {
        ///< List of bones that influence this vertex.
        std::vector<int32_t> influences;
        ///< List of weights for each influence.
        std::vector<float> weights;
        ///< Index of the palette to which this vertex has been assigned.
        int32_t palette;
        ///< The index of the original vertex.
        uint32_t original_vertex;
    };
    using vertex_data_array_t = std::vector<vertex_data>;

    /**
     * @brief Adds influence information for a specific bone.
     *
     * @param bone The bone influence information to add.
     */
    void add_bone(const bone_influence& bone);

    /**
     * @brief Removes any bones that do not contain any influences.
     */
    void remove_empty_bones();

    /**
     * @brief Constructs a list of bone influences and weights for each vertex based on the binding data provided.
     *
     * @param vertex_count The total number of vertices.
     * @param vertex_remap The remap array for vertices.
     * @param table The output table of vertex data.
     */
    void build_vertex_table(uint32_t vertex_count,
                            const std::vector<uint32_t>& vertex_remap,
                            vertex_data_array_t& table);

    /**
     * @brief Remaps the vertex references stored in the binding based on the supplied remap array.
     *
     * @param remap The remap array.
     */
    void remap_vertices(const std::vector<uint32_t>& remap);

    /**
     * @brief Retrieves a list of all bones that influence the skin in some way.
     *
     * @return const bone_influence_array_t& The list of bone influences.
     */
    auto get_bones() const -> const bone_influence_array_t&;

    /**
     * @brief Retrieves a list of all bones that influence the skin in some way.
     *
     * @return bone_influence_array_t& The list of bone influences.
     */
    auto get_bones() -> bone_influence_array_t&;

    /**
     * @brief Checks whether the skin data has any bones.
     *
     * @return true If there are bones.
     * @return false If there are no bones.
     */
    auto has_bones() const -> bool;

    struct bone_query
    {
        const bone_influence* bone{};
        int index{-1};
    };

    /**
     * @brief Finds a bone by its unique identifier.
     *
     * @param id The unique identifier of the bone.
     * @return const bone_influence* Pointer to the bone influence data if found, otherwise nullptr.
     */
    auto find_bone_by_id(const std::string& id) const -> bone_query;

    /**
     * @brief Releases memory allocated for vertex influences in each stored bone.
     */
    void clear_vertex_influences();

    /**
     * @brief Clears out the bone information stored in this object.
     */
    void clear();

private:
    bone_influence_array_t bones_; ///< List of bones that influence the skin mesh vertices.
};

/**
 * @brief Outlines a collection of bones that influence a given set of faces/vertices in the mesh.
 */
class bone_palette
{
public:
    using bone_index_map_t = std::map<uint32_t, uint32_t>;

    /**
     * @brief Constructs a bone palette with the given size.
     *
     * @param paletteSize The maximum size of the palette.
     */
    bone_palette(uint32_t paletteSize);

    /**
     * @brief Gathers the matrices ready for drawing the skinned mesh: one per palette bone, identity for a bone
     * without a node or bind data.
     *
     * @param node_transforms The node transforms.
     * @param bind_data The skin bind data.
     * @return The skinning matrices, in a per-thread buffer valid until this thread's next call.
     */
    auto get_skinning_matrices(const std::vector<math::mat4>& node_transforms, const skin_bind_data& bind_data) const
        -> const std::vector<math::mat4>&;

    /// The skinning matrix of the palette's bone at @p index, as get_skinning_matrices gives it.
    auto get_skinning_matrix(size_t index, const std::vector<math::mat4>& node_transforms, const skin_bind_data& bind_data) const
        -> math::mat4;

    /**
     * @brief Assigns the specified bones to this bone palette.
     *
     * @param bones The bones to assign.
     */
    void assign_bones(const std::vector<uint32_t>& bones);

    /**
     * @brief Translates the specified bone index into its associated position in the palette.
     *
     * @param bone_index The bone index.
     * @return uint32_t The position in the palette, or -1 if not found.
     */
    auto translate_bone_to_palette(uint32_t bone_index) const -> uint32_t;

    /**
     * @brief Retrieves the maximum vertex blend index for this palette.
     *
     * @return int32_t The maximum vertex blend index.
     */
    auto get_maximum_blend_index() const -> int32_t;

    /**
     * @brief Retrieves the maximum size of the palette.
     *
     * @return uint32_t The maximum size of the palette.
     */
    auto get_maximum_size() const -> uint32_t;

    /**
     * @brief Retrieves the identifier of the data group assigned to the submesh of the mesh reserved for this bone
     * palette.
     *
     * @return uint32_t The data group identifier.
     */
    auto get_data_group() const -> uint32_t;

    /**
     * @brief Retrieves the indices of the bones referenced by this palette.
     *
     * @return const std::vector<uint32_t>& The list of bone indices.
     */
    auto get_bones() const -> const std::vector<uint32_t>&;

    /**
     * @brief Sets the maximum vertex blend index for this palette.
     *
     * @param index The maximum vertex blend index.
     */
    void set_maximum_blend_index(int index);

    /**
     * @brief Sets the identifier of the data group assigned to the submesh of the mesh reserved for this bone palette.
     *
     * @param group The data group identifier.
     */
    void set_data_group(uint32_t group);

protected:
    ///< Sorted list of bones in this palette.
    bone_index_map_t bones_lut_;
    ///< Main palette of indices that reference the bones outlined in the main skin binding data.
    std::vector<uint32_t> bones_;
    ///< The data group identifier used to separate the mesh data into submeshes relevant tothis bone palette.
    uint32_t data_group_id_;
    ///< The maximum size of the palette.
    uint32_t maximum_size_;
    ///< The maximum vertex blend index for this palette.
    int32_t maximum_blend_index_;
};

/// Whether a mesh built in code by a mesh::create_* call also gets the distance field global illumination
/// represents it by. A shape that is an asset (an .emesh file) carries the field its compile baked instead.
enum class primitive_sdf : uint8_t
{
    /// No field: the mesh renders, and neither occludes nor bounces indirect light.
    none,
    /// A field baked before the call returns (mesh::generate_sdf), on the calling thread and the thread pool.
    baked,
};

/// How mesh::generate_lods_for_load_data builds the levels of a mesh.
struct lod_options
{
    /// A submesh made of many small separate pieces (leaf cards, needles, twigs) drops whole pieces and grows the ones
    /// that stay, so it keeps its area: a tree keeps its canopy. The model import option Preserve Area.
    bool preserve_area = false;
};

/**
 * @brief Main class representing a 3D mesh with support for different LODs, submeshes, and skinning.
 */
class mesh
{
public:
    /// The fewest triangles of a submesh that is drawn from clusters (cluster_pass) where its mesh names no other number: each
    /// instance costs an indirect draw then, where those of a batch share one.
    static constexpr uint32_t DEFAULT_MIN_CLUSTER_TRIANGLES = 4096;

    /**
     * @brief Structure describing an individual "piece" of the mesh, often grouped by material, but can be any
     * arbitrary collection of triangles.
     */
    struct submesh
    {
        ///< The unique user assigned "data group" that can be used to separate submeshes.
        uint32_t data_group_id{0};
        ///< The beginning vertex for this batch.
        int32_t vertex_start{-1};
        ///< Number of vertices included in this batch.
        uint32_t vertex_count{0};
        ///< The initial face, from the index buffer, to render in this batch.
        int32_t face_start{-1};
        ///< Number of faces to render in this batch.
        uint32_t face_count{0};

        math::bbox bbox{};

        bool skinned{};
        ///< How many levels of detail, from full detail on, draw it with at least load_data::min_cluster_triangles triangles.
        ///< Known at full detail alone.
        uint8_t dense_lods{0};

        ///< Import-stable identifier (hash of the source mesh name + disambiguation).
        ///< Survives reimports that reorder submeshes; 0 means "not assigned" and callers
        ///< should fall back to the submesh array index.
        uint32_t stable_id{0};
    };

    struct info
    {
        ///< Structure describing LOD level information.
        struct lod_info
        {
            ///< Number of triangles in this LOD.
            uint32_t triangles = 0;
            ///< Percentage of triangles in this LOD.
            float percent = 0.0f;
        };

        ///< Total number of vertices.
        uint32_t vertices = 0;
        ///< Total number of triangles.
        uint32_t triangles = 0;
        ///< Total number of submeshes.
        uint32_t submeshes = 0;
        ///< Total number of data groups(materials).
        uint32_t data_groups = 0;
        ///< Information about each LOD level.
        std::vector<lod_info> lods;
        ///< CPU memory of the vertex data, and of the index data of every LOD.
        std::string vertex_memory;
        std::string index_memory;
        ///< Whether the source file had vertex colours; without them every vertex is white.
        bool vertex_colors = false;
        ///< How many UV sets the source file had (at most 2); a missing second set copies the first.
        uint32_t uv_sets = 1;
        ///< How many morph targets the mesh has, and how many of its vertices they move.
        uint32_t morph_targets = 0;
        uint32_t morphed_vertices = 0;
    };

    /// What global illumination keeps for this mesh: its distance fields and its surface cache cards.
    struct gi_info
    {
        ///< Submeshes with a distance field.
        uint32_t fields = 0;
        ///< Fields baked as unsigned shells (two-sided).
        uint32_t two_sided_fields = 0;
        ///< Surface bricks of the finest levels (8^3 voxels each).
        uint32_t surface_bricks = 0;
        ///< The finest and the coarsest voxel edge over the finest levels, in local units.
        float min_voxel_size = 0.0f;
        float max_voxel_size = 0.0f;
        ///< Every level of every field, as loaded; and the finest levels alone, which is what the GI atlas holds when
        ///< every field is resident at full detail.
        std::string field_memory;
        std::string finest_field_memory;
        ///< Where the cards come from: compiled with the asset, built at runtime, or disabled.
        std::string card_source;
        ///< Submeshes with a compiled card set, their cards, and the most one submesh has.
        uint32_t card_sets = 0;
        uint32_t cards = 0;
        uint32_t max_cards_per_submesh = 0;
        ///< The compiled cards, as loaded; and the card table one placement of the whole mesh takes on the GPU.
        std::string card_memory;
        std::string card_table_memory;
    };

    /**
     * @brief Structure describing data for a single triangle in the mesh.
     */
    struct triangle
    {
        ///< Data group identifier for this triangle.
        uint32_t data_group_id = 0;
        ///< Indices of the vertices in this triangle.
        std::array<uint32_t, 3> indices = {0, 0, 0};
        ///< Flags for this triangle.
        uint8_t flags = 0;
    };

    using triangle_array_t = std::vector<triangle>;
    using submesh_array_t = std::vector<submesh*>;
    using bone_palette_array_t = std::vector<bone_palette>;
    using submesh_array_indices_t = std::vector<size_t>;
    using submesh_array_map_t = std::map<uint32_t, submesh_array_indices_t>;

    using data_group_submesh_map_t = std::map<uint32_t, submesh_array_t>;
    using byte_array_t = std::vector<uint8_t>;

    /**
     * @brief Structure describing a LOD level with its own index buffer and submeshes.
     */
    struct lod_level
    {
        ///< Owns system_ib_; the hardware index buffer shares it while bgfx uploads it
        gfx::eviction::backing_buffer system_ib_backing_;
        ///< System memory index buffer for this LOD
        uint32_t* system_ib_{nullptr};
        ///< Hardware index buffer for this LOD
        std::shared_ptr<void> hardware_ib_;
        ///< Number of faces in this LOD
        uint32_t face_count_{0};
        ///< Submeshes for this LOD (face ranges may differ from base LOD)
        submesh_array_t submeshes_;
        ///< Cached skinned submesh indices per data group
        submesh_array_map_t skinned_submesh_indices_;
        ///< Cached non-skinned submesh indices per data group
        submesh_array_map_t non_skinned_submesh_indices_;
        ///< See lod_load_data::simplification_error
        float simplification_error_{0.0f};
    };

    struct armature_node
    {
        ///< Name of the armature node.
        std::string name;
        ///< Local transform of the armature node.
        math::transform local_transform;
        ///< Children nodes of this armature node.
        std::vector<std::unique_ptr<armature_node>> children;
        ///< submesh indices affected by this node
        std::vector<uint32_t> submeshes;

        int index{-1};
    };

    /**
     * @brief Structure describing a LOD level in load_data (for serialization).
     */
    struct lod_load_data
    {
        ///< Index buffer data for this LOD (as uint32_t array)
        std::vector<uint32_t> index_data;
        ///< Number of faces in this LOD
        uint32_t face_count = 0;
        ///< Submeshes for this LOD (face ranges may differ from base LOD)
        std::vector<mesh::submesh> submeshes;
        ///< The simplifier's error of the level, in shape and attributes: a mean around the worst vertex. Like the two
        ///< after it the largest of any submesh, as a share of the diameter of that submesh's bounding sphere, and
        ///< infinite where it is not known (here a level that dropped leaf cards)
        float simplification_error = 0.0f;
        ///< How far the level lies from full detail at most (measure_lod_shape_errors)
        float shape_error = std::numeric_limits<float>::infinity();
        ///< The same for all but the farthest hundredth of the level, which says how the surface as a whole changed
        float common_shape_error = std::numeric_limits<float>::infinity();
    };

    /**
     * @brief Struct used for mesh construction.
     */
    struct load_data
    {
        ///< The format of the vertex data.
        bgfx::VertexLayout vertex_format;
        ///< Vertex data buffer.
        std::vector<uint8_t> vertex_data;
        ///< Total number of vertices.
        uint32_t vertex_count = 0;
        ///< Triangle data buffer.
        triangle_array_t triangle_data;
        ///< Total number of triangles.
        uint32_t triangle_count = 0;
        ///< submeshes descriptions
        std::vector<mesh::submesh> submeshes;
        ///< Total number of materials.
        uint32_t material_count = 0;
        ///< Skin data for this mesh.
        skin_bind_data skin_data;
        ///< True if skinning was baked into topology (vertex duplication + palette index encoding) during compilation.
        bool skin_is_prepared = false;
        ///< Bone palette bones per palette/submesh index. Used to restore palettes without running bind_skin.
        std::vector<std::vector<uint32_t>> bone_palette_bones;
        ///< Root node of the armature.
        std::unique_ptr<armature_node> root_node = nullptr;

        ///< The box holding every vertex any level draws.
        math::bbox bbox{};
        ///< The box of the full-detail level, set when coarser levels grow past it (lod_options::preserve_area grows
        ///< kept pieces about their centres); empty when it is bbox.
        math::bbox detail_bbox{};
        ///< The box a plant's leaf cards fill in the mesh's root space, or the whole mesh without separate cards
        ///< (mesh::bake_canopy), whose inscribed ellipsoid is its canopy; empty for a mesh with bones or morph targets.
        math::bbox canopy_bbox{};
        ///< How far bake_canopy bent the leaf cards' normals toward the canopy's (0 to 1; 0 when it bent none): what an
        ///< impostor baked from the mesh shows.
        float canopy_normals = 0.0f;
        ///< The area of the leaf cards' faces at full detail in the mesh's root space, one side counted (mesh::bake_canopy):
        ///< the plant's leaf area, which its canopy spreads through. 0 without separate cards.
        float canopy_leaf_area = 0.0f;
        ///< The fewest triangles of a level of a submesh that is drawn from clusters.
        uint32_t min_cluster_triangles = DEFAULT_MIN_CLUSTER_TRIANGLES;
        ///< The box of a plant's trunk in the mesh's root space (mesh::bake_canopy): square across, its half width the
        ///< trunk's radius, from the trunk's foot up to half the plant's height, or to where its canopy starts if that is
        ///< higher; what a Foliage Type's trunk collider is.
        ///< Empty for a mesh with bones or morph targets.
        math::bbox trunk_bbox{};
        ///< The vertices that reach farthest in a spread of directions, each once, in the mesh's root space
        ///< (mesh::bake_canopy): the points a convex hull around the whole mesh needs, what a Foliage Type's convex
        ///< collider is made from. Empty for a mesh with bones or morph targets.
        std::vector<math::vec3> hull_points;

        ///< Additional LOD levels (LOD 1, 2, 3, ...) with simplified index buffers
        std::vector<lod_load_data> lods;

        ///< UIDs of default materials generated during import, indexed by data_group_id.
        std::vector<hpp::uuid> default_material_uids;

        ///< Humanoid roles set by hand in the model's import settings, over the found ones.
        std::vector<humanoid_bone_override> humanoid_overrides;

        ///< Sparse signed distance fields baked at compile time and used by the GI tracer, ONE
        ///< PER SUBMESH and in submesh order.
        ///
        ///< Per submesh rather than per mesh because submeshes are drawn at their own node
        ///< transforms, which importers routinely differ between. A single field covering the
        ///< whole mesh would have to be placed at several transforms at once to be correct, and
        ///< placing it at each in turn duplicates the entire model once per transform.
        ///
        ///< An individual entry may be invalid when that submesh is degenerate or sub-voxel; the
        ///< vector is empty when the asset opted out entirely.
        std::vector<mesh_sdf> submesh_sdfs;

        ///< Coarser levels for each submesh, [submesh][level], where level 0 here is the FIRST
        ///< level coarser than @ref submesh_sdfs -- which always holds the finest.
        ///
        ///< Split this way rather than storing whole chains so an asset compiled before mips
        ///< existed still loads: its saved field lands in @ref submesh_sdfs and this stays empty,
        ///< which reads as a one-level chain and behaves exactly as it did.
        ///
        ///< The levels exist so the atlas can fall back to one that FITS instead of dropping a
        ///< submesh out of global illumination entirely. Each doubles the voxel, so it holds
        ///< about a quarter of the bricks.
        std::vector<std::vector<mesh_sdf>> submesh_sdf_coarse_mips;

        ///< Card sets built at compile time, ONE PER SUBMESH and in submesh order, each for the submesh's imported
        ///< material sidedness; a submesh without a field holds an empty set. Empty when the asset was compiled
        ///< without cards, which leaves them to the runtime card library.
        std::vector<gi_mesh_cards> submesh_cards;
        ///< The import settings turned card generation off: no submesh gets cards, compiled or at runtime.
        bool are_cards_disabled = false;
        ///< The LOD the cards are built from, compiled and at runtime (clamped to the generated levels).
        uint32_t cards_lod_index = 1;
        ///< Whether the source file had vertex colours; the vertices hold white otherwise.
        bool has_vertex_colors = false;
        ///< How many UV sets the source file had (at most 2); TexCoord1 copies TexCoord0 when it had one.
        uint32_t uv_set_count = 1;
        ///< The mesh's morph targets (blend shapes), their deltas indexed by the final vertices.
        morph_target_data morph_targets;
        ///< The triangles global illumination represents the mesh by when they differ from the rendered ones (a
        ///< shape's plane: its upward sheet, see mesh::create_plane_gi_geometry); without positions otherwise. The
        ///< compiler bakes the field and the cards from them, and the mesh keeps them for cards built at runtime.
        sdf_source_geometry gi_source_geometry;
    };

    /**
     * @brief Constructs a mesh object.
     */
    mesh();

    /**
     * @brief Destructor.
     */
    ~mesh();

    /**
     * @brief Clears out all the mesh data.
     */
    void dispose();

    auto get_info() const -> info;
    /**
     * @brief Binds the mesh data for rendering the selected batch of primitives.
     *
     * @param face_start The starting face index.
     * @param face_count The number of faces to render.
     * @param vertex_start The starting vertex index.
     * @param vertex_count The number of vertices to render.
     */
    void bind_render_buffers_for_submesh(const submesh* submesh, uint32_t lod_index = 0);

    /**
     * @brief As bind_render_buffers_for_submesh, with the position and basis read from @p deform's stream when it
     *        deforms this mesh (stream 0) and the other attributes from the mesh's own buffer (stream 1). With
     *        @p previous_positions, last frame's deformed positions are stream 2, as a_texcoord7 (the velocity pass).
     */
    void bind_render_buffers_for_submesh(const submesh* submesh,
                                         uint32_t lod_index,
                                         const morph_deform_binding* deform,
                                         bool previous_positions = false);

    /**
     * @brief Prepares the mesh with the specified vertex format.
     *
     * @param vertex_format The vertex format to use.
     * @return true If the mesh was successfully prepared.
     * @return false If the mesh preparation failed.
     */
    auto prepare_mesh(const bgfx::VertexLayout& vertex_format) -> bool;

    /**
     * @brief Sets the source of the vertex buffer to pull data from while preparing the mesh.
     *
     * @param source The source vertex data.
     * @param vertex_count The number of vertices.
     * @param source_format The format of the source vertex data.
     * @return true If the vertex source was successfully set.
     * @return false If setting the vertex source failed.
     */
    auto set_vertex_source(byte_array_t&& source, uint32_t vertex_count, const bgfx::VertexLayout& source_format)
        -> bool;

    auto set_bounding_box(const math::bbox& box) -> bool;

    auto set_submeshes(const std::vector<submesh>& submeshes) -> bool;

    /**
     * @brief Adds primitives (triangles) to the mesh.
     *
     * @param triangles The triangles to add.
     * @return true If the primitives were successfully added.
     * @return false If adding the primitives failed.
     */
    auto set_primitives(triangle_array_t&& triangles) -> bool;

    /**
     * @brief Binds the armature tree.
     *
     * @param root The root node of the armature.
     * @return true If the armature was successfully bound.
     * @return false If binding the armature failed.
     */
    auto bind_armature(std::unique_ptr<armature_node>& root) -> bool;

    /**
     * @brief Builds the mesh from compiled load data.
     *
     * @param hardware_copy False keeps the vertices in system memory only, without GPU buffers (headless tools).
     */
    auto load_mesh(load_data&& data, bool hardware_copy = true) -> bool;

    /**
     * @brief Creates a plane geometry.
     *
     * @param format The vertex format.
     * @param width The width of the plane.
     * @param height The height of the plane.
     * @param width_segments The number of segments along the width.
     * @param height_segments The number of segments along the height.
     * @param hardware_copy Whether to use hardware copy.
     * @param sdf Whether the mesh also gets its distance field (see primitive_sdf).
     * @return true If the plane was successfully created.
     * @return false If creating the plane failed.
     */
    auto create_plane(const bgfx::VertexLayout& format,
                      float width,
                      float height,
                      uint32_t width_segments,
                      uint32_t height_segments,
                      bool hardware_copy = true,
                      primitive_sdf sdf = primitive_sdf::none) -> bool;

    /**
     * @brief The triangles global illumination represents a @ref create_plane plane by: its upward sheet alone.
     *
     * The plane renders two coincident, oppositely wound sheets so it shows from both sides. GI represents it by the
     * upward sheet, which bakes signed (solid below). The doubled sheet bakes unsigned, and between two sample layers
     * of the global SDF an unsigned sheet reads half a voxel, so a trace that registers surfaces within half a voxel
     * passes through the floor.
     */
    static auto create_plane_gi_geometry(float width, float height, uint32_t width_segments, uint32_t height_segments)
        -> sdf_source_geometry;

    /**
     * @brief Creates a heightfield on the XZ plane (Y up): vertex grid (segments_x+1)*(segments_z+1).
     * @param heights Row-major samples indexed by z * (segments_x+1) + x, values in arbitrary units scaled by height_scale.
     * @param half_extent_x Half world size along X; vertices span [-half_extent_x, half_extent_x].
     * @param half_extent_z Half world size along Z.
     * @param height_scale Multiplier applied to each height sample before placing along Y.
     */
    auto create_heightfield(const bgfx::VertexLayout& format,
                          hpp::span<const float> heights,
                          uint32_t segments_x,
                          uint32_t segments_z,
                          float half_extent_x,
                          float half_extent_z,
                          float height_scale,
                          bool hardware_copy = true,
                          primitive_sdf sdf = primitive_sdf::none) -> bool;

    /**
     * @brief Creates a cube geometry.
     *
     * @param format The vertex format.
     * @param width The width of the cube.
     * @param height The height of the cube.
     * @param depth The depth of the cube.
     * @param width_segments The number of segments along the width.
     * @param height_segments The number of segments along the height.
     * @param depth_segments The number of segments along the depth.
     * @param hardware_copy Whether to use hardware copy.
     * @param sdf Whether the mesh also gets its distance field (see primitive_sdf).
     * @return true If the cube was successfully created.
     * @return false If creating the cube failed.
     */
    auto create_cube(const bgfx::VertexLayout& format,
                     float width,
                     float height,
                     float depth,
                     uint32_t width_segments,
                     uint32_t height_segments,
                     uint32_t depth_segments,
                     bool hardware_copy = true,
                     primitive_sdf sdf = primitive_sdf::none) -> bool;

    auto create_rounded_cube(const bgfx::VertexLayout& format,
                    float width,
                    float height,
                    float depth,
                    uint32_t width_segments,
                    uint32_t height_segments,
                    uint32_t depth_segments,
                    bool hardware_copy = true,
                    primitive_sdf sdf = primitive_sdf::none) -> bool;

    /**
     * @brief Creates a sphere geometry.
     *
     * @param format The vertex format.
     * @param radius The radius of the sphere.
     * @param stacks The number of stacks.
     * @param slices The number of slices.
     * @param hardware_copy Whether to use hardware copy.
     * @param sdf Whether the mesh also gets its distance field (see primitive_sdf).
     * @return true If the sphere was successfully created.
     * @return false If creating the sphere failed.
     */
    auto create_sphere(const bgfx::VertexLayout& format,
                       float radius,
                       uint32_t stacks,
                       uint32_t slices,
                       bool hardware_copy = true,
                       primitive_sdf sdf = primitive_sdf::none) -> bool;

    /**
     * @brief Creates a cylinder geometry.
     *
     * @param format The vertex format.
     * @param radius The radius of the cylinder.
     * @param height The height of the cylinder.
     * @param stacks The number of stacks.
     * @param slices The number of slices.
     * @param hardware_copy Whether to use hardware copy.
     * @param sdf Whether the mesh also gets its distance field (see primitive_sdf).
     * @return true If the cylinder was successfully created.
     * @return false If creating the cylinder failed.
     */
    auto create_cylinder(const bgfx::VertexLayout& format,
                         float radius,
                         float height,
                         uint32_t stacks,
                         uint32_t slices,
                         bool hardware_copy = true,
                         primitive_sdf sdf = primitive_sdf::none) -> bool;

    /**
     * @brief Creates a capsule geometry.
     *
     * @param format The vertex format.
     * @param radius The radius of the capsule.
     * @param height The height of the capsule.
     * @param stacks The number of stacks.
     * @param slices The number of slices.
     * @param hardware_copy Whether to use hardware copy.
     * @param sdf Whether the mesh also gets its distance field (see primitive_sdf).
     * @return true If the capsule was successfully created.
     * @return false If creating the capsule failed.
     */
    auto create_capsule(const bgfx::VertexLayout& format,
                        float radius,
                        float height,
                        uint32_t stacks,
                        uint32_t slices,
                        bool hardware_copy = true,
                        primitive_sdf sdf = primitive_sdf::none) -> bool;

    /**
     * @brief Creates a cone geometry.
     *
     * @param format The vertex format.
     * @param radius The base radius of the cone.
     * @param height The height of the cone.
     * @param stacks The number of stacks.
     * @param slices The number of slices.
     * @param hardware_copy Whether to use hardware copy.
     * @param sdf Whether the mesh also gets its distance field (see primitive_sdf).
     * @return true If the cone was successfully created.
     * @return false If creating the cone failed.
     */
    auto create_cone(const bgfx::VertexLayout& format,
                     float radius,
                     float height,
                     uint32_t stacks,
                     uint32_t slices,
                     bool hardware_copy = true,
                     primitive_sdf sdf = primitive_sdf::none) -> bool;

    /**
     * @brief Creates a torus geometry.
     *
     * @param format The vertex format.
     * @param outer_radius The outer radius of the torus.
     * @param inner_radius The inner radius of the torus.
     * @param bands The number of bands.
     * @param sides The number of sides.
     * @param hardware_copy Whether to use hardware copy.
     * @param sdf Whether the mesh also gets its distance field (see primitive_sdf).
     * @return true If the torus was successfully created.
     * @return false If creating the torus failed.
     */
    auto create_torus(const bgfx::VertexLayout& format,
                      float outer_radius,
                      float inner_radius,
                      uint32_t bands,
                      uint32_t sides,
                      bool hardware_copy = true,
                      primitive_sdf sdf = primitive_sdf::none) -> bool;

    /**
     * @brief Creates a teapot geometry.
     *
     * @param format The vertex format.
     * @param hardware_copy Whether to use hardware copy.
     * @param sdf Whether the mesh also gets its distance field (see primitive_sdf).
     * @return true If the teapot was successfully created.
     * @return false If creating the teapot failed.
     */
    auto create_teapot(const bgfx::VertexLayout& format,
                       bool hardware_copy = true,
                       primitive_sdf sdf = primitive_sdf::none) -> bool;

    /**
     * @brief Creates an icosahedron geometry.
     *
     * @param format The vertex format.
     * @param hardware_copy Whether to use hardware copy.
     * @param sdf Whether the mesh also gets its distance field (see primitive_sdf).
     * @return true If the icosahedron was successfully created.
     * @return false If creating the icosahedron failed.
     */
    auto create_icosahedron(const bgfx::VertexLayout& format,
                            bool hardware_copy = true,
                            primitive_sdf sdf = primitive_sdf::none) -> bool;

    /**
     * @brief Creates a dodecahedron geometry.
     *
     * @param format The vertex format.
     * @param hardware_copy Whether to use hardware copy.
     * @param sdf Whether the mesh also gets its distance field (see primitive_sdf).
     * @return true If the dodecahedron was successfully created.
     * @return false If creating the dodecahedron failed.
     */
    auto create_dodecahedron(const bgfx::VertexLayout& format,
                             bool hardware_copy = true,
                             primitive_sdf sdf = primitive_sdf::none) -> bool;

    /**
     * @brief Creates an icosphere geometry.
     *
     * @param format The vertex format.
     * @param tesselation_level The level of tesselation.
     * @param hardware_copy Whether to use hardware copy.
     * @param sdf Whether the mesh also gets its distance field (see primitive_sdf).
     * @return true If the icosphere was successfully created.
     * @return false If creating the icosphere failed.
     */
    auto create_icosphere(const bgfx::VertexLayout& format,
                          int tesselation_level,
                          bool hardware_copy = true,
                          primitive_sdf sdf = primitive_sdf::none) -> bool;

    /**
     * @brief Ends the preparation of the mesh and builds the render data.
     *
     * @param hardware_copy Whether to use hardware copy.
     * @param weld Whether to weld vertices.
     * @param optimize Whether to optimize the mesh.
     * @param build_buffers Whether to build the render buffers.
     * @return true If the mesh was successfully prepared.
     * @return false If the mesh preparation failed.
     */
    auto end_prepare(bool hardware_copy = true, bool build_buffers = true, bool weld = false, bool optimize = false)
        -> bool;

    /**
     * @brief Builds the internal vertex buffer.
     *
     * @param hardware_copy Whether to use hardware copy.
     */
    void build_vb(bool hardware_copy = true);

    /**
     * @brief Builds the internal index buffer.
     *
     * @param hardware_copy Whether to use hardware copy.
     */
    void build_ib(bool hardware_copy = true);

    /**
     * @brief Generates edge-triangle adjacency information for the mesh data.
     *
     * @param adjacency The adjacency information output array.
     * @return true If the adjacency information was successfully generated.
     * @return false If generating the adjacency information failed.
     */
    auto generate_adjacency(std::vector<uint32_t>& adjacency) -> bool;

    /**
     * @brief Determines the number of faces stored in the mesh.
     *
     * @return uint32_t The number of faces.
     */
    auto get_face_count() const -> uint32_t;

    /**
     * @brief Determines the number of vertices stored in the mesh.
     *
     * @return uint32_t The number of vertices.
     */
    auto get_vertex_count() const -> uint32_t;

    /**
     * @brief Default bake controls for runtime-generated meshes.
     */
    static auto runtime_sdf_bake_settings() -> mesh_sdf_bake_settings;

    /**
     * @brief Bakes a signed distance field for this mesh from its prepared geometry.
     *
     * For meshes built at runtime, on request: the caller pays the bake where it calls this (or asks a create_*
     * call for it with primitive_sdf::baked). Compiled assets carry a field baked by the asset compiler, which is
     * preferable because it happens once at import rather than on every load; without a field a mesh is
     * invisible to the surface cache -- it neither occludes nor bounces indirect light.
     *
     * Must be called after @ref end_prepare, which is what populates the system-memory vertex
     * and index buffers this reads.
     *
     * @param settings Bake controls. The default resolution is deliberately lower than the
     *                 asset compiler's, since this runs synchronously on load and primitives
     *                 are simple shapes that a coarse field represents well.
     * @return true when a usable field was produced.
     */
    auto generate_sdf(const mesh_sdf_bake_settings& settings = runtime_sdf_bake_settings()) -> bool;

    /**
     * @brief The triangles global illumination represents this mesh by (its distance field and cards) when they
     *        differ from the rendered ones (see @ref create_plane_gi_geometry); nullptr when they are the same.
     */
    auto get_gi_source_geometry() const -> const sdf_source_geometry*;

    /**
     * @brief Finishes a procedurally created mesh: @ref end_prepare, then @ref generate_sdf when @p sdf asks for
     * the field.
     *
     * The single exit point for every create_* primitive, so each of them takes the request the same way.
     */
    auto end_prepare_primitive(bool hardware_copy = true, primitive_sdf sdf = primitive_sdf::none) -> bool;

    /**
     * @brief Retrieves the signed distance field baked for this mesh.
     *
     * Returns an invalid (empty) field when the asset opted out of SDF generation or the
     * bake could not produce one; callers must check @ref mesh_sdf::is_valid.
     *
     * @param submesh_index Index of the submesh, matching the order the renderer draws them in.
     * @return const mesh_sdf& The baked field, in mesh local space.
     */
    auto get_sdf(uint32_t submesh_index = 0, uint32_t mip_level = 0) const -> const mesh_sdf&;

    /**
     * @brief Levels available for a submesh, at least 1 for any submesh that has a field.
     *
     * Level 0 is the finest. A request past the end is clamped to the coarsest, so a caller
     * walking levels never has to bounds check.
     */
    auto get_sdf_mip_count(uint32_t submesh_index) const -> uint32_t;

    /// @brief Number of baked fields, one per submesh. Zero when the mesh has none.
    auto get_sdf_count() const -> uint32_t;

    /**
     * @brief The card set compiled for a submesh, built for its imported material's sidedness.
     *
     * @return The set, or null when the asset carries none (compiled without cards, or a procedurally created mesh):
     *         the runtime card library builds those.
     */
    auto get_gi_cards(uint32_t submesh_index) const -> std::shared_ptr<const gi_mesh_cards>;

    /// @brief Whether the import settings turned card generation off for this mesh.
    auto are_gi_cards_disabled() const -> bool;

    /// @brief The LOD the cards are built from: the asset's setting (1 when it has none), clamped to the LODs held.
    auto get_gi_cards_lod() const -> uint32_t;

    /// @brief What global illumination keeps for this mesh (memory, fields, cards); see gi_info.
    auto get_gi_info() const -> gi_info;

    /**
     * @brief Retrieves the underlying vertex data from the mesh.
     *
     * @return uint8_t* The vertex data.
     */
    auto get_system_vb() -> uint8_t*;

    /**
     * @brief Retrieves the underlying index data from the mesh.
     *
     * @return uint32_t* The index data.
     */
    auto get_system_ib() -> uint32_t*;

    /**
     * @brief The index data of one LOD, which its LOD submeshes' face ranges index (get_submesh).
     *
     * @param lod_index 0 for the base topology.
     * @return The indices, or null for a LOD the mesh does not hold.
     */
    auto get_system_ib(uint32_t lod_index) const -> const uint32_t*;

    /**
     * @brief Retrieves the format of the underlying mesh vertex data.
     *
     * @return const bgfx::VertexLayout& The vertex format.
     */
    auto get_vertex_format() const -> const bgfx::VertexLayout&;

    /**
     * @brief Retrieves the hardware vertex buffer for the mesh (shared across all LODs).
     *
     * The buffer is created with BGFX_BUFFER_COMPUTE_READ so it can be bound to
     * compute-style read buffers in shaders (e.g. vertex pulling).
     *
     * @return std::shared_ptr<gfx::vertex_buffer> The hardware vertex buffer, or null if unavailable.
     */
    auto get_hardware_vb() const -> std::shared_ptr<gfx::vertex_buffer>;

    /**
     * @brief Retrieves the hardware index buffer for a given LOD.
     *
     * The buffer is created with BGFX_BUFFER_COMPUTE_READ so it can be bound to
     * compute-style read buffers in shaders (e.g. vertex pulling).
     *
     * @param lod_index The LOD level (0 = base).
     * @return std::shared_ptr<gfx::index_buffer> The hardware index buffer, or null if unavailable.
     */
    auto get_hardware_ib(uint32_t lod_index = 0) const -> std::shared_ptr<gfx::index_buffer>;

    /**
     * @brief Takes the index buffers of its levels of detail that no draw read for @p idle_frames off the GPU, for a mesh that is
     *        drawn without them, as from clusters. A draw that reads one brings it back (gfx::eviction::drop_idle).
     */
    void drop_idle_indices(uint32_t idle_frames);

    /**
     * @brief Retrieves the skin bind data if this mesh has been bound as a skin.
     *
     * @return const skin_bind_data& The skin bind data.
     */
    auto get_skin_bind_data() const -> const skin_bind_data&;

    /**
     * @brief Retrieves the compiled bone combination palette data if this mesh has been bound as a skin.
     *
     * @return const bone_palette_array_t& The bone palette data.
     */
    auto get_bone_palettes() const -> const bone_palette_array_t&;

    /**
     * @brief Retrieves the armature tree of the mesh.
     *
     * @return const std::unique_ptr<armature_node>& The root node of the armature tree.
     */
    auto get_armature() const -> const std::unique_ptr<armature_node>&;

    /**
     * @brief Computes the accumulated node transform for each submesh.
     *
     * The mesh vertex buffer stores positions in node-local space; the renderer applies
     * each submesh's accumulated armature node transform (relative to the model root) on
     * top. This helper walks the armature tree and returns, for every submesh index, the
     * transform (relative to the model root) of the node that owns that submesh. Submeshes
     * not referenced by any node receive identity.
     *
     * @param lod_index The LOD level whose submesh count is used to size the result.
     * @return std::vector<math::transform> Per-submesh node transforms indexed by submesh index.
     */
    auto get_submesh_node_transforms(uint32_t lod_index = 0) const -> std::vector<math::transform>;

    /**
     * @brief Retrieves information about the submesh of the mesh associated with the specified data group identifier.
     *
     * @param data_group_id The data group identifier.
     * @return const submesh* Pointer to the submesh information.
     */
    auto get_submeshes(uint32_t lod_index = 0) const -> const submesh_array_t&;
    auto get_submesh(uint32_t submesh_index = 0, uint32_t lod_index = 0) const -> const submesh*;
    /**
     * @brief Gets the local bounding box for this mesh: every vertex any of its levels draws, what culling tests.
     *
     * @return const math::bbox& The bounding box.
     */
    auto get_bounds() const -> const math::bbox&;

    /**
     * @brief The local box of the mesh's full-detail level: the object as it is drawn up close, what a Foliage Type
     * measures its size on screen and its height by (a model measures get_bounds). Coarser levels that keep fewer pieces
     * and grow them (lod_options::preserve_area) reach past it; get_bounds holds them too.
     */
    auto get_detail_bounds() const -> const math::bbox&;

    /**
     * @brief The box the mesh's leaf cards fill in its root space (find_card_submeshes), or the whole mesh's for a plant
     * modelled without separate cards (bake_canopy), whose inscribed ellipsoid is the plant's canopy: what canopy
     * normals bend toward and what a Foliage Type's Canopy Occlusion darkens toward the middle of. Empty when the mesh
     * has none, as one with bones or morph targets has none.
     */
    auto get_canopy_bounds() const -> const math::bbox&;

    /**
     * @brief One over the radii of the canopy's ellipsoid, the one inscribed in @p canopy (get_canopy_bounds): its
     * half-extents, none under 5% of the widest, so a canopy as flat as one layer of cards still has a direction out of
     * it everywhere.
     */
    static auto get_canopy_inverse_radii(const math::bbox& canopy) -> math::vec3;

    /// How far the leaf cards' normals were bent toward the canopy's when the mesh was imported (load_data::canopy_normals).
    auto get_canopy_normals() const -> float;

    /// The leaf cards' area at full detail, one side counted (load_data::canopy_leaf_area); 0 without separate cards.
    auto get_canopy_leaf_area() const -> float;

    /// The box of the plant's trunk in the mesh's root space (load_data::trunk_bbox); empty without one.
    auto get_trunk_bounds() const -> const math::bbox&;

    /// The points a convex hull around the whole mesh needs, in its root space (load_data::hull_points); empty
    /// without them.
    auto get_hull_points() const -> const std::vector<math::vec3>&;

    /**
     * @brief Gets the preparation status for this mesh.
     *
     * @return mesh_status The preparation status.
     */
    auto get_status() const -> mesh_status;

    /**
     * @brief Gets the number of material slots this mesh draws with: its highest data group id plus one, because a
     * slot's index is its data group id, so ids need not be contiguous.
     *
     * @return size_t The number of material slots.
     */
    auto get_data_groups_count() const -> size_t;

    /**
     * @brief Gets the default material UIDs generated during import.
     * @return A constant reference to the vector of material UIDs, indexed by data_group_id.
     */
    auto get_default_material_uids() const -> const std::vector<hpp::uuid>&;

    /**
     * @brief Humanoid roles set by hand in the model's import settings, applied over the ones found
     * from the armature's shape when clips are retargeted onto it.
     */
    auto get_humanoid_overrides() const -> const std::vector<humanoid_bone_override>&;

    /**
     * @brief The mesh's morph targets (blend shapes): empty when it has none. Shared, so a deform pass can keep them
     *        while a reload replaces the mesh.
     */
    auto get_morph_targets() const -> const std::shared_ptr<const morph_target_data>&;

    /// Whether the mesh has morph targets.
    auto has_morph_targets() const -> bool;

    /// The mesh's morph targets by the animation curve ids of their names, ascending (make_morph_curve_targets).
    auto get_morph_curve_targets() const -> const std::vector<morph_curve_target>&;

        /**
     * @brief Gets the imported materials generated during import.
     * @return A constant reference to the vector of imported materials.
     */
     auto get_imported_materials() const -> std::vector<asset_handle<material>>;
    /**
     * @brief Gets the number of submeshes for this mesh.
     * @param lod_index LOD index (0 = base, 1+ = simplified)
     * @return size_t The number of submeshes.
     */
    auto get_submeshes_count(uint32_t lod_index = 0) const -> size_t;

    /**
     * @brief Finds the submesh array index matching an import-stable submesh identifier.
     * @param stable_id The stable identifier assigned at import time (see submesh::stable_id).
     * @param lod_index LOD index (0 = base, 1+ = simplified)
     * @return Index of the submesh, or -1 if no submesh carries that id.
     */
    auto find_submesh_index_by_stable_id(uint32_t stable_id, uint32_t lod_index = 0) const -> int;

    /**
     * @brief Gets the number of skinned submeshes for this mesh.
     * @param lod_index LOD index (0 = base, 1+ = simplified)
     * @return size_t The number of skinned submeshes.
     */
    auto get_skinned_submeshes_count(uint32_t lod_index = 0) const -> size_t;
    /**
     * @brief Gets the indices of skinned submeshes for a specific data group.
     * @param data_group_id The data group identifier.
     * @param lod_index LOD index (0 = base, 1+ = simplified)
     * @return const submesh_array_indices_t& The indices of skinned submeshes.
     */
    auto get_skinned_submeshes_indices(uint32_t data_group_id, uint32_t lod_index = 0) const -> const submesh_array_indices_t&;

    /**
     * @brief Gets the number of non-skinned submeshes for this mesh.
     * @param lod_index LOD index (0 = base, 1+ = simplified)
     * @return size_t The number of non-skinned submeshes.
     */
    auto get_non_skinned_submeshes_count(uint32_t lod_index = 0) const -> size_t;
    /**
     * @brief Gets the indices of non-skinned submeshes for a specific data group.
     * @param data_group_id The data group identifier.
     * @param lod_index LOD index (0 = base, 1+ = simplified)
     * @return const submesh_array_indices_t& The indices of non-skinned submeshes.
     */
    auto get_non_skinned_submeshes_indices(uint32_t data_group_id, uint32_t lod_index = 0) const -> const submesh_array_indices_t&;

    /**
     * @brief The data group of the mesh's only submesh, when every level of detail is one submesh that is not skinned,
     *        all of one data group: a draw of the mesh at any level is then submesh 0 with one material.
     * @return The data group, or nothing for every other mesh and for one that is not prepared.
     */
    auto find_sole_submesh_group() const -> hpp::optional<uint32_t>;

    /**
     * @brief Whether every level of detail has the same submeshes, each of the same data group and skinned or not alike: a
     *        submesh index then names one part of the mesh at any level.
     * @return False as well for a mesh that is not prepared.
     */
    auto has_same_submeshes() const -> bool;

    /**
     * @brief Gets the index of a submesh within the submesh array.
     * @param s Pointer to the submesh to find.
     * @param lod_index LOD index (0 = base, 1+ = simplified)
     * @return Index of the submesh, or -1 if not found.
     */
    auto get_submesh_index(const submesh* s, uint32_t lod_index = 0) const -> int;

    /**
     * @brief Gets the number of LOD levels available.
     * @return Number of LODs (including base LOD 0)
     */
    auto get_lod_count() const -> uint32_t;

    /// The screen sizes below which nobody sees that a level is not full detail, on the whole mesh or a submesh alone.
    /// None is known of a mesh with bones or morph targets, nor of one whose vertices its material or the wind moves.
    auto get_lod_unseen_sizes() const -> const lod_unseen_sizes&;

    /**
     * @brief Gets the face count for a specific LOD level.
     * @param lod_index LOD index (0 = base, 1+ = simplified)
     * @return Face count, or 0 if LOD doesn't exist
     */
    auto get_lod_face_count(uint32_t lod_index) const -> uint32_t;

    /**
     * @brief Gets index buffer data for a specific LOD level (for serialization).
     * @param lod_index LOD index (0 = base, 1+ = simplified)
     * @param out_indices Output vector to store index data
     * @param out_error Output simplification error
     * @return true if LOD data was retrieved successfully
     */
    auto get_lod_index_data(uint32_t lod_index, std::vector<uint32_t>& out_indices, float& out_error) const -> bool;


    /**
     * @brief Gets the maximum number of LODs that can be used for this mesh including base LOD.
     * @return The maximum number of LODs that can be used.
     */
    static auto get_max_lod_count() -> uint32_t;
    /**
     * @brief Gets the maximum number of LODs that can be generated for a mesh.
     * @return The maximum number of LODs that can be generated.
     */
    static auto get_max_generated_lod_count() -> uint32_t;
    /**
     * @brief Generates default LOD configurations based on mesh triangle count.
     * @param data The load_data to generate LOD configs for
     * @param target_error Base target error for LOD generation (default: 0.01)
     * @return Vector of LOD configurations: {target_triangle_count, target_error}
     */
    static auto generate_default_lod_configs(const load_data& data, float target_error = 0.01f) -> std::vector<std::pair<size_t, float>>;

    /**
     * @brief Bakes the skin into load_data: a bone palette per submesh and each vertex's palette indices.
     *
     * A submesh whose faces reach more bones than one draw takes (gfx::get_max_blend_transforms) is split into
     * several submeshes, each with a palette that fits; the pieces follow it in the submesh list, share its
     * data group, flags and stable id, and the armature nodes that held it hold every piece. A vertex shared by
     * submeshes with different palettes is duplicated. Run it before LODs and fields are generated: a split
     * drops LODs built earlier, and arrays indexed by submesh get an empty entry for each new piece.
     *
     * @param data The load_data to apply skinning to (will be modified)
     * @return false when a face range or a corner points past the data; @p data is left unchanged then.
     */
    static auto apply_skin_to_load_data(load_data& data) -> bool;

    /**
     * @brief Generates LOD levels directly in load_data without creating GPU buffers.
     *
     * Each submesh collapses edges with its open edges kept where they are, so a piece that meets another mesh keeps
     * meeting it, and drops separate pieces smaller than the level's error unless that would empty most of the
     * submesh. A submesh split at nearly every vertex (a scan whose triangles carry UVs of their own) that stalls well
     * over its budget on the vertices its attribute seams lock is simplified again with collapses across the seams
     * allowed, which the error weighs by the attributes they change. A level that is not smaller than the one before
     * is left out, and the next, coarser one is tried.
     * With lod_options::preserve_area, the pieces a level keeps and grows are copies of their vertices appended to
     * the vertex data, which only that level's indices reach.
     *
     * @param data The load_data to generate LODs for (will be modified)
     * @param lod_configs Vector of LOD configurations: {target_triangle_count, target_error}
     * @param options How the levels are built.
     * @return true if LODs were generated successfully
     */
    static auto generate_lods_for_load_data(load_data& data,
                                            const std::vector<std::pair<size_t, float>>& lod_configs,
                                            const lod_options& options = {}) -> bool;

    /**
     * @brief For each submesh of @p data, whether it is made of many small separate pieces, as leaf cards and needles
     * are: the submeshes whose generated levels lod_options::preserve_area drops and grows pieces of. Read from the
     * full-detail triangles, so a compiled mesh answers as its source did.
     */
    static auto find_card_submeshes(const load_data& data) -> std::vector<bool>;

    /**
     * @brief Finds the canopy of @p data, the box its leaf cards fill in its root space (load_data::canopy_bbox), the
     * trunk and branches left out; a plant modelled without separate cards (a shrub or a fern as one mass) is canopy
     * whole. Bends the canopy's normals toward the canopy's shape by @p normals (0 to 1; load_data::canopy_normals
     * records it once a normal was bent): the normal of the canopy's ellipsoid where a vertex lies, projected on the
     * line of the vertex's normal (a two-sided leaf has no front), is mixed with the ellipsoid's normal, and the tangent
     * frame turns with it. A vertex the trunk or branches share keeps its own, as does one without a normal. The crown
     * then lights as one rounded mass instead of as flat cards. Made for two-sided leaves, whose back face mirrors the
     * normal. A mesh with bones or morph targets keeps its normals and gets no canopy.
     *
     * Run before the levels are generated, so they and the pieces Preserve Area grows carry the bent normals.
     *
     * @param data The mesh, its normals changed in place.
     * @param cards Its leaf card submeshes: find_card_submeshes(data); none make the whole mesh the canopy.
     * @param normals How far the normals bend, 0 to 1.
     */
    static void bake_canopy(load_data& data, const std::vector<bool>& cards, float normals);

    /// Whether bake_canopy finds a canopy in @p data: whole vertex and triangle data with positions, and no bones or morph
    /// targets.
    static auto can_bake_canopy(const load_data& data) -> bool;

    /**
     * @brief Restores LOD levels from load_data into the mesh.
     * @param data The load_data containing LOD information
     * @return true if LODs were restored successfully
     */
    auto restore_lods_from_load_data(const load_data& data) -> bool;

    struct preparation_data
    {
        enum flags
        {
            source_contains_normal = 0x1,
            source_contains_binormal = 0x2,
            source_contains_tangent = 0x4
        };

        ///< The source vertex data currently being used to prepare the mesh.
        uint8_t* vertex_source{nullptr};
        ///< Whether the source data is owned by this object.
        bool owns_source{false};
        ///< The format of the vertex data currently being used to prepare the mesh.
        bgfx::VertexLayout source_format;
        ///< Records the location in the vertex buffer that each vertex has been placed during data insertion.
        std::vector<uint32_t> vertex_records;
        ///< Final vertex buffer currently being prepared.
        byte_array_t vertex_data;
        ///< Additional descriptive information about the vertices.
        byte_array_t vertex_flags;
        ///< Stores the current face/triangle data.
        triangle_array_t triangle_data;
        ///< Total number of triangles currently stored.
        uint32_t triangle_count{0};
        ///< Total number of vertices currently stored.
        uint32_t vertex_count{0};
        ///< Prepared substs information
        std::vector<submesh> submeshes;
        ///< Whether to compute vertex normals.
        bool compute_normals{false};
        ///< Whether to compute vertex binormals.
        bool compute_binormals{false};
        ///< Whether to compute vertex tangents.
        bool compute_tangents{false};
        ///< Whether to compute vertex barycentric coordinates.
        bool compute_barycentric{false};

        bool check_for_degenerates{false};

        bool compute_per_triangle_material_data{false};
    };

protected:
    struct optimizer_vertex_info
    {
        ///< The position of the vertex in the pseudo-cache.
        int32_t cache_position{-1};
        ///< The score associated with this vertex.
        float vertex_score{0.0f};
        ///< Total number of triangles that reference this vertex that have not yet been added.
        uint32_t unused_triangle_references{0};
        ///< List of all triangles referencing this vertex.
        std::vector<uint32_t> triangle_references;
    };

    struct optimizer_triangle_info
    {
        ///< The sum of all three child vertex scores.
        float triangle_score{0.0f};
        ///< Whether the triangle has been added to the draw list.
        bool added{false};
    };

    struct adjacent_edge_key
    {
        ///< Pointer to the first vertex in the edge.
        const math::vec3* vertex1{nullptr};
        ///< Pointer to the second vertex in the edge.
        const math::vec3* vertex2{nullptr};
    };

    struct mesh_submesh_key
    {
        ///< The data group identifier for this submesh.
        uint32_t data_group_id{0};
    };

    using submesh_key_map_t = std::map<mesh_submesh_key, submesh*>;
    using submesh_key_array_t = std::vector<mesh_submesh_key>;

    struct weld_key
    {
        ///< Pointer to the vertex.
        uint8_t* vertex{nullptr};
        ///< Format of the vertex.
        bgfx::VertexLayout format;
        ///< Tolerance for welding vertices.
        float tolerance{};
    };

    struct face_influences
    {
        ///< List of unique bones that influence a given number of faces.
        bone_palette::bone_index_map_t bones;
    };

    struct bone_combination_key
    {
        ///< Pointer to the face influences.
        face_influences* influences{nullptr};
        ///< The data group identifier.
        uint32_t data_group_id{0};
    };

    using bone_combination_map_t = std::map<bone_combination_key, std::vector<uint32_t>*>;

    friend auto operator<(const adjacent_edge_key& key1, const adjacent_edge_key& key2) -> bool;
    friend auto operator<(const mesh_submesh_key& key1, const mesh_submesh_key& key2) -> bool;
    friend auto operator<(const weld_key& key1, const weld_key& key2) -> bool;
    friend auto operator<(const bone_combination_key& key1, const bone_combination_key& key2) -> bool;

    void check_for_degenerates();

    /**
     * @brief Generates any vertex components that may be missing, such as normals, tangents, or binormals.
     *
     * @param weld Whether to weld vertices.
     * @return true If the vertex components were successfully generated.
     * @return false If generating the vertex components failed.
     */
    auto generate_vertex_components(bool weld) -> bool;

    /**
     * @brief Generates vertex normals for the mesh.
     *
     * @param adjacency_ptr Pointer to the adjacency information.
     * @param remap_array_ptr Pointer to the vertex remap array.
     * @return true If the vertex normals were successfully generated.
     * @return false If generating the vertex normals failed.
     */
    auto generate_vertex_normals(uint32_t* adjacency_ptr, std::vector<uint32_t>* remap_array_ptr = nullptr) -> bool;

    /**
     * @brief Generates vertex barycentric coordinates for the mesh.
     *
     * @param adjacency Pointer to the adjacency information.
     * @return true If the vertex barycentric coordinates were successfully generated.
     * @return false If generating the vertex barycentric coordinates failed.
     */
    auto generate_vertex_barycentrics(uint32_t* adjacency) -> bool;

    /**
     * @brief Generates vertex tangents for the mesh.
     *
     * @return true If the vertex tangents were successfully generated.
     * @return false If generating the vertex tangents failed.
     */
    auto generate_vertex_tangents() -> bool;

    /**
     * @brief Welds the vertices together that can be combined.
     *
     * @param tolerance The tolerance for welding vertices.
     * @param vertexRemap Pointer to the vertex remap array.
     * @return true If the vertices were successfully welded.
     * @return false If welding the vertices failed.
     */
    auto weld_vertices(float tolerance = 0.000001f, std::vector<uint32_t>* vertex_remap_ptr = nullptr) -> bool;

    /**
     * @brief Sorts the data in the mesh into material and data group order.
     *
     * @return true If the mesh data was successfully sorted.
     * @return false If sorting the mesh data failed.
     */
    auto sort_mesh_data() -> bool;


protected:
    ///< Whether to force the generation of tangent space vectors.
    bool force_tangent_generation_ = false;
    ///< Whether to force the generation of vertex normals.
    bool force_normal_generation_ = false;
    ///< Whether to force the generation of vertex barycentric coordinates.
    bool force_barycentric_generation_ = false;
    ///< Whether to disable the automatic re-sort operation.
    bool disable_final_sort_ = false;

    ///< Owns system_vb_; the hardware vertex buffer shares it while bgfx uploads it (and for eviction restores),
    ///< so a mesh disposed before the upload frame does not free it under bgfx's render thread.
    gfx::eviction::backing_buffer system_vb_backing_;
    ///< The vertex data during data insertion and system memory copy.
    uint8_t* system_vb_ = nullptr;
    ///< The vertex format used for the mesh internal vertex data.
    bgfx::VertexLayout vertex_format_;
    ///< Owns system_ib_, shared with the hardware index buffer as system_vb_backing_ is.
    gfx::eviction::backing_buffer system_ib_backing_;
    ///< The final system memory copy of the index buffer (LOD 0 - base mesh).
    uint32_t* system_ib_ = nullptr;
    ///< Material and data group information for each triangle.
    submesh_key_array_t triangle_data_;
    ///< The actual hardware vertex buffer resource (shared by all LODs).
    std::shared_ptr<void> hardware_vb_;
    ///< The actual hardware index buffer resource (LOD 0 - base mesh).
    std::shared_ptr<void> hardware_ib_;

    ///< Additional LOD levels (LOD 1, 2, 3, ...) with simplified index buffers.
    std::vector<lod_level> lods_;
    /// The simplified level @p lod_index names; null for the base level. Every getter taking a LOD index reads through
    /// it, so an index past the last level reads the base level everywhere.
    auto find_lod_level(uint32_t lod_index) const -> const lod_level*;
    ///< Current LOD count (including base LOD 0).
    uint32_t lod_count_ = 1;
    /// See get_lod_unseen_sizes.
    lod_unseen_sizes lod_unseen_sizes_{};

    /// Compares the submeshes of the levels, whenever those are set: has_same_submeshes(), and submesh::dense_lods.
    void update_same_submeshes();
    /// See has_same_submeshes.
    bool has_same_submeshes_ = false;
    /// See load_data::min_cluster_triangles.
    uint32_t min_cluster_triangles_ = DEFAULT_MIN_CLUSTER_TRIANGLES;

    ///< The actual list of submeshes maintained by this mesh.
    submesh_array_t mesh_submeshes_;

    ///< Indices in the subset array which are skinned
    submesh_array_map_t skinned_submesh_indices_;
    size_t skinned_submesh_count_{};

    ///< Indices in the subset array which are not skinned
    submesh_array_map_t non_skinned_submesh_indices_;
    size_t non_skinned_submesh_count_{};

    ///< Lookup information mapping data groups to submeshes batched by material.
    data_group_submesh_map_t data_groups_;

    ///< Whether the mesh uses a hardware vertex/index buffer.
    bool hardware_mesh_ = true;
    ///< Whether the mesh was optimized when it was prepared.
    bool optimize_mesh_ = false;
    ///< Axis aligned bounding box describing object dimensions in object space.
    math::bbox bbox_;
    ///< The full-detail level's box when coarser levels grow past it (load_data::detail_bbox); empty when it is bbox_.
    math::bbox detail_bbox_;
    ///< The box the leaf cards fill (load_data::canopy_bbox); empty when the mesh has none.
    math::bbox canopy_bbox_;
    ///< How far the leaf cards' normals were bent toward the canopy's (load_data::canopy_normals).
    float canopy_normals_ = 0.0f;
    ///< The leaf cards' area at full detail (load_data::canopy_leaf_area).
    float canopy_leaf_area_ = 0.0f;
    ///< The plant's trunk (load_data::trunk_bbox).
    math::bbox trunk_bbox_{};
    ///< The points of the mesh's convex hull (load_data::hull_points).
    std::vector<math::vec3> hull_points_;
    ///< Signed distance field baked at asset compile time, in object space. Consumed by the
    ///< GI tracer; invalid when the asset has none.
    std::vector<mesh_sdf> submesh_sdfs_;
    ///< Coarser levels per submesh; see load_data::submesh_sdf_coarse_mips.
    std::vector<std::vector<mesh_sdf>> submesh_sdf_coarse_mips_;
    ///< Compiled card sets per submesh, shared with the card library; see load_data::submesh_cards.
    std::vector<std::shared_ptr<const gi_mesh_cards>> submesh_cards_;
    ///< See are_gi_cards_disabled.
    bool are_cards_disabled_ = false;
    ///< See get_gi_cards_lod.
    uint32_t cards_lod_index_ = 1;
    ///< See load_data::has_vertex_colors and load_data::uv_set_count.
    bool has_vertex_colors_ = false;
    uint32_t uv_set_count_ = 1;
    ///< See get_morph_targets; null when the mesh has none.
    std::shared_ptr<const morph_target_data> morph_targets_;
    ///< See get_morph_curve_targets.
    std::vector<morph_curve_target> morph_curve_targets_;
    ///< See get_gi_source_geometry.
    std::shared_ptr<const sdf_source_geometry> gi_source_geometry_;
    ///< Total number of faces in the prepared mesh.
    uint32_t face_count_ = 0;
    ///< Total number of vertices in the prepared mesh.
    uint32_t vertex_count_ = 0;

    ///< Preparation status of the mesh.
    mesh_status prepare_status_ = mesh_status::not_prepared;
    ///< Input data used for constructing the final mesh.
    preparation_data preparation_data_;

    ///< Data describing how the mesh should be bound as a skin with supplied bone matrices.
    skin_bind_data skin_bind_data_;
    ///< List of unique combinations of bones to use during rendering.
    bone_palette_array_t bone_palettes_;
    ///< List of armature nodes.
    std::unique_ptr<armature_node> root_ = nullptr;

    ///< UIDs of default materials generated during import, indexed by data_group_id.
    std::vector<hpp::uuid> default_material_uids_;

    std::vector<humanoid_bone_override> humanoid_overrides_;
};

} // namespace unravel
