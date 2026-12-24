#include "volume_resolver.h"
#include <engine/ecs/components/transform_component.h>
#include <engine/rendering/ecs/components/assao_component.h>
#include <engine/rendering/ecs/components/auto_exposure_component.h>
#include <engine/rendering/ecs/components/bloom_component.h>
#include <engine/rendering/ecs/components/fog_component.h>
#include <engine/rendering/ecs/components/fxaa_component.h>
#include <engine/rendering/ecs/components/volume_component.h>
#include <engine/rendering/ecs/components/post_process_material_component.h>
#include <engine/rendering/ecs/components/ssr_component.h>
#include <engine/rendering/ecs/components/gi_component.h>
#include <engine/rendering/ecs/components/ssil_component.h>
#include <engine/rendering/ecs/components/gtao_component.h>
#include <engine/rendering/ecs/components/tonemapping_component.h>
#include <engine/rendering/ecs/components/taa_component.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <vector>

namespace unravel
{

namespace
{

struct volume_contribution
{
    entt::entity entity;
    float contribution;
    int priority;
    bool is_global;
    /// World-space volume of the box (product of its dimensions). Globals use the
    /// maximum value so a smaller, more specific local always wins a tie.
    float size;
};

/// Resolves the on/off state of an effect without an in-between (exposure, tone mapping, anti-aliasing) across
/// overlapping volumes using the same override model as the settings blend (see *_component::merge_into): the first
/// contributing volume seeds the state, and any later volume whose contribution
/// dominates (>= 0.5, e.g. the camera is inside a local volume) overrides it.
/// This lets a local volume turn an effect on even when a global volume that has
/// it disabled also contributes, which a contribution-weighted average could not.
struct enabled_resolver
{
    bool seen = false;
    bool enabled = false;

    void accumulate(bool component_enabled, float contribution)
    {
        if(!seen)
        {
            enabled = component_enabled;
            seen = true;
            return;
        }
        if(contribution >= 0.5f)
        {
            enabled = component_enabled;
        }
    }

    auto resolve() const -> bool
    {
        return seen && enabled;
    }
};

/// The share of an effect the volumes turn on, 0 to 1: each volume moves it toward on or off by its contribution, so
/// an effect that only some volumes have fades in and out with them.
struct effect_fade
{
    float weight = 0.0f;

    void accumulate(bool component_enabled, float contribution)
    {
        weight = std::lerp(weight, component_enabled ? 1.0f : 0.0f, std::clamp(contribution, 0.0f, 1.0f));
    }

    auto is_visible() const -> bool
    {
        constexpr float min_visible_weight = 0.001f;
        return weight >= min_visible_weight;
    }
};

void fade_bloom(bloom_pass::settings& bloom, float weight)
{
    bloom.intensity *= weight;
    bloom.dirt_intensity *= weight;
}

void fade_assao(assao_pass::settings& assao, float weight)
{
    assao.shadow_multiplier *= weight;
}

void fade_gtao(gtao_pass::settings& gtao, float weight)
{
    gtao.intensity *= weight;
    gtao.bent_normal_strength *= weight;
}

/// Thins the fog and caps what it hides, so thin and dense fog both lose their opacity in step with @p weight.
void fade_fog(fog_pass::settings& fog, float weight)
{
    fog.attenuation_distance /= weight;
    fog.max_opacity *= weight;
}

/// A local volume's box around its entity. Extents typed as negative state the same box.
auto get_volume_box(const volume_component& volume) -> math::bbox
{
    const math::vec3 half_dimensions = math::abs(volume.extents);
    return math::bbox(-half_dimensions, half_dimensions);
}

/// Distance from @p point to @p box, which turns and scales with @p world; 0 inside it.
auto compute_distance(const math::bbox& box, const math::transform& world, const math::vec3& point) -> float
{
    const math::vec3 local_point = world.inverse_transform_coord(point);
    if(box.contains_point(local_point))
    {
        return 0.0f;
    }
    return glm::distance(point, math::vec3(world.transform_coord(box.closest_point(local_point))));
}

/// 1 in the volume, falling to 0 at its blend distance from it.
auto compute_blend_factor(float distance, float blend_distance) -> float
{
    return distance < blend_distance ? 1.0f - distance / blend_distance : (distance <= 0.0f ? 1.0f : 0.0f);
}

/// The volumes the camera at @p camera_pos is in or near, with their contributions, ordered so the most
/// authoritative is last (resolve_post_process_volumes).
auto collect_volume_contributions(scene& scn, const math::vec3& camera_pos) -> std::vector<volume_contribution>;

/// Adds @p entry, at @p contribution, to @p draws: a new draw, or the draw of its material moved toward it.
void add_post_process_material_entry(std::vector<post_process_material_draw>& draws,
                                     post_process_material_entry& entry,
                                     float contribution)
{
    if(!entry.enabled || contribution <= 0.0f)
    {
        return;
    }
    const auto shared = entry.get_material().try_get();
    const auto* graph = shared ? shared->safe_cast<graph_material>() : nullptr;
    if(graph == nullptr || graph->get_domain() != material_domain::post_process || !graph->is_ready_to_draw())
    {
        return;
    }
    auto& instance = entry.get_material_instance();
    if(instance.has_overrides() && !instance.get_resolved())
    {
        instance.update_resolved();
    }
    const auto resolved_material = instance.get_resolved() ? instance.get_resolved() : shared;
    auto resolved = safe_pointer_cast<graph_material>(resolved_material);
    if(!resolved)
    {
        return;
    }
    const auto& registers = resolved->get_parameter_registers();
    const float weight = std::clamp(entry.weight, 0.0f, 1.0f);
    const auto existing = std::find_if(draws.begin(),
                                       draws.end(),
                                       [&](const post_process_material_draw& draw)
                                       {
                                           return draw.material_key == entry.get_material().id() && draw.registers.size() == registers.size();
                                       });
    if(existing == draws.end())
    {
        post_process_material_draw draw;
        draw.material_key = entry.get_material().id();
        draw.material = resolved;
        draw.registers = registers;
        draw.weight = weight * contribution;
        draw.location = graph->get_post_process_location();
        draw.priority = graph->get_post_process_priority();
        draw.order = uint32_t(draws.size());
        draws.push_back(std::move(draw));
        return;
    }
    blend_post_process_material_draw(*existing, resolved, registers, weight, contribution);
}

} // namespace

auto resolve_post_process_materials(scene& scn, const math::vec3& camera_pos, entt::handle camera_ent)
    -> std::vector<post_process_material_draw>
{
    std::vector<post_process_material_draw> draws;
    for(const auto& contribution : collect_volume_contributions(scn, camera_pos))
    {
        auto handle = scn.create_handle(contribution.entity);
        if(auto* materials = handle.try_get<post_process_material_component>())
        {
            for(auto& entry : materials->entries)
            {
                add_post_process_material_entry(draws, entry, contribution.contribution);
            }
        }
    }
    if(camera_ent)
    {
        if(auto* materials = camera_ent.try_get<post_process_material_component>())
        {
            for(auto& entry : materials->entries)
            {
                add_post_process_material_entry(draws, entry, 1.0f);
            }
        }
    }
    finish_post_process_material_draws(draws);
    return draws;
}

void blend_post_process_material_draw(post_process_material_draw& draw,
                                      const std::shared_ptr<graph_material>& material,
                                      const std::vector<math::vec4>& registers,
                                      float weight,
                                      float contribution)
{
    const float amount = std::clamp(contribution, 0.0f, 1.0f);
    const size_t count = std::min(draw.registers.size(), registers.size());
    for(size_t i = 0; i < count; ++i)
    {
        draw.registers[i] = math::mix(draw.registers[i], registers[i], amount);
    }
    draw.weight = draw.weight * (1.0f - amount) + std::clamp(weight, 0.0f, 1.0f) * amount;
    if(amount >= 0.5f && material)
    {
        draw.material = material;
    }
}

void finish_post_process_material_draws(std::vector<post_process_material_draw>& draws)
{
    std::erase_if(draws,
                  [](const post_process_material_draw& draw)
                  {
                      return draw.weight <= 0.0f;
                  });
    std::stable_sort(draws.begin(),
                     draws.end(),
                     [](const post_process_material_draw& a, const post_process_material_draw& b)
                     {
                         return std::tie(a.location, a.priority, a.order) < std::tie(b.location, b.priority, b.order);
                     });
}

namespace
{
auto collect_volume_contributions(scene& scn, const math::vec3& camera_pos) -> std::vector<volume_contribution>
{
    std::vector<volume_contribution> contributions;

    scn.registry->view<transform_component, volume_component, active_component>().each(
        [&](entt::entity e, const transform_component& transform_comp, const volume_component& volume_comp, const active_component& active_comp)
        {
            float contribution = 0.0f;
            float size = std::numeric_limits<float>::max();
            if(volume_comp.mode == volume_mode::global)
            {
                contribution = volume_comp.weight;
            }
            else
            {
                const math::bbox box = get_volume_box(volume_comp);
                const math::transform& world = transform_comp.get_transform_global();
                const float distance = compute_distance(box, world, camera_pos);
                contribution = volume_comp.weight * compute_blend_factor(distance, volume_comp.blend_distance);
                const math::vec3 dimensions = box.get_dimensions() * math::abs(world.get_scale());
                size = dimensions.x * dimensions.y * dimensions.z;
            }
            if(contribution > 0.0f)
            {
                contributions.push_back({e, contribution, volume_comp.priority, volume_comp.mode == volume_mode::global, size});
            }
        });

    // Order volumes so the most authoritative one is applied last: the merge
    // model seeds the result with the first volume and lets later volumes
    // override it (see *_component::merge_into and enabled_resolver). Sorting
    // ascending by priority makes a higher-priority volume win; the
    // global-before-local tiebreak lets a local volume override a global at
    // equal priority; for the same priority and type the larger contribution is
    // applied last; and when contributions tie (e.g. the camera is fully inside
    // two overlapping locals) the smaller, more specific volume is applied last
    // so it wins.
    std::sort(contributions.begin(),
              contributions.end(),
              [](const volume_contribution& a, const volume_contribution& b)
              {
                  if(a.priority != b.priority)
                  {
                      return a.priority < b.priority;
                  }
                  if(a.is_global != b.is_global)
                  {
                      return a.is_global && !b.is_global;
                  }
                  if(a.contribution != b.contribution)
                  {
                      return a.contribution < b.contribution;
                  }
                  return a.size > b.size;
              });
    return contributions;
}
} // namespace

auto resolve_post_process_volumes(scene& scn,
                                 const math::vec3& camera_pos,
                                 entt::handle camera_ent) -> resolved_post_process_settings
{
    resolved_post_process_settings result;
    const auto contributions = collect_volume_contributions(scn, camera_pos);

    bool first_auto_exposure = true;
    bool first_bloom = true;
    bool first_tonemapping = true;
    bool first_assao = true;
    bool first_ssr = true;
    bool first_ssil = true;
    bool first_gtao = true;
    bool first_gi = true;
    bool first_taa = true;
    bool first_fog = true;
    enabled_resolver auto_exposure_enabled;
    effect_fade bloom_fade;
    enabled_resolver tonemapping_enabled;
    enabled_resolver fxaa_enabled;
    effect_fade ssr_fade;
    effect_fade assao_fade;
    effect_fade ssil_fade;
    effect_fade gtao_fade;
    effect_fade gi_fade;
    enabled_resolver taa_enabled;
    effect_fade fog_fade;

    for(const auto& c : contributions)
    {
        auto handle = scn.create_handle(c.entity);
        const float contrib = c.contribution;

        if(auto* ae = handle.try_get<auto_exposure_component>(); ae && contrib > 0.0f)
        {
            auto_exposure_enabled.accumulate(ae->enabled, contrib);
            if(ae->enabled)
            {
                auto_exposure_component::merge_into(result.auto_exposure, ae->settings, contrib, first_auto_exposure);
                first_auto_exposure = false;
            }
        }

        if(auto* bloom = handle.try_get<bloom_component>(); bloom && contrib > 0.0f)
        {
            bloom_fade.accumulate(bloom->enabled, contrib);
            if(bloom->enabled)
            {
                bloom_component::merge_into(result.bloom, bloom->settings, contrib, first_bloom);
                first_bloom = false;
            }
        }

        if(auto* tonemapping = handle.try_get<tonemapping_component>(); tonemapping && contrib > 0.0f)
        {
            tonemapping_enabled.accumulate(tonemapping->enabled, contrib);
            if(tonemapping->enabled)
            {
                tonemapping_component::merge_into(result.tonemapping, tonemapping->settings, contrib, first_tonemapping);
                first_tonemapping = false;
            }
        }

        if(auto* fxaa = handle.try_get<fxaa_component>(); fxaa && contrib > 0.0f)
        {
            fxaa_enabled.accumulate(fxaa->enabled, contrib);
        }

        if(auto* taa = handle.try_get<taa_component>(); taa && contrib > 0.0f)
        {
            taa_enabled.accumulate(taa->enabled, contrib);
            if(taa->enabled)
            {
                taa_component::merge_into(result.taa, taa->settings, contrib, first_taa);
                first_taa = false;
            }
        }

        if(auto* ssr = handle.try_get<ssr_component>(); ssr && contrib > 0.0f)
        {
            ssr_fade.accumulate(ssr->enabled, contrib);
            if(ssr->enabled)
            {
                ssr_component::merge_into(result.ssr, ssr->settings, contrib, first_ssr);
                first_ssr = false;
            }
        }

        if(auto* assao = handle.try_get<assao_component>(); assao && contrib > 0.0f)
        {
            assao_fade.accumulate(assao->enabled, contrib);
            if(assao->enabled)
            {
                assao_component::merge_into(result.assao, assao->settings, contrib, first_assao);
                first_assao = false;
            }
        }

        if(auto* ssil = handle.try_get<ssil_component>(); ssil && contrib > 0.0f)
        {
            ssil_fade.accumulate(ssil->enabled, contrib);
            if(ssil->enabled)
            {
                ssil_component::merge_into(result.ssil, ssil->settings, contrib, first_ssil);
                first_ssil = false;
            }
        }

        if(auto* gtao = handle.try_get<gtao_component>(); gtao && contrib > 0.0f)
        {
            gtao_fade.accumulate(gtao->enabled, contrib);
            if(gtao->enabled)
            {
                gtao_component::merge_into(result.gtao, gtao->settings, contrib, first_gtao);
                first_gtao = false;
            }
        }

        if(auto* gi = handle.try_get<gi_component>(); gi && contrib > 0.0f)
        {
            gi_fade.accumulate(gi->enabled, contrib);
            if(gi->enabled)
            {
                gi_component::merge_into(result.gi, gi->settings, contrib, first_gi);
                first_gi = false;
            }
        }

        if(auto* fog = handle.try_get<fog_component>(); fog && contrib > 0.0f)
        {
            fog_fade.accumulate(fog->enabled, contrib);
            if(fog->enabled)
            {
                fog_component::merge_into(result.fog, fog->settings, contrib, first_fog);
                first_fog = false;
            }
        }
    }

    result.has_auto_exposure = auto_exposure_enabled.resolve();
    result.has_bloom = bloom_fade.is_visible();
    result.has_tonemapping = tonemapping_enabled.resolve();
    result.has_fxaa = fxaa_enabled.resolve();
    result.has_taa = taa_enabled.resolve();
    result.has_ssr = ssr_fade.is_visible();
    result.has_assao = assao_fade.is_visible();
    result.has_ssil = ssil_fade.is_visible();
    result.has_gtao = gtao_fade.is_visible();
    result.has_gi = gi_fade.is_visible();
    result.has_fog = fog_fade.is_visible();
    if(result.has_bloom)
    {
        fade_bloom(result.bloom, bloom_fade.weight);
    }
    if(result.has_assao)
    {
        fade_assao(result.assao, assao_fade.weight);
    }
    if(result.has_gtao)
    {
        fade_gtao(result.gtao, gtao_fade.weight);
    }
    if(result.has_fog)
    {
        fade_fog(result.fog, fog_fade.weight);
    }
    result.weights = {.ssr = ssr_fade.weight, .ssil = ssil_fade.weight, .gi = gi_fade.weight};

    return result;
}

} // namespace unravel
