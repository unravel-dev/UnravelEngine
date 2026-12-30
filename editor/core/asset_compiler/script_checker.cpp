#include "script_checker.h"

#include <algorithm>

namespace unravel::asset_compiler
{
auto script_checker::check(const std::vector<script_set>& sets, const std::vector<project_library>& libraries) -> script_check
{
    script_check result;
    new_libraries_.clear();
    for(const auto& set : sets)
    {
        if(!build(set, false, libraries, result.errors) || !build(set, true, libraries, result.errors))
        {
            result.builds = false;
            result.failed_set = set.name;
            return result;
        }
    }
    return result;
}

auto script_checker::build(const script_set& set,
                           bool is_editor,
                           const std::vector<project_library>& libraries,
                           std::vector<script_compilation_entry>& errors) -> bool
{
    script_build build;
    build.files = set.get_scripts(is_editor);
    build.output = get_library_file(set.name, is_editor);
    if(build.files.empty())
    {
        return true;
    }
    build.references = get_set_references(set,
                                          is_editor,
                                          [this](const std::string& name, bool is_editor_file)
                                          {
                                              return get_library_file(name, is_editor_file);
                                          });
    const auto library_files = get_library_references(libraries, is_editor);
    build.references.insert(build.references.end(), library_files.begin(), library_files.end());
    const auto known = built_.find(build.output);
    const bool is_current = known != built_.end() && known->second.files == build.files &&
                            known->second.references == build.references &&
                            std::none_of(build.references.begin(),
                                         build.references.end(),
                                         [this](const fs::path& reference)
                                         {
                                             return new_libraries_.count(reference) != 0;
                                         });
    if(is_current)
    {
        return true;
    }
    auto result = build_script_files(build);
    if(!result.succeeded)
    {
        built_.erase(build.output);
        errors = std::move(result.errors);
        return false;
    }
    new_libraries_.insert(build.output);
    built_[build.output] = std::move(build);
    return true;
}

auto script_checker::get_library_file(const std::string& set_name, bool is_editor) const -> fs::path
{
    // The kind comes first: a set can be named like another one with any ending.
    return folder_.get_path() / ((is_editor ? "editor." : "game.") + set_name + ".dll");
}

} // namespace unravel::asset_compiler
