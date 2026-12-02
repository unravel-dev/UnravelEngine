#pragma once

#include "deploy_settings.h"
#include "variant_cook.h"

#include <engine/assets/asset_storage.h>
#include <engine/settings/settings.h>
#include <filesystem/filesystem.h>

#include <string>

/// A deploy's foliage variants: a profile whose foliage Density Scale is below 1 never draws the plants whose thinning
/// rank is not below it, so the Foliage components' instances ship from the profile's cache without them,
/// cache/profiles/<profile>/foliage/app, one file per store and profile.
namespace unravel::deployment
{

/// What cooking a profile's foliage instances reads, resolved before it runs.
struct foliage_cook_plan
{
    std::string profile;
    /// The profile's foliage Density Scale (foliage_resolve_density): the most any of the build's settings draws, as a
    /// phone's settings only lower it and a component's own Density Scale multiplies it by at most 1.
    float density{1.0f};
    /// The editor's compiled folder of the project's assets.
    fs::path compiled;
    /// cache/profiles/<profile>/foliage/app: the variants, laid out as the compiled folder.
    fs::path variants;
    /// The project's foliage instances, by whether the deploy ships them.
    asset_split stores;

    /// Whether the cook has anything to do: stores to cook, or variants of an earlier deploy to check or delete.
    auto has_work() const -> bool;
};

/**
 * @param database The project's asset index.
 * @param left_out The assets the content selection leaves out.
 */
auto make_foliage_cook_plan(const fs::path& project_root,
                            const deploy_settings& params,
                            const settings& runtime_settings,
                            const asset_database::database_t& database,
                            const left_out_assets& left_out) -> foliage_cook_plan;

/**
 * @brief Brings the profile's foliage variants in step with the project: every shipped store gets a variant without the
 * plants the profile's density leaves out, whose manifest proves it current (compiled again when it is not), and every
 * other file in the profile's foliage cache is deleted. A profile that draws every plant ships the editor's files.
 */
auto cook_foliage_variants(const foliage_cook_plan& plan) -> cook_report;

/// cook_foliage_variants for a deploy step: logs what it did and throws with the stores that did not compile.
void cook_foliage(const foliage_cook_plan& plan);

} // namespace unravel::deployment
