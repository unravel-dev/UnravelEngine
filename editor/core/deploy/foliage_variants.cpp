#include "foliage_variants.h"
#include "files.h"
#include "keys.h"
#include "profile_cache.h"

#include <asset_compiler/asset_compiler.h>
#include <engine/assets/impl/asset_extensions.h>
#include <engine/foliage/foliage_store.h>

namespace unravel::deployment
{
namespace
{
constexpr cook_wording FOLIAGE_WORDING{"foliage store(s)", "foliage variant(s)", "foliage cache"};

/// Whether the profile draws fewer plants than the editor's compiled stores hold.
auto thins_out(const foliage_cook_plan& plan) -> bool
{
    return plan.density < 1.0f;
}

auto cook_store(const foliage_cook_plan& plan, const std::string& key) -> cook_outcome
{
    return cook_variant(key,
                        plan.compiled,
                        plan.variants,
                        {thins_out(plan),
                         [&](const fs::path& file)
                         {
                             return asset_compiler::is_foliage_instances_compiled(key, file);
                         },
                         [&](const fs::path& file)
                         {
                             return asset_compiler::is_foliage_instances_compiled(key, file, plan.density);
                         },
                         [&](const fs::path& file)
                         {
                             return asset_compiler::compile_foliage_instances(key, file, plan.density);
                         }});
}
} // namespace

auto foliage_cook_plan::has_work() const -> bool
{
    return !stores.shipped.empty() || !stores.left_out.empty() || is_present(variants);
}

auto make_foliage_cook_plan(const fs::path& project_root,
                            const deploy_settings& params,
                            const settings& runtime_settings,
                            const asset_database::database_t& database,
                            const left_out_assets& left_out) -> foliage_cook_plan
{
    foliage_cook_plan plan;
    plan.stores = split_assets(database, is_asset_key<foliage_store>, left_out);
    plan.profile = params.profile;
    plan.density = foliage_resolve_density(runtime_settings.graphics.foliage.density_scale);
    plan.variants = get_profile_foliage_folder(project_root, params.profile, CONTENT_PROTOCOL);
    plan.compiled = fs::resolve_protocol(ex::get_compiled_directory(CONTENT_PROTOCOL));
    return plan;
}

auto cook_foliage_variants(const foliage_cook_plan& plan) -> cook_report
{
    return cook_variants(
        plan.stores,
        plan.variants,
        [&plan](const std::string& key)
        {
            return cook_store(plan, key);
        },
        [&plan](const std::string&)
        {
            return thins_out(plan);
        });
}

void cook_foliage(const foliage_cook_plan& plan)
{
    report_cook_or_throw(plan.profile, cook_foliage_variants(plan), FOLIAGE_WORDING);
}

} // namespace unravel::deployment
