#include "destructible_variants.h"
#include "files.h"
#include "keys.h"
#include "profile_cache.h"

#include <asset_compiler/asset_compiler.h>
#include <engine/assets/impl/asset_extensions.h>
#include <engine/meta/physics/destructible.hpp>

#include <algorithm>

namespace unravel::deployment
{
namespace
{
constexpr cook_wording DESTRUCTIBLE_WORDING{"destructible(s)", "destructible variant(s)", "destructible cache"};

/// Whether the editor's compiled @p file holds more pieces than @p max_pieces, or cannot be read: a destructible the
/// profile cuts differently from the editor.
auto has_more_pieces(const fs::path& file, std::uint32_t max_pieces) -> bool
{
    std::uint32_t pieces = 0;
    return !load_piece_count_from_file_bin(file.string(), pieces) || pieces > max_pieces;
}

auto cook_destructible(const destructible_cook_plan& plan, const std::string& key) -> cook_outcome
{
    const bool needs_variant =
        plan.max_pieces > 0 && has_more_pieces(plan.compiled / get_compiled_relative_path(key), plan.max_pieces);
    return cook_variant(key,
                        plan.compiled,
                        plan.variants,
                        {needs_variant,
                         [&](const fs::path& file)
                         {
                             return asset_compiler::is_destructible_compiled(key, file);
                         },
                         [&](const fs::path& file)
                         {
                             return asset_compiler::is_destructible_compiled(key, file, plan.max_pieces);
                         },
                         [&](const fs::path& file)
                         {
                             return asset_compiler::compile_destructible(key, file, plan.max_pieces);
                         }});
}
} // namespace

auto destructible_cook_plan::has_work() const -> bool
{
    return !destructibles.shipped.empty() || !destructibles.left_out.empty() || is_present(variants);
}

auto make_destructible_cook_plan(const fs::path& project_root,
                                 const deploy_settings& params,
                                 const settings& runtime_settings,
                                 const asset_database::database_t& database,
                                 const left_out_assets& left_out) -> destructible_cook_plan
{
    destructible_cook_plan plan;
    plan.destructibles = split_assets(database, is_asset_key<destructible>, left_out);
    plan.profile = params.profile;
    plan.max_pieces = std::uint32_t(std::max(runtime_settings.physics.max_destructible_pieces, 0));
    plan.variants = get_profile_destructible_folder(project_root, params.profile, CONTENT_PROTOCOL);
    plan.compiled = fs::resolve_protocol(ex::get_compiled_directory(CONTENT_PROTOCOL));
    return plan;
}

auto cook_destructible_variants(const destructible_cook_plan& plan) -> cook_report
{
    return cook_variants(
        plan.destructibles,
        plan.variants,
        [&plan](const std::string& key)
        {
            return cook_destructible(plan, key);
        },
        [&plan](const std::string&)
        {
            // A left-out destructible's variant is kept while the profile has a limit: a later deploy checks it
            // before shipping it.
            return plan.max_pieces > 0;
        });
}

void cook_destructibles(const destructible_cook_plan& plan)
{
    report_cook_or_throw(plan.profile, cook_destructible_variants(plan), DESTRUCTIBLE_WORDING);
}

} // namespace unravel::deployment
