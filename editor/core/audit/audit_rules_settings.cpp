#include "audit_catalog.h"
#include "audit_rules.h"
#include "audit_settings_table.h"

#include <asset_compiler/mesh_defaults.h>
#include <engine/rendering/mesh.h>
#include <logging/logging.h>

#include <cmath>

namespace unravel::audit::detail
{
namespace
{

auto make_setting_subject(const char* path) -> subject
{
    return {subject_kind::setting, path, {}, {}, 0};
}

void check_costlier_than_start(rule_context& context, const profile_record& profile)
{
    if(profile.platform == target_platform::desktop)
    {
        // A desktop profile starts with the project's own settings.
        return;
    }
    for(const auto& setting : get_performance_settings())
    {
        if(setting.applies != nullptr && !setting.applies(profile.resolved))
        {
            continue;
        }
        const auto current = setting.cost(profile.resolved);
        const auto start = setting.cost(profile.start);
        if(current <= start)
        {
            continue;
        }
        auto item = context.make(rules::COSTLIER_THAN_START,
                                 make_setting_subject(setting.path),
                                 fmt::format("{} is {}, where a new profile of its platform starts with {}. {}",
                                             setting.label,
                                             setting.describe(profile.resolved),
                                             setting.describe(profile.start),
                                             setting.reason));
        // Phones carry the measured costs; a browser build may run on a computer as well.
        item.level = profile.platform == target_platform::android ? severity::warning : severity::info;
        item.profiles.push_back(profile.name);
        item.fix = fixes::USE_PLATFORM_START;
        context.add(std::move(item));
    }
}

void check_default_compression(rule_context& context, const profile_record& profile)
{
    if(profile.resolved.assets.texture.default_compression == texture_importer_meta::compression_quality::none)
    {
        auto item = context.make(rules::TEXTURE_DEFAULT_UNCOMPRESSED,
                                 make_setting_subject("assets/texture/default_compression"),
                                 "Assets > Textures > Default Compression is None.");
        item.profiles.push_back(profile.name);
        context.add(std::move(item));
    }
    if(profile.resolved.assets.audio.default_compression == audio_importer_meta::compression_quality::none)
    {
        auto item = context.make(rules::AUDIO_DEFAULT_UNCOMPRESSED,
                                 make_setting_subject("assets/audio/default_compression"),
                                 "Assets > Audio > Default Compression is None.");
        item.profiles.push_back(profile.name);
        context.add(std::move(item));
    }
}

void check_cluster_triangles(rule_context& context, const profile_record& profile)
{
    const auto min_triangles = asset_compiler::resolve_min_cluster_triangles({}, profile.resolved.assets.mesh);
    if(!profile.resolved.graphics.cluster_rendering || min_triangles >= mesh::DEFAULT_MIN_CLUSTER_TRIANGLES)
    {
        return;
    }
    auto item = context.make(rules::SMALL_MESHES_FROM_CLUSTERS,
                             make_setting_subject("assets/mesh/default_min_cluster_triangles"),
                             fmt::format("Assets > Meshes > Default Min Cluster Triangles is {}, where a new project has {}.",
                                         min_triangles,
                                         mesh::DEFAULT_MIN_CLUSTER_TRIANGLES));
    item.profiles.push_back(profile.name);
    context.add(std::move(item));
}

/// Whether a rate is over a guideline, where 0 is no guideline. A rate a rounding error above it (1 / 0.008333) is not.
auto is_over_guideline(double rate, std::int64_t guideline) -> bool
{
    return guideline > 0 && std::lround(rate) > guideline;
}

void check_physics_rate(rule_context& context, const profile_record& profile)
{
    const float step = profile.resolved.physics.fixed_timestep;
    if(step <= 0.0f)
    {
        return;
    }
    const double rate = 1.0 / double(step);
    const auto limit = context.get_threshold(rules::PHYSICS_RATE, thresholds::MAX_RATE, profile.platform);
    if(!is_over_guideline(rate, limit))
    {
        return;
    }
    auto item = context.make(rules::PHYSICS_RATE,
                             make_setting_subject("physics/fixed_timestep"),
                             fmt::format("Physics > Fixed Timestep is {:g} s: the physics steps {:.0f} times a second, over "
                                         "the {}-step guideline.",
                                         step,
                                         rate,
                                         limit));
    item.profiles.push_back(profile.name);
    context.add(std::move(item));
}

/// Physics that already falls behind at a frame rate a slow device plays at.
void check_physics_slow_motion(rule_context& context, const profile_record& profile)
{
    const auto& physics = profile.resolved.physics;
    if(physics.fixed_timestep <= 0.0f || physics.max_fixed_steps <= 0)
    {
        return;
    }
    const double slowest_kept_rate = 1.0 / (double(physics.fixed_timestep) * physics.max_fixed_steps);
    const auto limit = context.get_threshold(rules::PHYSICS_SLOW_MOTION, thresholds::FRAME_RATE, profile.platform);
    if(!is_over_guideline(slowest_kept_rate, limit))
    {
        return;
    }
    auto item = context.make(rules::PHYSICS_SLOW_MOTION,
                             make_setting_subject("physics/max_fixed_steps"),
                             fmt::format("Physics > Max Fixed Steps is {} with steps of {:g} s: below {:.0f} frames a second "
                                         "physics and OnFixedUpdate run in slow motion.",
                                         physics.max_fixed_steps,
                                         physics.fixed_timestep,
                                         slowest_kept_rate));
    item.profiles.push_back(profile.name);
    context.add(std::move(item));
}

void check_audio_voices(rule_context& context, const profile_record& profile)
{
    const int voices = profile.resolved.audio.max_voices;
    const auto limit = context.get_threshold(rules::AUDIO_VOICES, thresholds::MAX_VOICES, profile.platform);
    if(!is_over_guideline(voices, limit))
    {
        return;
    }
    auto item = context.make(rules::AUDIO_VOICES,
                             make_setting_subject("audio/max_voices"),
                             fmt::format("Audio > Max Voices is {}, over the guideline of {}.", voices, limit));
    item.profiles.push_back(profile.name);
    context.add(std::move(item));
}

void check_web_phone_settings(rule_context& context, const profile_record& profile)
{
    if(profile.platform != target_platform::web || profile.deploy.web.lowers_settings_on_phones)
    {
        return;
    }
    auto item = context.make(rules::WEB_PHONES_RUN_PROFILE,
                             {subject_kind::profile, profile.name, "Lower Settings On Phones", {}, 0},
                             "Lower Settings On Phones is off: phones and tablets run the profile's own settings.");
    item.profiles.push_back(profile.name);
    context.add(std::move(item));
}

} // namespace

void check_settings(rule_context& context)
{
    for(const auto& profile : context.get_input().profiles)
    {
        check_costlier_than_start(context, profile);
        check_default_compression(context, profile);
        check_cluster_triangles(context, profile);
        check_physics_rate(context, profile);
        check_physics_slow_motion(context, profile);
        check_audio_voices(context, profile);
        check_web_phone_settings(context, profile);
    }
}

} // namespace unravel::audit::detail
