#include "video_variants.h"
#include "files.h"
#include "keys.h"
#include "profile_cache.h"

#include <asset_compiler/asset_compiler.h>
#include <engine/assets/impl/asset_extensions.h>
#include <engine/video/video_clip.h>

namespace unravel::deployment
{
namespace
{
constexpr cook_wording VIDEO_WORDING{"video clip(s)", "video variant(s)", "video cache"};

/// Whether the profile compiles clips differently from the editor, which compiles them for the desktop.
auto needs_video_variant(const video_cook_plan& plan) -> bool
{
    return asset_compiler::keeps_video_source_file(plan.platform) !=
           asset_compiler::keeps_video_source_file(target_platform::desktop);
}

auto cook_video_clip(const video_cook_plan& plan, const std::string& key) -> cook_outcome
{
    return cook_variant(key,
                        plan.compiled,
                        plan.variants,
                        {needs_video_variant(plan),
                         [&](const fs::path& file)
                         {
                             return asset_compiler::is_video_clip_compiled_for(key, file, target_platform::desktop);
                         },
                         [&](const fs::path& file)
                         {
                             return asset_compiler::is_video_clip_compiled_for(key, file, plan.platform);
                         },
                         [&](const fs::path& file)
                         {
                             return asset_compiler::compile_video_clip(key, file, plan.platform);
                         }});
}
} // namespace

auto video_cook_plan::has_work() const -> bool
{
    return !clips.shipped.empty() || !clips.left_out.empty() || is_present(variants);
}

auto make_video_cook_plan(const fs::path& project_root,
                          const deploy_settings& params,
                          const asset_database::database_t& database,
                          const left_out_assets& left_out) -> video_cook_plan
{
    video_cook_plan plan;
    plan.clips = split_assets(database, is_asset_key<video_clip>, left_out);
    plan.profile = params.profile;
    plan.platform = params.deploy_target;
    plan.variants = get_profile_video_folder(project_root, params.profile, CONTENT_PROTOCOL);
    plan.compiled = fs::resolve_protocol(ex::get_compiled_directory(CONTENT_PROTOCOL));
    return plan;
}

auto cook_video_variants(const video_cook_plan& plan) -> cook_report
{
    return cook_variants(
        plan.clips,
        plan.variants,
        [&plan](const std::string& key)
        {
            return cook_video_clip(plan, key);
        },
        [&plan](const std::string& /*key*/)
        {
            return needs_video_variant(plan);
        });
}

void cook_videos(const video_cook_plan& plan)
{
    report_cook_or_throw(plan.profile, cook_video_variants(plan), VIDEO_WORDING);
}

} // namespace unravel::deployment
