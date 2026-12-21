#pragma once

#include "deploy_settings.h"
#include "variant_cook.h"

#include <engine/assets/asset_storage.h>
#include <engine/settings/settings.h>
#include <filesystem/filesystem.h>

#include <cstdint>
#include <string>

/// A deploy's destructible variants: a profile with a Max Destructible Pieces cuts every destructible the editor cut
/// into more pieces into fewer, larger ones, so those ship from the profile's cache,
/// cache/profiles/<profile>/destructibles/app, one file per destructible and profile.
namespace unravel::deployment
{

/// What cooking a profile's destructibles reads, resolved before it runs.
struct destructible_cook_plan
{
    std::string profile;
    /// The profile's Max Destructible Pieces: 0 ships every destructible as the editor cut it.
    std::uint32_t max_pieces{};
    /// The editor's compiled folder of the project's assets.
    fs::path compiled;
    /// cache/profiles/<profile>/destructibles/app: the variants, laid out as the compiled folder.
    fs::path variants;
    /// The project's destructibles, by whether the deploy ships them.
    asset_split destructibles;

    /// Whether the cook has anything to do: destructibles to cook, or variants of an earlier deploy to check or delete.
    auto has_work() const -> bool;
};

/**
 * @param database The project's asset index.
 * @param left_out The assets the content selection leaves out.
 */
auto make_destructible_cook_plan(const fs::path& project_root,
                                 const deploy_settings& params,
                                 const settings& runtime_settings,
                                 const asset_database::database_t& database,
                                 const left_out_assets& left_out) -> destructible_cook_plan;

/**
 * @brief Brings the profile's destructible variants in step with the project: every shipped destructible the editor cut
 * into more pieces than the profile's limit gets a variant cut into no more (asset_compiler::compile_destructible),
 * whose manifest proves it current (cut again when it is not), and every other file in the profile's destructible
 * cache is deleted. A destructible within the limit, and every one of a profile without a limit, ships the editor's
 * file.
 */
auto cook_destructible_variants(const destructible_cook_plan& plan) -> cook_report;

/// cook_destructible_variants for a deploy step: logs what it did and throws with the destructibles that did not
/// compile.
void cook_destructibles(const destructible_cook_plan& plan);

} // namespace unravel::deployment
