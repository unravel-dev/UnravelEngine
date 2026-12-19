#pragma once

#include "deploy_settings.h"
#include "variant_cook.h"

#include <engine/assets/asset_storage.h>
#include <engine/settings/target_platform.h>
#include <filesystem/filesystem.h>

#include <string>

/// A deploy's Video Clip variants: a browser build plays each clip's source file in the page's video element, so its
/// clips ship from the profile's cache, cache/profiles/<profile>/video/app, one file per clip and profile; every other
/// build ships the editor's clips, which the GPU's decoder plays.
namespace unravel::deployment
{

/// What cooking a profile's Video Clips reads, resolved before it runs.
struct video_cook_plan
{
    std::string profile;
    /// The platform the profile builds for: a browser's clips are cooked, every other's are the editor's.
    target_platform platform{target_platform::desktop};
    /// The editor's compiled folder of the project's assets.
    fs::path compiled;
    /// cache/profiles/<profile>/video/app: the variants, laid out as the compiled folder.
    fs::path variants;
    /// The project's clips, by whether the deploy ships them.
    asset_split clips;

    /// Whether the cook has anything to do: clips to cook, or variants of an earlier deploy to check or delete.
    auto has_work() const -> bool;
};

/**
 * @param database The project's asset index.
 * @param left_out The assets the content selection leaves out.
 */
auto make_video_cook_plan(const fs::path& project_root,
                          const deploy_settings& params,
                          const asset_database::database_t& database,
                          const left_out_assets& left_out) -> video_cook_plan;

/**
 * @brief Brings the profile's Video Clip variants in step with the project: in a browser build every shipped clip gets
 * a variant whose manifest proves it current (compiled again when it is not), and every other file in the profile's
 * video cache is deleted, so the cache never holds a variant that could ship stale.
 */
auto cook_video_variants(const video_cook_plan& plan) -> cook_report;

/// cook_video_variants for a deploy step: logs what it did and throws with the clips that did not compile.
void cook_videos(const video_cook_plan& plan);

} // namespace unravel::deployment
