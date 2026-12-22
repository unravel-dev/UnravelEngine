#pragma once

#include <engine/assets/asset_handle.h>
#include <engine/meta/rendering/shader_variants.hpp>
#include <engine/rendering/gpu_program.h>
#include <engine/rendering/material.h>
#include <engine/rendering/material_graph/graph_material_programs.h>
#include <math/math.h>

#include <bgfx/bgfx.h>
#include <context/context.hpp>
#include <threadpp/thread_pool.h>

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace unravel
{
class graph_material;

/// Which slots path_tracer_materials draws: every slot, for the paths' hits, or the slots whose materials decide
/// shadows, for the shadow rays waiting on them.
enum class path_tracer_draw_set : uint8_t
{
    all,
    shadow_deciding,
};

/**
 * @brief The surfaces of the path tracer's hits: each material's path hit shader (material_graph_compile_options::
 *        is_path_hit), and the draws that write every hit of a wave in the G-buffer's encoding with its material.
 *
 * A material's shader compiles on the thread pool the first time the tracer meets its code, into the file beside its
 * compiled material (asset_compiler::get_graph_material_path_hit_shader_file), which later sessions load. Materials of
 * the same code share it; while one compiles, the view keeps its lit image (path_tracer::is_preparing). A material that
 * is not a surface's, one reading a terrain, or one whose shader failed to compile (for as long as its code is in the
 * traced scene) shades as the default surface (path_tracer/fs_pt_default_surface.eshader), as the raster draws it.
 *
 * The hits are sorted by material slot (path_tracer/cs_pt_sort.eshader): each slot draws the rectangles of the hits'
 * target that hold its range of that order (path_tracer/vs_pt_slot_rects.eshader), so it shades its own hits alone.
 */
class path_tracer_materials
{
public:
    path_tracer_materials() = default;
    ~path_tracer_materials();
    path_tracer_materials(const path_tracer_materials&) = delete;
    auto operator=(const path_tracer_materials&) -> path_tracer_materials& = delete;

    /// Registers the uniforms the shaders read and loads the default surface's program; false when it failed to load.
    auto init(rtti::context& ctx) -> bool;

    /**
     * @brief Takes @p materials as the slots the next draws shade (in slot order): starts the compiles of their codes not
     *        met yet, takes the finished ones and lets go of the codes none of them has. Main thread.
     */
    void update(rtti::context& ctx, const std::vector<material::sptr>& materials);

    /// Counts the updates after which a slot shaded with another shader, values or textures: what the image shows
    /// changed.
    auto get_revision() const -> uint64_t;

    /// Whether the programs every draw needs can run this frame (gpu_program::begin).
    auto begin() -> bool;

    /// The codes whose shader is still compiling.
    auto get_compiling_count() const -> uint32_t;

    /// Sets the records' layout (material_graph_path_hit::uniform_name) for the next kernel that reads or writes them:
    /// their stride @p records_stride.
    void set_records_uniform(uint32_t records_stride) const;

    /// The draws submit makes of @p set: every slot, or the slots whose materials decide shadows
    /// (graph_material::has_partial_coverage), the only ones a shadow ray waits on.
    auto get_draw_count(path_tracer_draw_set set) const -> uint32_t;

    /**
     * @brief Draws the hits of draws [@p first, @p first + @p count) of @p set into view @p view_id, whose frame buffer
     *        is the hits' target: each draw shades its slot's range of the sorted hits.
     * @param records The hit records and the slots' ranges, bound at material_graph_path_hit::records_stage.
     * @param records_stride The places of the hits' target: the records' stride.
     * @param camera_position What the graphs read as the camera's position.
     */
    void submit(uint16_t view_id,
                bgfx::DynamicIndexBufferHandle records,
                uint32_t records_stride,
                const math::vec3& camera_position,
                path_tracer_draw_set set,
                uint32_t first,
                uint32_t count) const;

private:
    using variants_ptr = std::shared_ptr<const std::vector<compiled_shader_variant>>;

    /// One code's shader: compiling, or compiled into a program (none when the compile failed).
    struct code_entry
    {
        tpp::job_shared_future<variants_ptr> job;
        std::unique_ptr<gpu_program> program;
        /// The material it was compiled for, named in a failure.
        std::string name;
    };

    /// What a material slot shades with.
    struct slot
    {
        material::sptr mat;
        /// The graph whose values the program reads; null for the default surface.
        const graph_material* graph = nullptr;
        gpu_program* program = nullptr;
        /// What it shades with, hashed: the material, the program, the material's edits and its textures' content.
        std::size_t key = 0;
    };

    struct uniforms : uniforms_cache
    {
        void cache_uniforms();

        gfx::program::uniform_ptr u_mg_path_hit;
    };

    /// @p mat as the graph whose own code shades its hits; null for one shaded as the default surface.
    static auto get_own_code_graph(const material& mat) -> const graph_material*;
    void start_compile(rtti::context& ctx, const graph_material& mat);
    void take_compiled(rtti::context& ctx, code_entry& entry);
    void release_unused_codes(const std::unordered_set<std::string>& used_codes);
    /// The slot of @p mat, whose own code is @p graph's (get_own_code_graph).
    auto make_slot(const material::sptr& mat, const graph_material* graph) const -> slot;

    /// By the material's code (graph_material::get_shader_hash).
    std::unordered_map<std::string, code_entry> codes_;
    std::vector<slot> slots_;
    /// The slots whose materials decide shadows (path_tracer_draw_set::shadow_deciding).
    std::vector<uint32_t> shadow_slots_;
    uint64_t revision_ = 0;
    graph_material_programs values_;
    uniforms uniforms_;
    /// The vertex shader of every draw: the rectangles of its slot's range.
    asset_handle<gfx::shader> rects_shader_;
    std::unique_ptr<gpu_program> default_surface_;
};

} // namespace unravel
