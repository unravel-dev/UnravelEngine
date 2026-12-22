#include "path_tracer_materials.h"

#include <asset_compiler/asset_compiler.h>
#include <engine/assets/asset_manager.h>
#include <engine/assets/impl/asset_reader.h>
#include <engine/rendering/material_graph/graph_material.h>
#include <engine/rendering/material_graph/material_graph_compiler.h>
#include <engine/threading/threader.h>

#include <base/hash.hpp>
#include <graphics/graphics.h>
#include <logging/logging.h>

#include <algorithm>
#include <unordered_set>

namespace unravel
{
namespace
{

constexpr const char* pt_material_shader_key = "Path Tracer Material";
/// The corners a draw takes: three rectangles of two triangles (vs_pt_slot_rects.eshader).
constexpr uint32_t pt_slot_rect_vertices = 18;

/// Compiles the path hit shader of @p graph into @p output on the thread pool. The job holds copies alone: it may
/// outlive the tracer.
auto pt_schedule_compile(tpp::thread_pool& pool, material_graph graph, fs::path output)
    -> tpp::job_shared_future<std::shared_ptr<const std::vector<compiled_shader_variant>>>
{
    return pool
        .schedule(pt_material_shader_key,
                  [graph = std::move(graph), output = std::move(output)]() -> std::shared_ptr<const std::vector<compiled_shader_variant>>
                  {
                      auto variants = std::make_shared<std::vector<compiled_shader_variant>>();
                      if(!asset_compiler::compile_graph_material_path_hit_shader(graph, output, *variants))
                      {
                          return nullptr;
                      }
                      return variants;
                  })
        .share();
}

} // namespace

void path_tracer_materials::uniforms::cache_uniforms()
{
    cache_uniform(nullptr, u_mg_path_hit, material_graph_path_hit::uniform_name, bgfx::UniformType::Vec4);
}

path_tracer_materials::~path_tracer_materials()
{
    // A compile writes its own file and holds nothing of the tracer: one not started yet is dropped, one running
    // finishes on its own.
    for(auto& [code, entry] : codes_)
    {
        if(entry.job.valid())
        {
            entry.job.stop();
        }
    }
}

auto path_tracer_materials::init(rtti::context& ctx) -> bool
{
    auto& am = ctx.get_cached<asset_manager>();
    rects_shader_ = am.get_asset<gfx::shader>("editor:/data/shaders/path_tracer/vs_pt_slot_rects.eshader");
    // Every uniform the shaders read exists before the first of their programs is made (uniforms_cache).
    uniforms_.cache_uniforms();
    values_.init(rects_shader_);
    default_surface_ = std::make_unique<gpu_program>(rects_shader_,
                                                     gfx::shader::DEFAULT_VARIANT,
                                                     am.get_asset<gfx::shader>("editor:/data/shaders/path_tracer/fs_pt_default_surface.eshader"),
                                                     gfx::shader::DEFAULT_VARIANT);
    return default_surface_->is_valid();
}

auto path_tracer_materials::get_own_code_graph(const material& mat) -> const graph_material*
{
    // A terrain's layers and blend read a terrain the tracer does not bind, a decal or post-process graph draws no
    // surface, and a material compiled from no file has no place for its shader.
    const auto* graph = mat.safe_cast<graph_material>();
    const bool has_own_code = graph != nullptr && graph->get_domain() == material_domain::surface &&
                              !graph->uses_terrain_layers() && !graph->uses_terrain_blend() &&
                              !graph->get_shader_hash().empty() && !graph->get_shader().id().empty();
    return has_own_code ? graph : nullptr;
}

void path_tracer_materials::start_compile(rtti::context& ctx, const graph_material& mat)
{
    auto& entry = codes_[mat.get_shader_hash()];
    entry.name = mat.get_shader().id();
    const auto compiled = asset_reader::resolve_compiled_path(mat.get_shader().id()).string();
    const auto output =
        asset_compiler::get_graph_material_path_hit_shader_file(compiled, gfx::get_current_renderer_filename_extension());
    entry.job = pt_schedule_compile(*ctx.get_cached<threader>().pool, mat.get_graph(), output);
}

void path_tracer_materials::take_compiled(rtti::context& ctx, code_entry& entry)
{
    if(!entry.job.valid() || !entry.job.is_ready())
    {
        return;
    }
    const auto variants = entry.job.get();
    entry.job = {};
    auto shader = variants ? asset_reader::create_detached_shader(*ctx.get_cached<threader>().pool, *variants, pt_material_shader_key)
                           : asset_handle<gfx::shader>{};
    if(!shader)
    {
        APPLOG_WARNING("The path tracer shades {0} as the default surface: its shader did not compile.", entry.name);
        return;
    }
    entry.program = std::make_unique<gpu_program>(rects_shader_, gfx::shader::DEFAULT_VARIANT, shader, gfx::shader::DEFAULT_VARIANT);
}

auto path_tracer_materials::make_slot(const material::sptr& mat, const graph_material* graph) const -> slot
{
    slot result;
    result.mat = mat;
    result.program = default_surface_.get();
    if(graph != nullptr)
    {
        const auto found = codes_.find(graph->get_shader_hash());
        if(found != codes_.end() && found->second.program)
        {
            result.graph = graph;
            result.program = found->second.program.get();
        }
    }
    utils::hash_combine(result.key, mat.get());
    utils::hash_combine(result.key, result.program);
    utils::hash_combine(result.key, result.program->get_revision());
    if(mat)
    {
        utils::hash_combine(result.key, mat->get_revision());
        utils::hash_combine(result.key, mat->get_content_version());
    }
    return result;
}

void path_tracer_materials::update(rtti::context& ctx, const std::vector<material::sptr>& materials)
{
    const size_t slot_count = materials.size();
    std::vector<const graph_material*> graphs(slot_count, nullptr);
    std::unordered_set<std::string> used_codes;
    for(size_t index = 0; index < slot_count; ++index)
    {
        graphs[index] = materials[index] ? get_own_code_graph(*materials[index]) : nullptr;
        if(graphs[index] == nullptr)
        {
            continue;
        }
        used_codes.insert(graphs[index]->get_shader_hash());
        if(!codes_.contains(graphs[index]->get_shader_hash()))
        {
            start_compile(ctx, *graphs[index]);
        }
    }
    release_unused_codes(used_codes);
    for(auto& [code, entry] : codes_)
    {
        take_compiled(ctx, entry);
    }

    bool has_changed = slots_.size() != slot_count;
    slots_.resize(slot_count);
    shadow_slots_.clear();
    for(size_t index = 0; index < slot_count; ++index)
    {
        auto next = make_slot(materials[index], graphs[index]);
        has_changed = has_changed || next.key != slots_[index].key;
        slots_[index] = std::move(next);
        // Asked of the material itself, as its instances' records are: one without code of its own decides too.
        const auto* graph = materials[index] ? materials[index]->safe_cast<graph_material>() : nullptr;
        if(graph != nullptr && graph->has_partial_coverage())
        {
            shadow_slots_.push_back(uint32_t(index));
        }
    }
    if(has_changed)
    {
        ++revision_;
    }
}

/// Lets go of the compiled codes not in @p used_codes: one met again compiles again, from the file its first compile
/// wrote.
void path_tracer_materials::release_unused_codes(const std::unordered_set<std::string>& used_codes)
{
    std::erase_if(codes_,
                  [&](const auto& item)
                  {
                      // A compile still running is kept until it ends: a material met again meanwhile waits for it
                      // instead of compiling the same file a second time.
                      return !used_codes.contains(item.first) && !item.second.job.valid();
                  });
}

auto path_tracer_materials::get_revision() const -> uint64_t
{
    return revision_;
}

auto path_tracer_materials::begin() -> bool
{
    return default_surface_->begin();
}

auto path_tracer_materials::get_compiling_count() const -> uint32_t
{
    return uint32_t(std::count_if(codes_.begin(),
                                  codes_.end(),
                                  [](const auto& item)
                                  {
                                      return item.second.job.valid();
                                  }));
}

void path_tracer_materials::set_records_uniform(uint32_t records_stride) const
{
    const math::vec4 records(float(records_stride), 0.0f, 0.0f, 0.0f);
    gfx::set_uniform(uniforms_.u_mg_path_hit, records);
}

auto path_tracer_materials::get_draw_count(path_tracer_draw_set set) const -> uint32_t
{
    return uint32_t(set == path_tracer_draw_set::all ? slots_.size() : shadow_slots_.size());
}

void path_tracer_materials::submit(uint16_t view_id,
                                   bgfx::DynamicIndexBufferHandle records,
                                   uint32_t records_stride,
                                   const math::vec3& camera_position,
                                   path_tracer_draw_set set,
                                   uint32_t first,
                                   uint32_t count) const
{
    const uint32_t end = std::min(first + count, get_draw_count(set));
    for(uint32_t draw = first; draw < end; ++draw)
    {
        const uint32_t index = set == path_tracer_draw_set::all ? draw : shadow_slots_[draw];
        const auto& s = slots_[index];
        if(!s.program->begin())
        {
            continue;
        }
        if(s.graph != nullptr)
        {
            values_.submit_values(*s.graph);
        }
        else
        {
            values_.submit_values({}, {});
        }
        values_.submit_camera_position(camera_position);
        const math::vec4 hit(float(records_stride), float(index), 0.0f, 0.0f);
        gfx::set_uniform(uniforms_.u_mg_path_hit, hit);
        bgfx::setBuffer(material_graph_path_hit::records_stage, records, bgfx::Access::Read);
        bgfx::setVertexCount(pt_slot_rect_vertices);
        bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A);
        bgfx::submit(view_id, s.program->native_handle());
        s.program->end();
    }
}

} // namespace unravel
