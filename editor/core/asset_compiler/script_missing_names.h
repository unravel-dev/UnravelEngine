#pragma once

#include "asset_compiler.h"
#include "script_source_types.h"

#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace unravel::asset_compiler
{

/**
 * @brief The names a failed build of C# scripts did not find, and which declared types they stand for.
 *
 * Each name is read from the source at the place the compiler points at, whole as it is written there
 * ("Kit.Ui.Button"). A type is what a name stands for when the name ends the type's full name and the source writes
 * the rest of the type's namespace too, in a using line or a namespace of its own.
 */
class missing_script_names
{
public:
    /// Reads the sources the errors are in.
    explicit missing_script_names(const std::vector<script_compilation_entry>& errors);

    /// The missing name that stands for `type`, as a script writes it; empty when none does.
    auto find_name_of(const declared_script_type& type) const -> std::string;
    /// Whether a script uses the namespace `type` is in, and the compiler did not find it.
    auto is_namespace_missing(const declared_script_type& type) const -> bool;

private:
    struct missing_name
    {
        /// The name up to one of its parts, which may be the type's name ("Kit.Ui.Button" of "Kit.Ui.Button.Create").
        std::string name;
        std::size_t source{};
    };

    void add(const std::string& name, std::size_t source);
    auto writes_namespace(std::size_t source, const std::string& name) const -> bool;

    /// The words of each source with an error.
    std::vector<std::unordered_set<std::string>> source_words_;
    /// By the last part of the name.
    std::unordered_multimap<std::string, missing_name> names_;
    /// The sources that miss a name as a whole, by the name: what a using line of a missing namespace gives.
    std::unordered_multimap<std::string, std::size_t> whole_names_;
};

} // namespace unravel::asset_compiler
