#pragma once
#include <engine/engine_export.h>

#include <engine/foliage/ecs/systems/foliage_system.h>
#include <engine/foliage/foliage_culling.h>
#include <engine/foliage/foliage_gpu_cull.h>
#include <engine/rendering/gpu_program.h>

#include <graphics/index_buffer.h>
#include <graphics/vertex_buffer.h>

#include <bgfx/bgfx.h>
#include <math/math.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace unravel
{

class foliage_component;
class foliage_gpu_store;
class material;
class mesh;

/**
 * @brief The uniforms of the FOLIAGE variants (foliage/foliage_instance.sh). The GL renderer wires a program's uniforms
 * when it links it: create them before the programs that draw foliage.
 */
struct ENGINE_EXPORT foliage_draw_uniforms
{
    void create();
    /// Sets them for the next draw: the store's instance base, the component's world matrix and the submesh's node.
    void submit(uint32_t instance_base, const math::mat4& world, const math::mat4& node) const;

    gfx::program::uniform_ptr u_foliage_params;
    gfx::program::uniform_ptr u_foliage_world;
    gfx::program::uniform_ptr u_foliage_node;
    gfx::program::uniform_ptr s_foliage_instances;
};

/**
 * @brief What an impostor draw binds beside the plant (foliage/foliage_impostor.sh): the quad, the impostor's uniforms
 * and its atlases' samplers. Made with the other foliage uniforms, before the programs that draw impostors.
 */
struct ENGINE_EXPORT foliage_impostor_resources
{
    void create();
    /// Binds the quad, and @p type's atlases and uniforms, for the next draw.
    void bind(const foliage_type_draw& type) const;

    gfx::vertex_buffer::ptr quad_vertices;
    gfx::index_buffer::ptr quad_indices;
    gfx::program::uniform_ptr u_impostor_params;
    gfx::program::uniform_ptr u_impostor_center;
    gfx::program::uniform_ptr s_impostor_color;
    gfx::program::uniform_ptr s_impostor_normal;
    gfx::program::uniform_ptr s_impostor_subsurface;
};

/// One indirect draw of a GPU-culled view: a run of records drawn with one submesh of a type's level, or with the
/// type's impostor.
struct foliage_gpu_draw
{
    uint16_t type = 0;
    uint8_t lod = 0;
    uint8_t face = 0;
    /// The run it draws: the instance data it binds.
    foliage_cull_run run;
    /// The submesh (mesh::submesh) and its material and node; a null submesh draws the impostor.
    const void* submesh = nullptr;
    const material* mat = nullptr;
    math::mat4 node{1.0f};
};

/// A view's GPU cull (foliage_gpu_cull.h), when it runs there: its plan, its draws and the buffers dispatched for them.
struct foliage_gpu_cull_state
{
    /// Whether the view is culled on the GPU this frame.
    bool is_used = false;
    foliage_gpu_cull_plan plan;
    /// The draws, and what cs_foliage_draw_args.eshader reads of them, in the same order.
    std::vector<foliage_gpu_draw> draws;
    std::vector<foliage_cull_draw> table;
    /// Set by the dispatch; null until then, or when it dispatched nothing.
    const foliage_gpu_culler::buffers* buffers = nullptr;
};

/// The run a GPU-culled draw reads its instances from, and its draw argument, for the submit callbacks.
struct foliage_indirect_call
{
    bgfx::DynamicVertexBufferHandle records = BGFX_INVALID_HANDLE;
    bgfx::IndirectBufferHandle args = BGFX_INVALID_HANDLE;
    foliage_cull_run run;
    /// The draw's index among the view's arguments.
    uint32_t draw = 0;
};

/// One component's plants as one view draws them: its draw input, and the selection made for the view on the CPU or
/// the plan of its cull on the GPU.
struct foliage_view_draw
{
    math::mat4 world{1.0f};
    foliage_select_input input;
    std::vector<foliage_type_draw> types;
    foliage_gpu_store* gpu = nullptr;
    foliage_selection selection;
    foliage_gpu_cull_state gpu_cull;
};

/**
 * @brief Calls @p draw(material, submesh, node matrix) for each submesh of level @p lod of @p type that has its
 * material loaded: the submeshes of each material slot, as a model draws them.
 */
ENGINE_EXPORT void for_each_foliage_submesh(const foliage_type_draw& type,
                                            uint32_t lod,
                                            const std::function<void(const material&, const void* submesh, uint32_t submesh_index, const math::mat4& node)>& draw);

/// How submit_foliage_buckets and submit_foliage_gpu_draws draw: a submesh through @p submit(material, call), which
/// begins the program, sets its state and submits with submit_foliage_draw (false skips it), and an impostor through
/// @p submit_impostor(type, call) after @p impostor binds it; without them impostors are skipped. @p call is null for a
/// direct draw, else the indirect draw to submit.
struct foliage_bucket_submit
{
    std::function<bool(const material&, const foliage_indirect_call*)> submit;
    const foliage_impostor_resources* impostor = nullptr;
    std::function<bool(const foliage_type_draw&, const foliage_indirect_call*)> submit_impostor;
};

/**
 * @brief The draws of @p draw's GPU cull (draw.gpu_cull.plan) into draw.gpu_cull.draws and .table: for each run with
 * room, one a submesh of its type's level whose material the G-buffer draws (not one of the translucency pass), or one
 * for an impostor level.
 */
ENGINE_EXPORT void make_foliage_gpu_draws(foliage_view_draw& draw);

/// Submits the draw set up so far into view @p view with @p program: directly when @p call is null, else as @p call's
/// indirect draw.
ENGINE_EXPORT void submit_foliage_draw(bgfx::ViewId view, bgfx::ProgramHandle program, const foliage_indirect_call* call);

/**
 * @brief Draws a GPU-culled view (draw.gpu_cull, after its dispatch), @p face's draws alone when @p face is not
 * negative: for each draw, binds the mesh or the impostor quad, the store and the run's records as instance data, sets
 * the foliage uniforms and calls @p how's submit with the draw's indirect call.
 * @return How many draws it submitted.
 */
ENGINE_EXPORT auto submit_foliage_gpu_draws(const foliage_view_draw& draw,
                                            const foliage_draw_uniforms& uniforms,
                                            int face,
                                            const foliage_bucket_submit& how) -> uint32_t;

/**
 * @brief Draws the records of @p selection's buckets into @p view, @p face's alone when @p face is not negative: for
 * each bucket and submesh, binds the mesh, the store and the bucket's records out of @p instances, sets the foliage
 * uniforms and calls @p how.submit(material); a bucket of a type's impostor level binds the impostor quad and calls
 * @p how.submit_impostor(type). Buckets past the records @p instances holds (alloc_foliage_instances) are cut to them.
 * @return How many plants it drew, counted once per submesh drawn.
 */
ENGINE_EXPORT auto submit_foliage_buckets(const foliage_view_draw& draw,
                                          const foliage_draw_uniforms& uniforms,
                                          const bgfx::InstanceDataBuffer& instances,
                                          int face,
                                          const foliage_bucket_submit& how,
                                          uint32_t* draw_count = nullptr) -> uint32_t;

/**
 * @brief Copies @p selection's records into a transient instance buffer of the frame: all of them, or as many as the
 * frame still has room for (said once in the log), so a full frame draws part of the plants rather than none.
 * @return How many records it copied; 0 when there are none or the frame has no room left.
 */
ENGINE_EXPORT auto alloc_foliage_instances(const foliage_selection& selection, bgfx::InstanceDataBuffer& instances) -> uint32_t;

/// The world box of every plant of @p input, with their reach; an empty box for none.
ENGINE_EXPORT auto get_foliage_world_bounds(const foliage_select_input& input) -> math::bbox;

} // namespace unravel
