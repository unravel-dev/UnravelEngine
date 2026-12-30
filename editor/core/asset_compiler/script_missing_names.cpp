#include "script_missing_names.h"

#include <filesystem/filesystem.h>
#include <string_utils/utils.h>

#include <algorithm>
#include <array>
#include <fstream>
#include <map>

namespace unravel::asset_compiler
{
namespace
{
constexpr const char* ATTRIBUTE_SUFFIX = "Attribute";

/// Whether an error says that a type, a namespace or another name was not found.
auto is_missing_name_error(const script_compilation_entry& error) -> bool
{
    static constexpr std::array<const char*, 4> CODES = {"CS0103", "CS0234", "CS0246", "CS0400"};
    return std::any_of(CODES.begin(), CODES.end(), [&error](const char* code) { return error.code == code; });
}

/// The offset of the compiler's line and column, both counted from 1; the column counts UTF-16 units.
auto find_offset(const std::string& source, int line, int column) -> std::size_t
{
    std::size_t offset = 0;
    for(int current = 1; current < line; ++current)
    {
        const auto end = source.find('\n', offset);
        if(end == std::string::npos)
        {
            return source.size();
        }
        offset = end + 1;
    }
    for(int current = 1; current < column && offset < source.size();)
    {
        const auto lead = static_cast<unsigned char>(source[offset]);
        const std::size_t length = lead < 0x80 ? 1 : lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4;
        current += length == 4 ? 2 : 1;
        offset += length;
    }
    return std::min(offset, source.size());
}

/// The dotted name around `offset`.
auto read_dotted_name(const std::string& source, std::size_t offset) -> std::string
{
    const auto is_part = [&source](std::size_t index)
    {
        return is_script_word_char(source[index]) || source[index] == '.';
    };
    auto begin = offset;
    while(begin > 0 && is_part(begin - 1))
    {
        --begin;
    }
    auto end = offset;
    while(end < source.size() && is_part(end))
    {
        ++end;
    }
    return source.substr(begin, end - begin);
}

/// The namespace of a full type name; empty for a type outside any.
auto get_namespace_of(const declared_script_type& type) -> std::string
{
    const auto dot = type.full_name.rfind('.');
    return dot == std::string::npos ? std::string{} : type.full_name.substr(0, dot);
}

auto ends_with_name(const std::string& text, const std::string& name) -> bool
{
    return text.ends_with(name) &&
           (text.size() == name.size() || text[text.size() - name.size() - 1] == '.');
}
} // namespace

missing_script_names::missing_script_names(const std::vector<script_compilation_entry>& errors)
{
    struct read_source
    {
        std::string text;
        std::size_t index{};
    };
    std::map<std::string, read_source> sources;
    for(const auto& error : errors)
    {
        if(!is_missing_name_error(error))
        {
            continue;
        }
        const auto [source, is_new] = sources.try_emplace(error.file);
        if(is_new)
        {
            std::ifstream stream(fs::path(error.file), std::ios::binary);
            // The compiler counts its columns without the mark.
            source->second.text = std::string(skip_byte_order_mark(fs::read_stream_str(stream)));
            source->second.index = source_words_.size();
            source_words_.push_back(get_script_words(source->second.text));
        }
        const auto& text = source->second.text;
        add(read_dotted_name(text, find_offset(text, error.line, error.column)), source->second.index);
    }
}

void missing_script_names::add(const std::string& name, std::size_t source)
{
    whole_names_.emplace(name, source);
    std::string leading;
    for(const auto& part : string_utils::tokenize(name, "."))
    {
        leading += leading.empty() ? part : "." + part;
        names_.emplace(part, missing_name{leading, source});
    }
}

auto missing_script_names::writes_namespace(std::size_t source, const std::string& name) const -> bool
{
    const auto parts = string_utils::tokenize(name, ".");
    return std::all_of(parts.begin(),
                       parts.end(),
                       [&words = source_words_[source]](const std::string& part)
                       {
                           return words.count(part) != 0;
                       });
}

auto missing_script_names::find_name_of(const declared_script_type& type) const -> std::string
{
    const auto type_namespace = get_namespace_of(type);
    const auto qualify = [&type_namespace](const std::string& name)
    {
        return type_namespace.empty() ? name : type_namespace + "." + name;
    };
    // An attribute class is written with or without its suffix.
    std::vector<std::string> written_names{type.name};
    if(type.name.ends_with(ATTRIBUTE_SUFFIX))
    {
        written_names.push_back(type.name.substr(0, type.name.size() - std::char_traits<char>::length(ATTRIBUTE_SUFFIX)));
    }
    for(const auto& written : written_names)
    {
        const auto [begin, end] = names_.equal_range(written);
        for(auto missing = begin; missing != end; ++missing)
        {
            const auto& [name, source] = missing->second;
            if(ends_with_name(qualify(written), name) && writes_namespace(source, type_namespace))
            {
                return name;
            }
        }
        const auto [whole_begin, whole_end] = whole_names_.equal_range(type_namespace);
        for(auto missing = whole_begin; missing != whole_end; ++missing)
        {
            if(source_words_[missing->second].count(written) != 0)
            {
                return written;
            }
        }
    }
    return {};
}

auto missing_script_names::is_namespace_missing(const declared_script_type& type) const -> bool
{
    const auto type_namespace = get_namespace_of(type);
    return !type_namespace.empty() && whole_names_.count(type_namespace) != 0;
}

} // namespace unravel::asset_compiler
