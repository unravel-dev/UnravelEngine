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

/// The integer constants whose names start with @p prefix that the shader file @p path defines (#define PREFIX_NAME 12u),
/// by name.
inline auto parse_shader_constants(const std::string& path, const std::string& prefix) -> std::map<std::string, uint32_t>
{
    std::map<std::string, uint32_t> constants;
    std::ifstream file(path);
    const std::regex define("#define (" + prefix + R"(\w+) (0x[0-9A-Fa-f]+|\d+)u?\s*)");
    std::string line;
    while(std::getline(file, line))
    {
        std::smatch match;
        if(std::regex_match(line, match, define))
        {
            constants[match[1].str()] = uint32_t(std::stoul(match[2].str(), nullptr, 0));
        }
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

} // namespace unravel::test
