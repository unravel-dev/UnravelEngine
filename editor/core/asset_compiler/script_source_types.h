#pragma once

#include <hpp/string_view.hpp>

#include <string>
#include <vector>

namespace unravel::asset_compiler
{
/**
 * @brief The names of the types a C# source declares outside any other type, in the order it declares them: classes,
 *        structs, interfaces, enums, records and delegates, without their namespaces.
 *
 * Read from the text alone, so it answers for a script that was never compiled or does not compile. Every branch of
 * an #if counts.
 */
auto get_declared_script_types(hpp::string_view source) -> std::vector<std::string>;
} // namespace unravel::asset_compiler
