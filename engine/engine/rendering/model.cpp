#include "model.h"
#include "gpu_program.h"
#include "graphics/graphics.h"
#include "graphics/index_buffer.h"
#include "graphics/vertex_buffer.h"
#include "lod_screen_sizes.h"
#include "material.h"
#include "material_graph/graph_material.h"
#include "mesh.h"
#include "model_draw_parts.h"
#include "camera.h"
#include "batch_collector.h"
#include "renderer.h"
#include "skinning_palette_buffer.h"

#include <engine/assets/asset_manager.h>
#include <engine/engine.h>
#include <engine/profiler/profiler.h>

#include <algorithm>
#include <cmath>
#include <utility>

namespace unravel
{
auto is_material_drawn_in(const material& mat, model_material_pass pass) -> bool
{
    if(pass == model_material_pass::all)
    {
        return true;
    }
    const auto* graph = mat.safe_cast<graph_material>();
    const bool is_forward = graph != nullptr && graph->is_forward();
    return is_forward == (pass == model_material_pass::forward);
}


namespace
{

/// lod_data::percent of a screen radius: a radius of half the view height is 100%.
constexpr float PERCENT_PER_SCREEN_RADIUS = 200.0f;
/// The radius (fraction of the view height) of one lod_data::percent.
constexpr float SCREEN_RADIUS_PER_PERCENT = 0.005f;
/// Below this, projection[2][3] is 0: clip w does not grow with distance, the projection is orthographic.
constexpr float MIN_PERSPECTIVE_W_SCALE = 0.000001f;
/// Keeps the division finite for bounds at the camera, (1cm)^2.
constexpr float MIN_VIEW_DISTANCE_SQUARED = 0.0001f;

auto get_skinning_palettes() -> skinning_palette_buffer&
{
    return engine::context().get_cached<renderer>().get_skinning_palettes();
}

/// The frame's palette rows of @p skinning_transforms, packed at once (skinning_palette_buffer::acquire_packed).
auto acquire_skinning_palettes(const std::vector<pose_mat4>& skinning_transforms, const model_submit_extras& extras)
    -> skinning_palette_buffer::model_rows
{
    return get_skinning_palettes().acquire_packed(extras.owner,
                                                  skinning_transforms,
                                                  extras.prev_skinning_transforms,
                                                  extras.skinning_pose_stamp,
                                                  extras.prev_skinning_pose_stamp,
                                                  extras.skinning_changes);
}

auto compute_bounds_screen_radius_squared(const math::vec3& origin, float radius, const camera& view) -> float
{
    return unravel::compute_bounds_screen_radius_squared(origin, radius, view.get_position(), view.get_projection().get_matrix());
}

/// The level @p bias levels past @p lod, kept among the @p lod_count there are.
auto apply_lod_bias(uint32_t lod, float bias, uint32_t lod_count) -> uint32_t
{
    return static_cast<uint32_t>(math::clamp(static_cast<float>(lod) + bias, 0.0f, static_cast<float>(lod_count - 1)));
}

/// The coarsest of @p lod_count levels whose screen size (get_lod_screen_size of @p own_sizes and @p unseen_sizes) still
/// contains @p screen_radius_squared. The level @p sticky_lod widens its size by @p hysteresis and every other level
/// narrows it, so a model near a size stays on the level it is on.
auto select_lod_by_screen_size(const std::vector<float>& own_sizes,
                               const lod_unseen_sizes& unseen_sizes,
                               uint32_t lod_count,
                               float screen_radius_squared,
                               uint32_t sticky_lod,
                               float hysteresis) -> uint32_t
{
    uint32_t selected = 0;
    float size = 0.0f;
    for(uint32_t level = 0; level < lod_count; ++level)
    {
        size = get_lod_screen_size(own_sizes, unseen_sizes, level, size);
        const float adjusted_size = size * (sticky_lod == level ? 1.0f + hysteresis : 1.0f - hysteresis);
        if(math::square(adjusted_size * 0.5f) >= screen_radius_squared)
        {
            selected = level;
        }
    }
    return selected;
}

/// Whether a model of @p screen_radius_squared may draw a level past the first, whatever level it is on and whatever
/// sizes its mesh gives the levels: a larger one draws level 0.
auto may_draw_coarser_lod(const std::vector<float>& own_sizes, float screen_radius_squared, float hysteresis) -> bool
{
    // The largest size a mesh can give level 1.
    constexpr lod_unseen_sizes largest_sizes{1.0f, 1.0f};
    const float size = get_lod_screen_size(own_sizes, largest_sizes, 1, get_lod_screen_size(own_sizes, largest_sizes, 0, 0.0f));
    return math::square(size * (1.0f + hysteresis) * 0.5f) >= screen_radius_squared;
}

/// The square a sphere of @p screen_radius (a share of the view's height) around @p world_center covers, in pixels of
/// @p cam's viewport, clamped to it.
auto compute_screen_rect_from_sphere(const camera& cam, const math::vec3& world_center, float screen_radius) -> irect32_t
{
    const auto& viewport_size = cam.get_viewport_size();
    const auto width = static_cast<std::int32_t>(viewport_size.width);
    const auto height = static_cast<std::int32_t>(viewport_size.height);
    if(viewport_size.width == 0 || viewport_size.height == 0)
    {
        return {};
    }
    const auto view_proj = cam.get_view_projection();
    math::vec4 clip = view_proj * math::vec4{world_center.x, world_center.y, world_center.z, 1.0f};
    const float clip_w = clip.w;
    if(std::abs(clip_w) < 0.000001f)
    {
        return {0, 0, width, height};
    }
    const float recip_w = 1.0f / clip_w;
    const float ndc_x = clip.x * recip_w;
    const float ndc_y = clip.y * recip_w;
    const float center_x = ((ndc_x * 0.5f) + 0.5f) * float(viewport_size.width);
    const float center_y = ((ndc_y * -0.5f) + 0.5f) * float(viewport_size.height);
    const float radius_px = screen_radius * float(viewport_size.height);
    const float left_f = center_x - radius_px;
    const float right_f = center_x + radius_px;
    const float top_f = center_y - radius_px;
    const float bottom_f = center_y + radius_px;
    const std::int32_t left = math::clamp(static_cast<std::int32_t>(std::floor(left_f)), 0, width);
    const std::int32_t right = math::clamp(static_cast<std::int32_t>(std::ceil(right_f)), 0, width);
    const std::int32_t top = math::clamp(static_cast<std::int32_t>(std::floor(top_f)), 0, height);
    const std::int32_t bottom = math::clamp(static_cast<std::int32_t>(std::ceil(bottom_f)), 0, height);
    return {left, top, right, bottom};
}
}

auto compute_bounds_screen_radius_squared(const math::vec3& origin,
                                          float radius,
                                          const math::vec3& view_origin,
                                          const math::mat4& projection) -> float
{
    const float screen_multiple = 0.5f * std::max(std::abs(projection[0][0]), std::abs(projection[1][1]));
    const float projection_w_scale = std::abs(projection[2][3]);
    if(projection_w_scale < MIN_PERSPECTIVE_W_SCALE)
    {
        return math::square(screen_multiple * radius);
    }
    const float distance_squared = glm::length2(origin - view_origin) * projection_w_scale;
    return math::square(screen_multiple * radius) / std::max(MIN_VIEW_DISTANCE_SQUARED, distance_squared);
}

auto compute_bounds_screen_radius_squared(const math::bbox& world_bounds, const camera& view) -> float
{
    const float radius = glm::length(world_bounds.get_extents());
    return compute_bounds_screen_radius_squared(world_bounds.get_center(), radius, view);
}

void lod_data::calculate_screen_rect(const camera& cam)
{
    float screen_radius = percent * SCREEN_RADIUS_PER_PERCENT;
    rect = compute_screen_rect_from_sphere(cam, center, screen_radius);
}


auto model::is_valid() const -> bool
{
    return !mesh_lods_.empty();
}

auto model::get_lod(uint32_t lod) const -> const asset_handle<mesh>&
{
    static const asset_handle<mesh> none{};
    if(mesh_lods_.empty())
    {
        return none;
    }

    lod = math::clamp<std::size_t>(lod, 0, mesh_lods_.size() - 1);

    for(int i = int(lod); i >= 0; --i)
    {
        const auto& lod_mesh = mesh_lods_[i];
        if(lod_mesh)
        {
            return lod_mesh;
        }
    }

    return none;
}

void model::set_lod(asset_handle<mesh> mesh, uint32_t lod)
{
    if(lod >= mesh_lods_.size())
    {
        mesh_lods_.resize(lod + 1);
    }
    mesh_lods_[lod] = mesh;
    resize_materials(mesh);
}

void model::set_shared_material(asset_handle<material> material, uint32_t index)
{
    if(index >= materials_.size())
    {
        materials_.resize(index + 1);
    }
    materials_[index] = std::move(material);
    sync_material_instances();
}

auto model::apply_default_materials(asset_manager& am, bool wait) -> bool
{
    const auto& lod = get_lod(0);
    if(!lod)
    {
        return false;
    }
    const auto mesh_ptr = wait ? lod.get() : lod.try_get();
    if(!mesh_ptr || asset_handle<mesh>::is_empty(mesh_ptr))
    {
        return false;
    }
    const auto& material_uids = mesh_ptr->get_default_material_uids();
    for(size_t i = 0; i < material_uids.size(); ++i)
    {
        const auto index = static_cast<uint32_t>(i);
        // set_lod fills every new slot with the default material, so that one counts as no choice.
        const auto current = get_shared_material(index);
        if(!current.uid().is_nil() && current != default_material())
        {
            continue;
        }
        // A material the mesh's import wrote is compiled by a job of its own, which may finish after the mesh loads:
        // its handle has no load until then. The handle goes in all the same, and the compile's reload fills it.
        auto mat_asset = am.get_asset<material>(material_uids[i]);
        if(!mat_asset.uid().is_nil())
        {
            set_shared_material(std::move(mat_asset), index);
        }
    }
    default_materials_pending_ = false;
    return true;
}

void model::set_default_materials_pending(bool pending)
{
    default_materials_pending_ = pending;
}

auto model::is_default_materials_pending() const -> bool
{
    return default_materials_pending_;
}


auto model::resolve_lod(uint32_t model_lod) const -> resolved_lod
{
    return {get_lod(model_lod), mesh_lods_.size() == 1 ? model_lod : 0u};
}

auto model::get_lods() const -> const std::vector<asset_handle<mesh>>&
{
    return mesh_lods_;
}

auto model::get_lods_count() const -> uint32_t
{
    return get_levels().count;
}

auto model::get_lod_unseen_sizes() const -> lod_unseen_sizes
{
    return get_levels().unseen_sizes;
}

auto model::has_vertex_offsets() const -> bool
{
    bool is_moved = false;
    if(graph_material::has_vertex_offsets())
    {
        for_each_loaded_render_material(
            [&is_moved](const material& mat)
            {
                const auto* graph = mat.safe_cast<graph_material>();
                is_moved = is_moved || (graph != nullptr && graph->uses_world_position_offset());
            });
    }
    return is_moved;
}

auto model::read_levels(const mesh* loaded) const -> model_levels
{
    if(loaded == nullptr)
    {
        return {};
    }
    return {loaded->get_lod_count(), has_vertex_offsets() ? lod_unseen_sizes{} : loaded->get_lod_unseen_sizes()};
}

auto model::get_levels() const -> model_levels
{
    if(mesh_lods_.empty())
    {
        return {};
    }
    // If there's only one mesh, it might have internal LODs (automatic generation)
    if(mesh_lods_.size() == 1)
    {
        const auto& mesh_asset = mesh_lods_[0];
        if(mesh_asset)
        {
            // Read in place (waited for while it loads, as get() does): this runs per model per
            // frame from every pool thread, and a get() counts a reference on the mesh every model
            // of it shares.
            const auto levels = mesh_asset.visit(
                [this](mesh* loaded)
                {
                    return read_levels(loaded);
                },
                true);
            if(levels.count != 0)
            {
                return levels;
            }
        }
    }
    // Otherwise, return the number of separate mesh LODs (manual LODs)
    return {static_cast<uint32_t>(mesh_lods_.size()), {}};
}

void model::set_lods(const std::vector<asset_handle<mesh>>& lods)
{
    // Waits for the first mesh: the material slots are read from it.
    APP_SCOPE_PERF("Model/Set Lods");
    mesh_lods_ = lods;

    if(!mesh_lods_.empty())
    {
        auto& mesh = mesh_lods_[0];
        resize_materials(mesh);
    }
}

auto model::get_shared_materials() const -> const std::vector<asset_handle<material>>&
{
    return materials_;
}

auto model::get_material_instances() const -> const std::vector<material_instance>&
{
    return material_instances_;
}

void model::set_shared_materials(const std::vector<asset_handle<material>>& materials)
{
    materials_ = materials;
    sync_material_instances();
}

void model::set_material_instances(const std::vector<material_instance>& instances)
{
    material_instances_ = instances;
    sync_material_instances();
}

auto model::get_shared_material(uint32_t index) const -> const asset_handle<material>&
{
    static const asset_handle<material> none{};
    if(materials_.size() <= index)
    {
        return none;
    }
    return materials_[index];
}

auto model::get_material_instance(uint32_t index) const -> const material_instance&
{
    static const material_instance none;
    return index < material_instances_.size() ? material_instances_[index] : none;
}

auto model::get_material_instance(uint32_t index) -> material_instance&
{
    if(index >= material_instances_.size())
    {
        material_instances_.resize(static_cast<size_t>(index) + 1);
    }
    return material_instances_[index];
}

auto model::get_render_material(uint32_t index) const -> material::sptr
{
    return resolve_render_material(index, true);
}

auto model::find_loaded_render_material(uint32_t index) const -> material::sptr
{
    return resolve_render_material(index, false);
}

auto model::resolve_render_material(uint32_t index, bool wait) const -> material::sptr
{
    if(find_own_material(index) != nullptr)
    {
        return material_instances_[index].get_resolved();
    }
    const auto& shared = get_shared_material(index);
    if(!shared.is_valid())
    {
        return nullptr;
    }
    return wait ? shared.get() : shared.try_get();
}

auto model::find_batch_materials(uint32_t index) const -> batch_materials
{
    const auto& handle = get_shared_material(index);
    const auto* shared = handle.look();
    const auto* own = find_own_material(index);
    if(shared == nullptr && handle.is_valid())
    {
        return {.is_loading = true};
    }
    if(own == nullptr || shared == nullptr)
    {
        const auto* only = own != nullptr ? own : shared;
        return {only, nullptr, only};
    }
    const auto& instance = material_instances_[index];
    const bool casts_as_shared = instance.get_resolved_shares_shadow() && !asset_handle<material>::is_empty(shared);
    const material* shadow = casts_as_shared ? shared : own;
    return instance.get_resolved_shares_draw() ? batch_materials{shared, own, shadow} : batch_materials{own, nullptr, shadow};
}

auto model::get_batch_reference(uint32_t index, const material* mat) const -> material::sptr
{
    if(mat != nullptr && mat == find_own_material(index))
    {
        return material_instances_[index].get_resolved();
    }
    const auto& shared = get_shared_material(index);
    return shared.is_valid() ? shared.get() : nullptr;
}

void model::update_material_instances()
{
    for(auto& instance : material_instances_)
    {
        instance.update_resolved();
    }
}

void model::adopt_resolved_materials(model& previous)
{
    const size_t slot_count = std::min(material_instances_.size(), previous.material_instances_.size());
    for(size_t slot = 0; slot < slot_count; ++slot)
    {
        material_instances_[slot].adopt_resolved(previous.material_instances_[slot]);
    }
}

void model::sync_material_instances()
{
    if(material_instances_.size() < materials_.size())
    {
        material_instances_.resize(materials_.size());
    }
    for(size_t i = 0; i < materials_.size(); ++i)
    {
        material_instances_[i].set_shared_material(materials_[i]);
    }
}


auto model::calculate_lod_data(lod_data& data,
                               const math::bbox& world_bounds,
                               const camera& cam,
                               float dt,
                               bool fades) const -> bool
{
    data.transition_time = get_lod_transition_time().count();
    // The first LOD's handle, checked in place: this runs once per model from every pool thread,
    // and a copy of the handle counts a reference on the link every model of that mesh shares.
    if(mesh_lods_.empty() || !mesh_lods_.front())
    {
        return false;
    }
    // The levels are resolved on demand, because for a single mesh with internal LODs they live
    // on the LOADED asset. A model too large on screen for level 1, without an override or a bias,
    // draws level 0 whatever they are.
    hpp::optional<model_levels> levels;
    const auto resolve_levels = [&]() -> const model_levels&
    {
        if(!levels)
        {
            levels = get_levels();
        }
        return *levels;
    };

    // The levels this view last drew may be gone: another model was set, or the mesh was reloaded with fewer levels.
    if(data.current_lod_index != 0 || data.target_lod_index != 0)
    {
        const uint32_t last_lod = resolve_levels().count - 1;
        data.current_lod_index = std::min(data.current_lod_index, last_lod);
        data.target_lod_index = std::min(data.target_lod_index, last_lod);
    }

    // Unpopulated bounds mean the mesh has not been loaded/measured yet - nothing to size.
    if(!world_bounds.is_populated())
    {
        return false;
    }

    const float screen_radius_squared = compute_bounds_screen_radius_squared(world_bounds, cam);

    const float screen_radius = std::sqrt(std::max(0.0f, screen_radius_squared));
    data.percent = math::clamp(screen_radius * PERCENT_PER_SCREEN_RADIUS, 0.0f, 100.0f);
    data.center = world_bounds.get_center();

    const bool is_visible = get_cull_radius_squared() <= screen_radius_squared;
    if(!is_visible)
    {
        return false;
    }

    std::size_t lod = 0;
    if(lod_override_enabled_)
    {
        lod = math::clamp<std::size_t>(lod_override_level_, 0, resolve_levels().count - 1);
    }
    else if(may_draw_coarser_lod(lod_screen_sizes_, screen_radius_squared, lod_hysteresis_))
    {
        // The current LOD (what is being displayed, accounting for transitions) holds on to its place.
        lod = select_lod_by_screen_size(lod_screen_sizes_,
                                        resolve_levels().unseen_sizes,
                                        resolve_levels().count,
                                        screen_radius_squared,
                                        data.current_lod_index,
                                        lod_hysteresis_);
    }

    // Every path above leaves lod below the count, so with no bias the clamp is an identity and
    // the count it would need stays unresolved.
    if(lod_selection_bias_ != 0.0f)
    {
        lod = apply_lod_bias(static_cast<uint32_t>(lod), lod_selection_bias_, resolve_levels().count);
    }

    if(!fades)
    {
        data.current_lod_index = static_cast<std::uint32_t>(lod);
        data.target_lod_index = data.current_lod_index;
        data.current_time = 0.0f;
        return true;
    }

    // Hysteresis determined new LOD - now handle transition timing
    // Only trigger a new transition if we're not currently transitioning
    if(data.target_lod_index != lod && data.target_lod_index == data.current_lod_index)
    {
        data.target_lod_index = static_cast<std::uint32_t>(lod);
        data.current_time = 0.0f;
    }

    // Update transition progress
    if(data.current_lod_index != data.target_lod_index)
    {
        data.current_time += dt;
    }

    // Complete transition when time elapsed
    if(data.current_time >= data.transition_time)
    {
        data.current_lod_index = data.target_lod_index;
        data.current_time = 0.0f;
    }

    return true;
}

auto model::compute_lod_index(const math::bbox& world_bounds, const camera& cam, float extra_bias) const
    -> uint32_t
{
    const auto levels = get_levels();
    const uint32_t lod_count = levels.count;
    if(lod_count <= 1)
    {
        return 0;
    }

    if(lod_override_enabled_)
    {
        return math::clamp<uint32_t>(lod_override_level_, 0, lod_count - 1);
    }

    if(!world_bounds.is_populated())
    {
        return 0;
    }

    const float screen_radius_squared = compute_bounds_screen_radius_squared(world_bounds, cam);
    const uint32_t lod =
        select_lod_by_screen_size(lod_screen_sizes_, levels.unseen_sizes, lod_count, screen_radius_squared, 0, 0.0f);

    return apply_lod_bias(lod, lod_selection_bias_ + extra_bias, lod_count);
}

auto model::get_lod_switches() const -> lod_switches
{
    lod_switches switches;
    if(lod_override_enabled_)
    {
        return switches;
    }
    // Every model asks each frame, after its bounds asked for the mesh: a loaded one is only looked at.
    const auto find_loaded_levels = [&]() -> model_levels
    {
        const asset_detail::epoch_domain::guard guard;
        return read_levels(mesh_lods_.size() == 1 ? mesh_lods_.front().look() : nullptr);
    };
    auto levels = find_loaded_levels();
    if(levels.count == 0)
    {
        levels = get_levels();
    }
    const uint32_t level_count = std::max(levels.count, 1u);
    if(level_count > lod_switches::MAX_LEVELS)
    {
        return switches;
    }
    switches.bias = lod_selection_bias_;
    switches.level_count = static_cast<uint8_t>(level_count);
    float size = get_lod_screen_size(lod_screen_sizes_, levels.unseen_sizes, 0, 0.0f);
    for(uint32_t level = 1; level < level_count; ++level)
    {
        size = get_lod_screen_size(lod_screen_sizes_, levels.unseen_sizes, level, size);
        switches.radii_squared[level - 1] = math::square(size * 0.5f);
    }
    return switches;
}

auto model::get_part_lod_switches(const mesh& shape) const -> lod_switches
{
    // No level_count for an override (get_lod_switches).
    return mesh_lods_.size() == 1 && shape.has_same_submeshes() ? get_lod_switches() : lod_switches{};
}

auto lod_switches::select(float screen_radius_squared) const -> uint32_t
{
    uint32_t lod = 0;
    for(uint32_t level = 1; level < level_count; ++level)
    {
        if(radii_squared[level - 1] >= screen_radius_squared)
        {
            lod = level;
        }
    }
    return lod;
}

auto lod_switches::pick(float screen_radius_squared, float extra_bias) const -> uint32_t
{
    return level_count > 1 ? apply_lod_bias(select(screen_radius_squared), bias + extra_bias, level_count) : 0;
}

auto model::get_lod_screen_sizes() const -> const std::vector<float>&
{
    return lod_screen_sizes_;
}

void model::set_lod_screen_sizes(const std::vector<float>& sizes)
{
    lod_screen_sizes_ = sizes;
}

auto model::get_lod_override_enabled() const -> bool
{
    return lod_override_enabled_;
}

void model::set_lod_override_enabled(bool enabled)
{
    lod_override_enabled_ = enabled;
}

auto model::get_lod_override_level() const -> uint32_t
{
    return lod_override_level_;
}

void model::set_lod_override_level(uint32_t level)
{
    lod_override_level_ = level;
}

auto model::get_lod_selection_bias() const -> float
{
    return lod_selection_bias_;
}

void model::set_lod_selection_bias(float bias)
{
    lod_selection_bias_ = bias;
}

auto model::get_cull_screen_size() const -> float
{
    return cull_screen_size_;
}

void model::set_cull_screen_size(float size)
{
    cull_screen_size_ = std::isfinite(size) ? math::clamp(size, 0.0f, 1.0f) : DEFAULT_CULL_SCREEN_SIZE;
}

auto model::get_cull_radius_squared() const -> float
{
    return math::square(cull_screen_size_ * 0.5f);
}

auto model::get_lod_transition_time() const -> seconds_t
{
    return lod_transition_time_;
}

void model::set_lod_transition_time(seconds_t time)
{
    lod_transition_time_ = time;
}


namespace
{
/// The parts of a model a pass draws one after another, the rigid ones first. Takes its lists from the thread's last one,
/// whose room it keeps.
class drawn_parts
{
public:
    /// Lists the parts of level @p mesh_lod of @p shape that the view and the pass of @p extras draw, with the materials of
    /// @p drawn.
    drawn_parts(const model& drawn,
                const mesh& shape,
                uint32_t mesh_lod,
                const model_draw_pose& posed,
                const math::frustum* frustum,
                const camera* cam,
                const model_submit_extras& extras)
        : view_(posed.proxies != nullptr ? frustum : nullptr, cam, drawn, shape, mesh_lod)
        , lists_(std::exchange(get_spare(), {}))
    {
        const auto group_count = uint32_t(shape.get_data_groups_count());
        for(uint32_t group = 0; group < group_count; ++group)
        {
            auto mat = drawn.get_render_material(group);
            const bool is_drawn = mat != nullptr && is_material_drawn_in(*mat, extras.material_pass);
            lists_.materials.push_back(is_drawn ? std::move(mat) : nullptr);
        }
        auto& parts = lists_.parts;
        collect_draw_parts(shape, mesh_lod, posed, parts);
        const auto is_left_out = [&](const model_draw_part& part)
        {
            return (extras.shadow_pass && !part.casts_shadow) || lists_.materials[part.data_group] == nullptr ||
                   !view_.sees(part.bounds);
        };
        parts.erase(std::remove_if(parts.begin(), parts.end(), is_left_out), parts.end());
    }
    ~drawn_parts()
    {
        lists_.parts.clear();
        lists_.materials.clear();
        get_spare() = std::move(lists_);
    }
    drawn_parts(const drawn_parts&) = delete;
    auto operator=(const drawn_parts&) -> drawn_parts& = delete;

    /// The level of the mesh @p part is drawn at.
    auto pick_lod(const model_draw_part& part) const -> uint32_t
    {
        return view_.pick_lod(part.bounds);
    }

    auto get_material(const model_draw_part& part) const -> const material&
    {
        return *lists_.materials[part.data_group];
    }

    /// The rigid parts, or the skinned ones.
    auto get(bool is_skinned) const -> hpp::span<const model_draw_part>
    {
        const auto& parts = lists_.parts;
        const auto first_skinned = std::find_if(parts.begin(),
                                                parts.end(),
                                                [](const model_draw_part& part)
                                                {
                                                    return part.is_skinned;
                                                });
        const auto rigid_count = size_t(first_skinned - parts.begin());
        return is_skinned ? hpp::span<const model_draw_part>(parts.data() + rigid_count, parts.size() - rigid_count)
                          : hpp::span<const model_draw_part>(parts.data(), rigid_count);
    }

private:
    struct lists
    {
        std::vector<model_draw_part> parts;
        /// The material of each data group; null where the pass draws nothing with it.
        std::vector<material::sptr> materials;
    };
    static auto get_spare() -> lists&
    {
        static thread_local lists spare;
        return spare;
    }

    model_part_view view_;
    lists lists_;
};

/// Calls @p submit_part with each of @p parts, all rigid or all skinned, between the callbacks that begin and end them.
/// @param submit_part Called with the part and its first palette row and that of the last frame.
template<typename Callbacks, typename SubmitPart>
void submit_parts(hpp::span<const model_draw_part> parts,
                  const model_draw_pose& posed,
                  const model_submit_extras& extras,
                  const Callbacks& callbacks,
                  typename Callbacks::params& params,
                  const SubmitPart& submit_part)
{
    if(parts.empty())
    {
        return;
    }
    params.skinned = parts.front().is_skinned;
    skinning_palette_buffer::model_rows palette_rows;
    if(params.skinned)
    {
        palette_rows = acquire_skinning_palettes(posed.skinning, extras);
    }
    if(callbacks.setup_begin)
    {
        callbacks.setup_begin(params);
    }
    if(callbacks.setup_params_per_instance)
    {
        callbacks.setup_params_per_instance(params);
    }
    for(size_t i = 0; i < parts.size(); ++i)
    {
        const auto& part = parts[i];
        // The next one binds the same material over it.
        params.preserve_state = i + 1 < parts.size() && parts[i + 1].data_group == part.data_group;
        params.mirrored = part.is_mirrored;
        if(part.is_skinned)
        {
            get_skinning_palettes().bind(palette_rows.get_current(part.submesh_index),
                                         palette_rows.get_previous(part.submesh_index));
        }
        else
        {
            gfx::set_world_transform(*part.world);
            if(part.prev_world != nullptr)
            {
                gfx::set_prev_world_transform(*part.prev_world);
            }
        }
        submit_part(part);
    }
    if(callbacks.setup_end)
    {
        callbacks.setup_end(params);
    }
}
} // namespace

void model::submit(const math::mat4& world_transform,
                   const submesh_pose_mat4& submesh_transforms,
                   const std::vector<pose_mat4>& skinning_transforms,
                   unsigned int model_lod,
                   const submit_callbacks& callbacks,
                   const math::frustum* frustum,
                   const camera* view,
                   const model_submit_extras& extras) const
{
    const resolved_lod resolved = resolve_lod(model_lod);
    if(!resolved.mesh_asset)
    {
        return;
    }
    const auto shape = resolved.mesh_asset.get();
    const model_draw_pose posed{world_transform,
                                extras.prev_world_transform,
                                submesh_transforms,
                                extras.prev_submesh_transforms,
                                skinning_transforms,
                                extras.proxies};
    const drawn_parts parts(*this, *shape, resolved.mesh_lod, posed, frustum, view, extras);

    submit_callbacks::params params;
    const auto submit_part = [&](const model_draw_part& part)
    {
        const uint32_t lod_index = parts.pick_lod(part);
        const auto* submesh = shape->get_submesh(part.submesh_index, lod_index);
        shape->bind_render_buffers_for_submesh(submesh, lod_index, extras.morph_deform, extras.morph_previous_positions);
        callbacks.setup_params_per_submesh(params, parts.get_material(part));
    };
    submit_parts(parts.get(false), posed, extras, callbacks, params, submit_part);
    submit_parts(parts.get(true), posed, extras, callbacks, params, submit_part);
}

void model::submit_for_vertex_pulling(const math::mat4& world_transform,
                                      const submesh_pose_mat4& submesh_transforms,
                                      const std::vector<pose_mat4>& skinning_transforms,
                                      unsigned int model_lod,
                                      const submit_vertex_pulling_callbacks& callbacks,
                                      const math::frustum* frustum,
                                      const camera* view,
                                      const model_submit_extras& extras) const
{
    const resolved_lod resolved = resolve_lod(model_lod);
    if(!resolved.mesh_asset)
    {
        return;
    }
    const auto shape = resolved.mesh_asset.get();
    const auto vb = shape->get_hardware_vb();
    if(!vb || !vb->is_valid())
    {
        return;
    }

    // Vertex/index buffers are exposed to shaders as raw buffers read in 32-bit words,
    // so all byte offsets are converted to float-sized elements. Layouts used by
    // this engine always keep attributes float-aligned, so integer division is safe.
    constexpr uint32_t float_size = static_cast<uint32_t>(sizeof(float));
    const auto& vertex_format = shape->get_vertex_format();
    // A skinned submesh is blended from the bone weights and indices of its vertices.
    const bool has_weights = vertex_format.has(bgfx::Attrib::Weight) && vertex_format.has(bgfx::Attrib::Indices);
    const auto& skinning = has_weights ? skinning_transforms : get_empty_skinning();
    // A morphed mesh gives its positions from the deform stream its pass wrote this frame; the rest of its attributes
    // (bone weights and indices) stay in its own buffer.
    const morph_deform_binding* morph = extras.morph_deform;
    const bool is_morphed = morph != nullptr && morph->deforms_readable(shape.get());

    submit_vertex_pulling_callbacks::params params;
    params.vertex_stride_floats = vertex_format.getStride() / float_size;
    params.position_stride_floats = is_morphed ? get_morph_deform_layout().getStride() / float_size : params.vertex_stride_floats;
    params.position_offset_floats =
        is_morphed ? morph->current.first_vertex * params.position_stride_floats : vertex_format.getOffset(bgfx::Attrib::Position) / float_size;

    const model_draw_pose posed{world_transform, nullptr, submesh_transforms, nullptr, skinning, extras.proxies};
    const drawn_parts parts(*this, *shape, resolved.mesh_lod, posed, frustum, view, extras);

    // Sets the raw buffers on stages 0 to 2 (u_world, or the bone palette, is set). Uniforms, state, the vertex count and
    // the submit itself are the callback's.
    const auto submit_part = [&](const model_draw_part& part)
    {
        const uint32_t lod_index = parts.pick_lod(part);
        const auto* submesh = shape->get_submesh(part.submesh_index, lod_index);
        const auto ib = shape->get_hardware_ib(lod_index);
        if(submesh == nullptr || submesh->face_count == 0 || !ib || !ib->is_valid())
        {
            return;
        }
        // A buffer paging took comes back on this read; one that could not come back has no handle to bind, and a
        // shader reading an unbound buffer is undefined on the GPU.
        const auto vb_handle = vb->native_handle();
        const auto ib_handle = ib->native_handle();
        if(!bgfx::isValid(vb_handle) || !bgfx::isValid(ib_handle))
        {
            return;
        }
        params.submesh_index = part.submesh_index;
        params.index_start = static_cast<uint32_t>(submesh->face_start) * 3u;
        params.index_count = submesh->face_count * 3u;

        bgfx::setBuffer(0, vb_handle, bgfx::Access::Read);
        bgfx::setBuffer(1, ib_handle, bgfx::Access::Read);
        if(is_morphed)
        {
            bgfx::setBuffer(2, morph->current.buffer, bgfx::Access::Read);
        }
        else
        {
            bgfx::setBuffer(2, vb_handle, bgfx::Access::Read);
        }
        if(callbacks.setup_params_per_submesh)
        {
            callbacks.setup_params_per_submesh(params);
        }
    };
    submit_parts(parts.get(false), posed, extras, callbacks, params, submit_part);
    params.weight_offset_floats = has_weights ? vertex_format.getOffset(bgfx::Attrib::Weight) / float_size : 0u;
    params.indices_offset_floats = has_weights ? vertex_format.getOffset(bgfx::Attrib::Indices) / float_size : 0u;
    submit_parts(parts.get(true), posed, extras, callbacks, params, submit_part);
}

void model::resize_materials(const asset_handle<mesh>& mesh)
{
    resize_material_slots(mesh.get()->get_data_groups_count());
}

void model::resize_material_slots(size_t slot_count)
{
    materials_.resize(slot_count, default_material());
    sync_material_instances();
}

void model::fit_materials_to_mesh()
{
    if(mesh_lods_.empty() || !mesh_lods_.front())
    {
        return;
    }
    const size_t slot_count = mesh_lods_.front().visit(
        [](mesh* loaded) -> size_t
        {
            return loaded != nullptr ? loaded->get_data_groups_count() : 0;
        });
    // Grows only: a mesh with fewer groups (still loading, failed, or mid-reimport) must not lose saved materials. Drawing
    // reads the slots by data group, so slots past the mesh's groups are kept and saved, and only wait for its groups.
    if(slot_count > materials_.size())
    {
        resize_material_slots(slot_count);
    }
}

auto model::default_material() -> asset_handle<material>&
{
    static asset_handle<material> asset;
    return asset;
}

auto model::fallback_material() -> asset_handle<material>&
{
    static asset_handle<material> asset;
    return asset;
}

auto shadow_reach::can_reach_view(const math::bbox& world_bounds) const -> bool
{
    if(view_frustum == nullptr)
    {
        return true;
    }
    // The sweep already covers the caster's extent; the radius is the margin the model-level
    // test has always carried, kept so a caster just outside the range still counts.
    const float sweep_distance = max_distance + math::length(world_bounds.get_extents());
    return view_frustum->test_swept_aabb(world_bounds, light_direction, sweep_distance);
}

auto shadow_reach::holds(const math::bbox& world_bounds) const -> bool
{
    return (light_bounds == nullptr || world_bounds.is_inside(*light_bounds)) &&
           (view_frustum == nullptr || view_frustum->classify_aabb(world_bounds) == math::volume_query::inside);
}

auto compute_shadow_view_mask(const math::frustum* frustums,
                              uint8_t view_count,
                              const math::bbox& world_bounds,
                              const math::frustum* nesting_frustums,
                              const shadow_reach& reach,
                              uint8_t candidate_mask) -> uint8_t
{
    const bool is_lit = reach.light_bounds == nullptr || world_bounds.intersect(*reach.light_bounds);
    if(!is_lit || !reach.can_reach_view(world_bounds))
    {
        return 0u;
    }

    uint8_t view_mask = 0u;
    for(uint8_t ii = 0; ii < view_count; ++ii)
    {
        const uint8_t view_bit = uint8_t(1u << ii);
        if((candidate_mask & view_bit) == 0u)
        {
            continue;
        }
        const auto query = frustums[ii].classify_aabb(world_bounds);
        if(query == math::volume_query::outside)
        {
            continue;
        }
        view_mask |= view_bit;
        // Fully inside this cascade's nesting part: the farther (larger) ones never sample this caster. A caster outside of it
        // may shadow receivers in the edge band, which read a farther cascade.
        if(nesting_frustums != nullptr && query == math::volume_query::inside &&
           nesting_frustums[ii].classify_aabb(world_bounds) == math::volume_query::inside)
        {
            break;
        }
    }
    return view_mask;
}

auto holds_shadow_view_mask(const math::frustum* frustums,
                            uint8_t view_mask,
                            const math::bbox& world_bounds,
                            const shadow_reach& reach) -> bool
{
    if(bx::countBits(uint32_t(view_mask)) != 1)
    {
        return false;
    }
    const auto& view = frustums[bx::countTrailingZeros(uint32_t(view_mask))];
    return view.classify_aabb(world_bounds) == math::volume_query::inside && reach.holds(world_bounds);
}

auto model::get_empty_skinning() -> const std::vector<pose_mat4>&
{
    static const std::vector<pose_mat4> empty;
    return empty;
}

auto model::get_changes_from(const model& previous) const -> render_change::mask
{
    render_change::mask changes = render_change::none;
    const bool is_same_geometry = mesh_lods_ == previous.mesh_lods_ &&
                                  lod_override_enabled_ == previous.lod_override_enabled_ &&
                                  lod_override_level_ == previous.lod_override_level_ &&
                                  lod_selection_bias_ == previous.lod_selection_bias_ &&
                                  lod_hysteresis_ == previous.lod_hysteresis_ &&
                                  lod_transition_time_ == previous.lod_transition_time_ &&
                                  cull_screen_size_ == previous.cull_screen_size_ &&
                                  lod_screen_sizes_ == previous.lod_screen_sizes_;
    if(!is_same_geometry)
    {
        changes |= render_change::geometry;
    }
    const size_t slot_count = std::max({materials_.size(),
                                        previous.materials_.size(),
                                        material_instances_.size(),
                                        previous.material_instances_.size()});
    for(uint32_t slot = 0; slot < slot_count; ++slot)
    {
        if(!(get_shared_material(slot) == previous.get_shared_material(slot)))
        {
            changes |= render_change::material_aspects;
            continue;
        }
        const bool has_instance = slot < material_instances_.size();
        const bool had_instance = slot < previous.material_instances_.size();
        if(has_instance && had_instance)
        {
            changes |= material_instances_[slot].get_changes_from(previous.material_instances_[slot]);
        }
        else if((has_instance && material_instances_[slot].has_overrides()) ||
                (had_instance && previous.material_instances_[slot].has_overrides()))
        {
            changes |= render_change::material_aspects;
        }
    }
    return changes;
}

auto model::get_materials_change_keys() const -> render_change_values
{
    render_change_values keys{};
    const size_t slot_count = std::max(get_shared_materials().size(), material_instances_.size());
    for(size_t slot = 0; slot < slot_count; ++slot)
    {
        // The slot's render material (get_render_material), without waiting for a load. Read in place: every model
        // asks each frame, from every pool thread, and a reference counted on a material that many models share would
        // make those threads wait for each other.
        get_shared_material(uint32_t(slot)).visit(
            [&](const material* shared)
            {
                if(shared != nullptr)
                {
                    // A reload is a new object whose loaded values counted no edits. Counted whichever material the
                    // slot draws, so a slot that starts or stops drawing its resolved instance keeps this part of the
                    // key.
                    add_identity_key(keys, render_change::material_aspects, reinterpret_cast<std::uintptr_t>(shared));
                }
                if(const auto* own = find_own_material(uint32_t(slot)))
                {
                    own->add_change_keys(keys);
                }
                else if(shared != nullptr)
                {
                    shared->add_change_keys(keys);
                }
            });
    }
    return keys;
}

auto is_palette_mirrored(hpp::span<const math::mat4> palette) -> bool
{
    for(const auto& bone : palette)
    {
        const float determinant = math::get_linear_determinant(bone);
        if(determinant != 0.0f)
        {
            return determinant < 0.0f;
        }
    }
    return false;
}

} // namespace unravel
