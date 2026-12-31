#pragma once

#include "terrain_data.h"
#include "terrain_layers.h"

#include <engine/rendering/gpu_program.h>
#include <engine/rendering/material_graph/graph_material_programs.h>

#include <graphics/index_buffer.h>
#include <graphics/texture.h>
#include <graphics/vertex_buffer.h>

#include <array>
#include <functional>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace unravel
{

class camera;
class graph_material;
class material;

/**
 * @brief The GPU copy of a terrain_data: its tiles' height atlases as layers of RG8 2D arrays (a 16-bit height in two
 * exact 8-bit channels, read with texelFetch on every backend), and the index lists of the patches that have holes.
 *
 * Made by terrain_renderer at the terrain's first draw and owned by the terrain_data, so it lives exactly as long.
 */
class terrain_gpu_data
{
public:
    /// The texture arrays of the tiles from first_tile on, a layer each: their heights and their control maps.
    struct page
    {
        gfx::texture::ptr heights;
        gfx::texture::ptr control;
        uint32_t first_tile = 0;
        uint32_t tile_count = 0;
    };

    std::vector<page> pages;
    /// Whether the pages have their control maps (terrain_renderer::make_control_pages), or could not get them.
    bool has_control = false;
    bool control_failed = false;
    /// Whether the heights could not get their pages: the terrain_data is then not drawn, and not tried again.
    bool heights_failed = false;
    /// Tiles per page.
    uint32_t tiles_per_page = 1;

    /// Per tile with holes, per block of MIN_PATCH_QUADS quads (row by row along z): whether the block has a hole.
    /// Empty for a tile without holes.
    std::vector<std::vector<uint8_t>> hole_blocks;

    /// The index lists of patches that have holes, made at their first draw: keyed by tile, level, first quad and
    /// grid size.
    std::unordered_map<uint64_t, std::shared_ptr<gfx::index_buffer>> hole_indices;
};

/// A reach no LOD distance gets to: a patch with it never morphs.
constexpr float TERRAIN_NEVER_MORPHS = 1.0e30f;
/// The share of a level's reach, from its far end, over which its vertices morph into the next coarser level
/// (terrain.sh's TERRAIN_MORPH_SHARE).
constexpr float TERRAIN_MORPH_SHARE = 0.25f;

/// The terrain settings that shape what a view draws, not what is baked.
struct terrain_draw_settings
{
    /// Quads along a patch's edge: 16, 32 or 64.
    uint32_t patch_quads = 32;
    /// How far from the camera the ground draws at full detail, in metres. Past it each patch draws at the coarsest
    /// level whose ground lies within the view's error allowance (terrain_renderer::select).
    float detail_distance = 64.0f;
};

/**
 * @brief One patch a view draws: a quadtree node of a tile, whole or a quarter of it.
 */
struct terrain_patch
{
    uint32_t tile = 0;
    /// The level: its vertices are 2^level samples apart.
    uint32_t level = 0;
    /// Its first quad in the tile, in level-0 quads.
    uint32_t first_x = 0;
    uint32_t first_z = 0;
    /// Quads along its edge at its level: the patch's quads, or half for a quarter.
    uint32_t grid_quads = 0;
    /// Whether any of its quads is a hole.
    bool has_holes = false;
    /// The reach of its level at its corners (first x and z, last x and first z, first x and last z, last x and z),
    /// between which it runs bilinearly: its vertices morph into the next coarser level as their LOD distance nears it
    /// (terrain_reach_fields). TERRAIN_NEVER_MORPHS for a patch that does not morph.
    math::vec4 reach{TERRAIN_NEVER_MORPHS};
};

/// How far a view lets the terrain it draws lie off its full-detail ground: per_distance metres a metre of LOD distance
/// (a perspective view's pixels through its field of view) plus constant metres (an orthographic view's pixels).
struct terrain_error_allowance
{
    float per_distance = 0.0f;
    float constant = 0.0f;
    /// For an orthographic view, the half diagonal of what it shows, in metres: the selection lets the allowance grow
    /// past the ground it shows (terrain_renderer::select), so ground beyond the view, which its shadows draw, coarsens.
    /// 0 for a perspective view.
    float view_extent = 0.0f;
    /// For an orthographic view, how far along it the ground lies a metre of the camera's height above it (one over
    /// the sine of its pitch down; 0 looking level or up), and its far clip, which bounds that.
    float view_depth_per_height = 0.0f;
    float view_far = 0.0f;

    friend auto operator==(const terrain_error_allowance& a, const terrain_error_allowance& b) -> bool = default;
};

/**
 * @brief How far each level of a view's selection reaches before the next coarser one takes over, in LOD distance
 * (terrain_renderer::get_lod_distance): per level L below the coarsest, its reach at the corners of the grid of
 * level-(L+1) nodes over the whole terrain, between which it runs bilinearly. A reach is at least what keeps the next
 * level's ground within the view's error allowance there, and grows level by level so that a patch meets neighbours at
 * most one level apart, the finer fully morphed into the coarser and the coarser not yet morphing.
 */
struct terrain_reach_fields
{
    /// Corners along x and z of each level's grid.
    std::vector<math::uvec2> corners;
    /// Each level's reaches at its corners, row by row along z.
    std::vector<std::vector<float>> reach;
};

/// A terrain as a view draws it.
struct terrain_draw
{
    std::shared_ptr<const terrain_data> data;
    /// The world position of the terrain's first sample at height 0.
    math::vec3 origin{0.0f};
    /// Where the view's LOD distances are measured from (terrain_renderer::select): the camera's x and z, and in y its
    /// height above the highest ground near it.
    math::vec3 lod_camera{0.0f};
    terrain_draw_settings settings;
    /// The terrain's surface material, held for the run.
    std::shared_ptr<material> surface;
    /// The arrays of the terrain's layers, which a material with Terrain Layers reads (terrain_renderer::get_layer_arrays).
    std::shared_ptr<terrain_layer_arrays> layers;
    /// The layers' table (make_terrain_layer_params, mg_terrain.sh's u_terrain_layer_params).
    terrain_layer_params layer_params{};
    /// The patches the view's selection chose.
    std::vector<terrain_patch> patches;
    /// The reaches the selection chose the patches by (terrain_renderer::select), shared by the views that allow the
    /// same error; null for a selection of one level.
    std::shared_ptr<const terrain_reach_fields> reach_fields;
    /// Whether the patches morph toward the next coarser level by their LOD distance (terrain_renderer::select); a
    /// selection of one level (terrain_renderer::select_level) draws each at its own.
    bool morphs = true;
};

/// How a shadow map stores depth: linear or not, as variance (VSM) or not.
struct terrain_shadow_pack
{
    bool linear = false;
    bool vsm = false;
};

/**
 * @class terrain_renderer
 * @brief Draws terrains: chooses each view's patches from the quadtree by distance to the camera (CDLOD), and draws
 * them as instances of one grid patch whose vertex shader reads the heights (terrain/vs_terrain.eshader).
 *
 * Its programs are made only while a scene has a terrain, so a project without one pays for none of them.
 */
class terrain_renderer
{
public:
    terrain_renderer();
    ~terrain_renderer();

    /// Builds the programs while terrains are drawn and releases them when none are: nothing loads until a terrain is
    /// drawn.
    void set_wanted(bool is_wanted);

    /// Creates the uniforms the terrain's shaders and the graphs reading a terrain read (mg_terrain.sh), once. OpenGL
    /// links a program to the uniforms there are when it is made, so the pipeline creates them before any graph
    /// program; set_wanted creates them for a renderer that draws terrains alone.
    void create_uniforms();

    /**
     * @brief Chooses the patches of @p draw for a view whose LOD distances are measured from @p camera_position, culled
     * by @p frustum (none for shadow maps, which take what the camera sees from wherever the light is): each patch at the
     * coarsest level whose ground lies off the full-detail ground within @p allowance at its LOD distance
     * (get_view_error_allowance), past the draw's Detail Distance, morphing into the next level before that one takes
     * over (terrain_reach_fields). While a patch morphs its ground may lie up to 1 / (1 - TERRAIN_MORPH_SHARE) of the
     * allowance off.
     *
     * A LOD distance runs across the ground from the camera and up the camera's height above the highest ground near
     * it, the same for every point at one place whatever its own height (get_lod_distance): neighbouring patches then
     * agree on the vertices they share however tall the ground between them, where distances to the points themselves
     * would let a cliff's top and foot morph apart and open cracks down its face. Measuring above the highest ground
     * near the camera, not the ground under it, keeps a slope that rises to a high camera at the detail its distance
     * asks for.
     */
    void select(terrain_draw& draw,
                const math::vec3& camera_position,
                const math::frustum* frustum,
                const terrain_error_allowance& allowance) const;
    /// The height error that lies within @p pixel_error pixels of @p view's image, along its height: through its field of
    /// view a metre of distance for a perspective view; through its height in metres for an orthographic one, with the
    /// half diagonal of what it shows.
    static auto get_view_error_allowance(const camera& view, float pixel_error) -> terrain_error_allowance;
    /// get_view_error_allowance with the project's Pixel Error (settings::graphics_settings::terrain_settings).
    static auto get_project_error_allowance(const camera& view) -> terrain_error_allowance;

    /**
     * @brief Chooses every patch of @p draw at level @p level (or its coarsest, when it has fewer), none culled and none
     * morphing: the whole terrain at one spacing, as the terrain sun shadow's height grid draws it.
     */
    void select_level(terrain_draw& draw, uint32_t level) const;

    /// The LOD distance of terrain point @p world_xz (world x and z) for @p draw's view: what its vertices morph by.
    static auto get_lod_distance(const terrain_draw& draw, const math::vec2& world_xz) -> float;

    /// The reach of level @p level at terrain point @p world_xz (world x and z) for @p draw's view: the LOD distance at
    /// which its vertices there are the next coarser level's, having morphed over the last TERRAIN_MORPH_SHARE of it.
    /// TERRAIN_NEVER_MORPHS for the coarsest level and a selection of one level.
    static auto get_morph_reach(const terrain_draw& draw, uint32_t level, const math::vec2& world_xz) -> float;

    /// The patches' world box.
    static auto get_patch_bounds(const terrain_draw& draw, const terrain_patch& patch) -> math::bbox;

    /// Whether the frame's instance buffers have room for @p patches patches, so drawing them all leaves none out.
    static auto has_instance_room(uint32_t patches) -> bool;

    /// Gives @p draw the arrays and table of @p layers: the arrays made from them once their textures are read
    /// (terrain_system::get_layer_arrays), a flat stand-in until then.
    void set_layers(terrain_draw& draw, const std::vector<terrain_layer>& layers);

    /**
     * @brief Binds what a material with Terrain Layers reads to draw tile @p tile of @p draw with other geometry than
     * the terrain's patches (the GI card capture of the tile's proxy): the control map of the tile's page and @p draw's
     * layer arrays and table.
     * @return False when they could not be bound: the renderer is not wanted, @p draw has no layers or the control maps
     *         did not fit.
     */
    auto bind_tile_layers(const terrain_draw& draw, uint32_t tile) -> bool;

    /**
     * @brief Binds what a mesh material with Terrain Surface or Height Above Terrain reads (MATERIAL_TERRAIN_BLEND):
     * @p draw's heights, control maps, layer arrays and table, of the page that holds the tile under world point @p at
     * (or the nearest tile). With no @p draw, or one whose data cannot be bound, it binds flat stand-ins that say no
     * terrain is there: the shader reads every texture it declares.
     */
    void bind_blend(const terrain_draw* draw, const math::vec3& at);

    /**
     * @brief Draws @p draw's patches into the G-buffer view @p view with @p mat (the default surface while its shader
     * is not compiled, or when it reads what only its own vertex shader writes) and @p stencil.
     * @param set_values Binds the geometry pass's uniforms, and the graph's values and render states when it is given
     *        one (null for the default surface), before each draw: a submit discards them.
     * @return The draws made.
     */
    auto submit_g_buffer(bgfx::ViewId view,
                         const terrain_draw& draw,
                         const graph_material* mat,
                         uint32_t stencil,
                         const std::function<void(const graph_material*)>& set_values) -> uint32_t;

    /// Draws @p draw's patches of @p tile into the shadow view @p view, with the render state and stencil the
    /// shadow map's caller set. The draws made.
    auto submit_shadow(bgfx::ViewId view,
                       const terrain_draw& draw,
                       uint32_t tile,
                       const terrain_shadow_pack& pack,
                       uint64_t state,
                       uint32_t stencil) -> uint32_t;

    /// Draws @p draw's patches with the vertex shader's position-only variant and @p fragment's program, for fragment
    /// shaders that read nothing (picking, the terrain sun shadow's height grid). @p set_values binds the
    /// fragment shader's uniforms before each draw. @p is_complete, when given, is set to whether every patch was
    /// drawn: not while the program builds, nor when the frame's instance buffers had no room for some.
    auto submit_position_only(bgfx::ViewId view,
                              const terrain_draw& draw,
                              const asset_handle<gfx::shader>& fragment,
                              const std::string& fragment_variant,
                              uint64_t state,
                              const std::function<void()>& set_values,
                              bool* is_complete = nullptr) -> uint32_t;

    /**
     * @brief Draws the patches of @p draw that @p include accepts as the far canopy's shell (foliage_far_canopy.h): the
     * vertex shader's far_canopy variant, which lifts them by the crowns, with @p fragment (a program made once for each
     * fragment shader), render @p state and @p stencil. @p set_values binds the far canopy's map and uniforms before each
     * draw. The draws made; @p is_complete, when given, says whether the frame's instance buffers held every patch.
     */
    auto submit_far_canopy(bgfx::ViewId view,
                           const terrain_draw& draw,
                           const asset_handle<gfx::shader>& fragment,
                           uint64_t state,
                           uint32_t stencil,
                           const std::function<void()>& set_values,
                           const std::function<bool(const terrain_patch&)>& include,
                           bool* is_complete = nullptr) -> uint32_t;

    /// Whether the program of the shell's position alone with @p fragment (submit_far_canopy_position) can draw: made
    /// at the first ask, false while its shaders load or when they do not make a program.
    auto prepare_far_canopy_position(const asset_handle<gfx::shader>& fragment) -> bool;

    /// As submit_far_canopy, with the shell's position alone (the far_canopy_position variant), for a @p fragment that
    /// reads nothing: the terrains' sun shadow grid. Its crowns lift it without the shell's least rise.
    auto submit_far_canopy_position(bgfx::ViewId view,
                                    const terrain_draw& draw,
                                    const asset_handle<gfx::shader>& fragment,
                                    uint64_t state,
                                    const std::function<void()>& set_values,
                                    const std::function<bool(const terrain_patch&)>& include,
                                    bool* is_complete = nullptr) -> uint32_t;

private:
    /// The reach fields of one terrain's data for one way of drawing it (its patch quads and Detail Distance) under one
    /// allowance, kept while views use them.
    struct reach_entry
    {
        std::weak_ptr<const terrain_data> data;
        uint32_t patch_quads = 0;
        float detail_distance = 0.0f;
        terrain_error_allowance allowance;
        std::shared_ptr<const terrain_reach_fields> fields;
        /// The render frame a selection last took them in.
        uint32_t used_frame = 0;
    };

    /// @p draw's reach fields under @p allowance taken in steps (a zooming view makes new ones each step, not each
    /// frame): the kept ones when they match, made now when none do.
    auto get_reach_fields(const terrain_draw& draw, const terrain_error_allowance& allowance) const
        -> std::shared_ptr<const terrain_reach_fields>;

    struct patch_mesh
    {
        gfx::vertex_buffer::ptr vertices;
        gfx::index_buffer::ptr indices;
        uint32_t index_count = 0;
    };

    /// The GPU copy of @p data, made now when it has none.
    auto get_gpu_data(const terrain_data& data) -> terrain_gpu_data*;
    /// Gives @p gpu's pages their control maps from @p data, once; false when they did not fit.
    auto make_control_pages(const terrain_data& data, terrain_gpu_data& gpu) -> bool;
    /// The grid patch of @p grid_quads quads along its edge.
    auto get_patch_mesh(uint32_t grid_quads) -> const patch_mesh&;
    /// The index list of @p patch without its holes; null when every quad of it is a hole.
    auto get_hole_indices(const terrain_draw& draw, terrain_gpu_data& gpu, const terrain_patch& patch) -> std::shared_ptr<gfx::index_buffer>;

    /// Binds the per-draw uniforms and the height page of @p page, and with @p with_layers the control page and layer
    /// arrays a Terrain Layers material reads.
    void bind_terrain(const terrain_draw& draw, const terrain_gpu_data& gpu, uint32_t page, uint32_t grid_quads, bool with_layers);
    /// Binds the control page of @p page and @p draw's layer arrays and table, which a Terrain Layers material reads.
    void bind_layers(const terrain_draw& draw, const terrain_gpu_data& gpu, uint32_t page);

    /// The far canopy's shell program with @p fragment, its position alone when @p is_position: made at the first ask.
    auto get_far_canopy_program(const asset_handle<gfx::shader>& fragment, bool is_position) -> gpu_program&;
    /// The far canopy's shell drawn with @p program (submit_far_canopy).
    auto submit_far_canopy_program(bgfx::ViewId view,
                                   const terrain_draw& draw,
                                   gpu_program& program,
                                   uint64_t state,
                                   uint32_t stencil,
                                   const std::function<void()>& set_values,
                                   const std::function<bool(const terrain_patch&)>& include,
                                   bool* is_complete) -> uint32_t;

    /**
     * @brief Submits the patches of @p draw that @p include accepts with @p program: one instanced draw per page and
     * grid size, one draw per patch with holes. @p is_complete, when given, is set to false when the frame's instance
     * buffers had no room for some.
     */
    template<typename Include>
    auto submit_patches(bgfx::ViewId view,
                        const terrain_draw& draw,
                        gfx::program::handle_type_t program,
                        uint64_t state,
                        uint32_t stencil,
                        const std::function<void()>& set_values,
                        bool with_layers,
                        Include include,
                        bool* is_complete = nullptr) -> uint32_t;

    asset_handle<gfx::shader> vertex_shader_;
    asset_handle<gfx::shader> fallback_fragment_;
    asset_handle<gfx::shader> shadow_fragment_;
    gfx::program::uniform_ptr u_terrain_params_;
    gfx::program::uniform_ptr u_terrain_camera_;
    gfx::program::uniform_ptr s_terrain_heights_;
    gfx::program::uniform_ptr u_terrain_layout_;
    gfx::program::uniform_ptr u_terrain_tiles_;
    gfx::program::uniform_ptr u_terrain_layer_params_;
    gfx::program::uniform_ptr s_terrain_control_;
    gfx::program::uniform_ptr s_terrain_albedo_;
    gfx::program::uniform_ptr s_terrain_normal_;
    gfx::program::uniform_ptr u_terrain_blend_;
    gfx::program::uniform_ptr u_terrain_blend_tiles_;
    gfx::program::uniform_ptr s_terrain_blend_heights_;
    /// Graph materials with the terrain's vertex shader.
    graph_material_programs graph_programs_;
    /// The default surface.
    std::unique_ptr<gpu_program> fallback_program_;
    /// Shadow programs: [linear][vsm].
    std::array<std::array<std::unique_ptr<gpu_program>, 2>, 2> shadow_programs_;
    /// Position-only programs, by fragment shader and variant.
    std::unordered_map<std::string, std::unique_ptr<gpu_program>> position_programs_;
    /// The far canopy's shell programs by fragment shader: its far_canopy variant, and far_canopy_position.
    std::unordered_map<std::string, std::unique_ptr<gpu_program>> far_canopy_programs_;
    std::unordered_map<std::string, std::unique_ptr<gpu_program>> far_canopy_position_programs_;
    std::unordered_map<uint32_t, patch_mesh> patch_meshes_;
    /// The reach fields the selections made, shared by the views and draws that allow the same error, until no
    /// selection takes them for a while (get_reach_fields).
    mutable std::vector<reach_entry> reach_entries_;
    /// What a terrain whose layer arrays are not made yet draws: one flat layer.
    std::shared_ptr<terrain_layer_arrays> stand_in_layers_;
    /// What bind_blend binds without a terrain: one height of 0 and one control texel of the first layer.
    gfx::texture::ptr stand_in_heights_;
    gfx::texture::ptr stand_in_control_;
    bool is_wanted_ = false;
};

} // namespace unravel
