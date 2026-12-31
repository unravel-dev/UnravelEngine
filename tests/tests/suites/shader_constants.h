#pragma once

/**
 * The constants a shader file defines, and the check that holds them to the C++ ones.
 */

#include "../tests.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <map>
#include <regex>
#include <string>
#include <vector>

namespace unravel::test
{

/// The constants whose names start with @p prefix and whose values match the pattern @p value that the shader file @p path defines
/// (#define PREFIX_NAME value), by name.
inline auto parse_shader_defines(const std::string& path, const std::string& prefix, const std::string& value)
    -> std::map<std::string, std::string>
{
    std::map<std::string, std::string> constants;
    std::ifstream file(path);
    const std::regex define("#define (" + prefix + R"(\w+) ()" + value + R"()u?\s*)");
    std::string line;
    while(std::getline(file, line))
    {
        std::smatch match;
        if(std::regex_match(line, match, define))
        {
            constants[match[1].str()] = match[2].str();
        }
    }
    return constants;
}

/// The integer constants whose names start with @p prefix that the shader file @p path defines (#define PREFIX_NAME 12u),
/// by name.
inline auto parse_shader_constants(const std::string& path, const std::string& prefix) -> std::map<std::string, uint32_t>
{
    std::map<std::string, uint32_t> constants;
    for(const auto& [name, value] : parse_shader_defines(path, prefix, R"(0x[0-9A-Fa-f]+|\d+)"))
    {
        constants[name] = uint32_t(std::stoul(value, nullptr, 0));
    }
    return constants;
}

/// A constant of a shader file and its value in C++.
struct shader_constant
{
    const char* name;
    uint32_t value;
};

/// Checks that the shader file @p path defines each of @p expected with its value, and no other integer whose name starts
/// with @p prefix: a new one lands in the list too.
inline void check_shader_constants(const std::string& path, const std::string& prefix, const std::vector<shader_constant>& expected)
{
    const auto shader = parse_shader_constants(path, prefix);
    bool is_matching = !shader.empty();
    for(const auto& constant : expected)
    {
        const auto found = shader.find(constant.name);
        const bool is_same = found != shader.end() && found->second == constant.value;
        if(!is_same)
        {
            std::printf("  %s differs between %s and C++\n", constant.name, path.c_str());
        }
        is_matching = is_matching && is_same;
    }
    bool is_owned = true;
    for(const auto& [name, value] : shader)
    {
        const bool owned = std::any_of(expected.begin(),
                                       expected.end(),
                                       [&name = name](const shader_constant& constant)
                                       {
                                           return name == constant.name;
                                       });
        if(!owned)
        {
            std::printf("  %s in %s has no C++ counterpart in the test's list\n", name.c_str(), path.c_str());
        }
        is_owned = is_owned && owned;
    }
    check(is_matching, "the shader layout constants match the C++ ones");
    check(is_owned, "every shader layout constant has a C++ counterpart");
}

/// Checks that the constants with a decimal point whose names start with @p prefix that the shader file @p path defines are
/// @p expected.
inline void check_shader_fractions(const std::string& path, const std::string& prefix, const std::map<std::string, float>& expected)
{
    std::map<std::string, float> constants;
    for(const auto& [name, value] : parse_shader_defines(path, prefix, R"(\d+\.\d+(?:[eE]-?\d+)?)"))
    {
        constants[name] = std::stof(value);
    }
    check(constants == expected, "the shader's fractions match the C++ ones");
}

} // namespace unravel::test
