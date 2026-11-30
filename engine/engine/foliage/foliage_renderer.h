#pragma once
#include <engine/engine_export.h>

#include <engine/foliage/ecs/systems/foliage_system.h>
#include <engine/foliage/foliage_culling.h>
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

/// One component's plants as one view draws them: its draw input and the selection made for the view.
struct foliage_view_draw
{
    math::mat4 world{1.0f};
    foliage_select_input input;
    std::vector<foliage_type_draw> types;
    foliage_gpu_store* gpu = nullptr;
    foliage_selection selection;
};

/**
 * @brief Calls @p draw(material, submesh, node matrix) for each submesh of level @p lod of @p type that has its
 * material loaded: the submeshes of each material slot, as a model draws them.
 */
ENGINE_EXPORT void for_each_foliage_submesh(const foliage_type_draw& type,
                                            uint32_t lod,
                                            const std::function<void(const material&, const void* submesh, uint32_t submesh_index, const math::mat4& node)>& draw);

/// How submit_foliage_buckets draws: a bucket's submeshes through @p submit(material), which begins the program, sets
/// its state and submits (false skips it), and an impostor bucket through @p submit_impostor(type) after @p impostor
/// binds it; without them impostor buckets are skipped.
struct foliage_bucket_submit
{
    std::function<bool(const material&)> submit;
    const foliage_impostor_resources* impostor = nullptr;
    std::function<bool(const foliage_type_draw&)> submit_impostor;
};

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
