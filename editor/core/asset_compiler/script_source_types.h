#pragma once

#include <hpp/string_view.hpp>

#include <string>
#include <unordered_set>
#include <vector>

namespace unravel::asset_compiler
{
/// A type a C# source declares.
struct declared_script_type
{
    /// The name in the source, without its type parameters ("Pool").
    std::string name;
    /// The name .NET gives it: the namespace, the name, and the number of its type parameters ("Game.Pool`1").
    std::string full_name;
    bool is_partial{};
};

/**
 * @brief The types a C# source declares outside any other type, in the order it declares them: classes, structs,
 *        interfaces, enums, records and delegates. A type of the file alone (`file class`) is left out, as no other
 *        file sees it.
 *
 * Read from the text alone, so it answers for a script that was never compiled or does not compile. Every branch of
 * an #if counts.
 */
auto get_declared_script_types(hpp::string_view source) -> std::vector<declared_script_type>;

/// The identifiers, keywords and numbers a C# source uses outside its comments and literals.
auto get_script_words(hpp::string_view source) -> std::unordered_set<std::string>;

/// The source without the byte order mark a UTF-8 file can start with.
auto skip_byte_order_mark(hpp::string_view source) -> hpp::string_view;

/// Whether a byte of a C# source belongs to an identifier.
auto is_script_word_char(char c) -> bool;
} // namespace unravel::asset_compiler
