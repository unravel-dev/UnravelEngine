#include "project_scripts.h"
#include "package_export.h"

#include <algorithm>
#include <fstream>

namespace unravel::packages
{
namespace
{
constexpr char NESTED_TYPE_SEPARATOR = '+';
} // namespace

project_scripts::project_scripts(const fs::path& project_root,
                                 const asset_database::database_t& database,
                                 const project_packages& packages)
{
    for(const auto& [uid, meta] : database)
    {
        if(!is_script_key(meta.location))
        {
            continue;
        }
        project_script script;
        script.key = meta.location;
        script.uid = uid;
        script.file = get_source_path(project_root, meta.location);
        if(const auto* owner = packages.find_owner(meta.location, uid))
        {
            script.package = owner->name;
        }
        std::ifstream stream(script.file, std::ios::binary);
        script.types = asset_compiler::get_declared_script_types(fs::read_stream_str(stream));
        scripts_.push_back(std::move(script));
    }
    std::sort(scripts_.begin(),
              scripts_.end(),
              [](const project_script& lhs, const project_script& rhs)
              {
                  return lhs.key < rhs.key;
              });
    libraries_ = asset_compiler::list_project_libraries(project_root, database);
    for(std::size_t index = 0; index < scripts_.size(); ++index)
    {
        for(const auto& type : scripts_[index].types)
        {
            scripts_by_type_.emplace(type.full_name, index);
        }
    }
}

auto project_scripts::find_declaring(const std::string& full_name) const -> std::vector<const project_script*>
{
    const auto [begin, end] = scripts_by_type_.equal_range(full_name.substr(0, full_name.find(NESTED_TYPE_SEPARATOR)));
    std::vector<const project_script*> declaring;
    for(auto found = begin; found != end; ++found)
    {
        declaring.push_back(&scripts_[found->second]);
    }
    return declaring;
}

auto get_source_path(const fs::path& project_root, const std::string& key) -> fs::path
{
    return project_root / "data" / fs::path(get_data_path(key));
}

} // namespace unravel::packages
