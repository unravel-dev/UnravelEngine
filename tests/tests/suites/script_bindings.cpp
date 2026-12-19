/*
 * Validation suite for the internal calls the engine's C# scripts declare.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "script bindings"
 *
 * A C# method declared [MethodImpl(MethodImplOptions.InternalCall)] extern binds, when a script first calls it, to
 * the native function registered as "Namespace.Type::method"; a name nobody registered throws
 * MissingMethodException in that script. These read every such declaration under engine_data/data/scripts and look
 * its name up in the registry that register_script_bindings fills, as the engine does before scripts load.
 */

#include "../tests.h"

#include <engine/scripting/ecs/systems/bindings/script_bindings.h>

#include <clrpp/clr_internal_call.h>
#include <filesystem/filesystem.h>
#include <hpp/string_view.hpp>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

using namespace unravel::test;
using namespace unravel;

namespace
{

/// What the scan of one C# file found: its internal calls by the names the weaver binds, and whether its braces
/// closed, which says the scan understood the file.
struct script_extern_scan
{
    std::vector<std::string> names;
    bool balanced = true;
};

auto read_script_source(const fs::path& path) -> std::string
{
    std::ifstream in(path, std::ios::binary);
    return fs::read_stream_str(in);
}

auto is_script_word_char(char c) -> bool
{
    return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
}

auto count_quotes_at(const std::string& text, size_t pos) -> size_t
{
    size_t count = 0;
    while(pos + count < text.size() && text[pos + count] == '"')
    {
        ++count;
    }
    return count;
}

auto skip_script_literal(const std::string& text, size_t pos) -> size_t;

/// The end of an interpolation hole that starts after @p pos's '{', with the literals inside it skipped.
auto skip_interpolation_hole(const std::string& text, size_t pos) -> size_t
{
    int depth = 1;
    while(pos < text.size() && depth > 0)
    {
        const char c = text[pos];
        if(c == '"' || c == '\'' || ((c == '$' || c == '@') && pos + 1 < text.size() &&
                                      (text[pos + 1] == '"' || text[pos + 1] == '$' || text[pos + 1] == '@')))
        {
            pos = skip_script_literal(text, pos);
            continue;
        }
        depth += c == '{' ? 1 : c == '}' ? -1 : 0;
        ++pos;
    }
    return pos;
}

/// The position after the string or character literal at @p pos, with its prefixes ($, @) and raw quotes.
auto skip_script_literal(const std::string& text, size_t pos) -> size_t
{
    bool verbatim = false;
    bool interpolated = false;
    while(pos < text.size() && (text[pos] == '$' || text[pos] == '@'))
    {
        verbatim = verbatim || text[pos] == '@';
        interpolated = interpolated || text[pos] == '$';
        ++pos;
    }
    if(pos >= text.size())
    {
        return pos;
    }
    if(text[pos] == '\'')
    {
        ++pos;
        while(pos < text.size() && text[pos] != '\'')
        {
            pos += text[pos] == '\\' ? 2 : 1;
        }
        return pos + 1;
    }
    const size_t quotes = count_quotes_at(text, pos);
    if(quotes >= 3)
    {
        const size_t close = text.find(std::string(quotes, '"'), pos + quotes);
        return close == std::string::npos ? text.size() : close + quotes;
    }
    ++pos;
    while(pos < text.size())
    {
        const char c = text[pos];
        if(c == '\\' && !verbatim)
        {
            pos += 2;
        }
        else if(c == '"' && verbatim && pos + 1 < text.size() && text[pos + 1] == '"')
        {
            pos += 2;
        }
        else if(c == '"')
        {
            return pos + 1;
        }
        else if(interpolated && c == '{' && pos + 1 < text.size() && text[pos + 1] == '{')
        {
            pos += 2;
        }
        else if(interpolated && c == '{')
        {
            pos = skip_interpolation_hole(text, pos + 1);
        }
        else
        {
            ++pos;
        }
    }
    return pos;
}

/// @p text with its comments removed and its string and character literals emptied, so that braces and words in
/// them do not count.
auto strip_script_source(const std::string& text) -> std::string
{
    std::string out;
    out.reserve(text.size());
    size_t pos = 0;
    while(pos < text.size())
    {
        const char c = text[pos];
        const bool after_word = pos > 0 && is_script_word_char(text[pos - 1]);
        if(text.compare(pos, 2, "//") == 0)
        {
            pos = std::min(text.find('\n', pos), text.size());
        }
        else if(text.compare(pos, 2, "/*") == 0)
        {
            const size_t close = text.find("*/", pos + 2);
            pos = close == std::string::npos ? text.size() : close + 2;
        }
        else if(c == '"' || c == '\'' ||
                (!after_word && (c == '$' || c == '@') && pos + 1 < text.size() &&
                 (text[pos + 1] == '"' || text[pos + 1] == '$' || text[pos + 1] == '@')))
        {
            pos = skip_script_literal(text, pos);
            out += "\"\"";
        }
        else
        {
            out += c;
            ++pos;
        }
    }
    return out;
}

auto script_word_at(const std::string& text, size_t pos) -> hpp::string_view
{
    size_t end = pos;
    while(end < text.size() && is_script_word_char(text[end]))
    {
        ++end;
    }
    return hpp::string_view(text).substr(pos, end - pos);
}

auto skip_script_space(const std::string& text, size_t pos) -> size_t
{
    while(pos < text.size() && std::isspace(static_cast<unsigned char>(text[pos])) != 0)
    {
        ++pos;
    }
    return pos;
}

/// The metadata arity suffix ("`2") of a type name that ends at @p pos, empty for a type that is not generic.
auto script_generic_arity_at(const std::string& text, size_t pos) -> std::string
{
    pos = skip_script_space(text, pos);
    if(pos >= text.size() || text[pos] != '<')
    {
        return {};
    }
    int depth = 0;
    int parameters = 1;
    for(; pos < text.size(); ++pos)
    {
        depth += text[pos] == '<' ? 1 : text[pos] == '>' ? -1 : 0;
        parameters += depth == 1 && text[pos] == ',' ? 1 : 0;
        if(depth == 0)
        {
            break;
        }
    }
    return "`" + std::to_string(parameters);
}

/// The name of the method whose parameter list opens at @p paren: the word before it, past generic parameters.
auto script_method_name_before(const std::string& text, size_t paren) -> std::string
{
    size_t end = paren;
    while(end > 0 && std::isspace(static_cast<unsigned char>(text[end - 1])) != 0)
    {
        --end;
    }
    if(end > 0 && text[end - 1] == '>')
    {
        int depth = 0;
        do
        {
            --end;
            depth += text[end] == '>' ? 1 : text[end] == '<' ? -1 : 0;
        } while(end > 0 && depth > 0);
        while(end > 0 && std::isspace(static_cast<unsigned char>(text[end - 1])) != 0)
        {
            --end;
        }
    }
    size_t start = end;
    while(start > 0 && is_script_word_char(text[start - 1]))
    {
        --start;
    }
    return text.substr(start, end - start);
}

/**
 * Every [MethodImpl(MethodImplOptions.InternalCall)] extern in the C# @p source, named as the weaver looks it up:
 * "Namespace.Outer/Inner::method", with "`N" after a generic type's name.
 */
auto find_script_internal_calls(const std::string& source) -> script_extern_scan
{
    struct scope
    {
        bool is_type = false;
        std::string name;
        int depth = 0;
    };

    const std::string text = strip_script_source(source);
    script_extern_scan scan;
    std::vector<scope> scopes;
    std::string file_namespace;
    scope pending;
    int depth = 0;
    size_t member_start = 0;

    const auto qualified = [&](const std::string& method)
    {
        std::string ns = file_namespace;
        std::string types;
        for(const auto& s : scopes)
        {
            std::string& part = s.is_type ? types : ns;
            part += (part.empty() ? "" : s.is_type ? "/" : ".") + s.name;
        }
        return (ns.empty() ? "" : ns + ".") + types + "::" + method;
    };

    for(size_t pos = 0; pos < text.size(); ++pos)
    {
        const char c = text[pos];
        if(is_script_word_char(c) && (pos == 0 || !is_script_word_char(text[pos - 1])))
        {
            const hpp::string_view word = script_word_at(text, pos);
            size_t next = pos + word.size();
            if(word == "namespace")
            {
                const size_t start = skip_script_space(text, next);
                size_t end = start;
                while(end < text.size() && (is_script_word_char(text[end]) || text[end] == '.'))
                {
                    ++end;
                }
                const std::string name = text.substr(start, end - start);
                const size_t after = skip_script_space(text, end);
                if(after < text.size() && text[after] == ';')
                {
                    file_namespace = name;
                }
                else
                {
                    pending = {false, name};
                }
                next = end;
            }
            else if(word == "class" || word == "struct" || word == "interface" || word == "record")
            {
                size_t start = skip_script_space(text, next);
                hpp::string_view name = script_word_at(text, start);
                if(word == "record" && (name == "class" || name == "struct"))
                {
                    start = skip_script_space(text, start + name.size());
                    name = script_word_at(text, start);
                }
                if(!name.empty())
                {
                    pending = {true, std::string(name) + script_generic_arity_at(text, start + name.size())};
                    next = start + name.size();
                }
            }
            else if(word == "extern")
            {
                const size_t paren = text.find('(', next);
                const bool internal_call =
                    text.substr(member_start, pos - member_start).find("InternalCall") != std::string::npos;
                if(paren != std::string::npos && internal_call)
                {
                    scan.names.push_back(qualified(script_method_name_before(text, paren)));
                }
            }
            pos = next - 1;
            continue;
        }
        if(c == '{')
        {
            ++depth;
            if(!pending.name.empty())
            {
                pending.depth = depth;
                scopes.push_back(std::move(pending));
                pending = {};
            }
            member_start = pos + 1;
        }
        else if(c == '}')
        {
            if(!scopes.empty() && scopes.back().depth == depth)
            {
                scopes.pop_back();
            }
            --depth;
            member_start = pos + 1;
        }
        else if(c == ';')
        {
            pending = {};
            member_start = pos + 1;
        }
    }
    scan.balanced = depth == 0 && scopes.empty();
    return scan;
}

auto engine_scripts_folder() -> fs::path
{
#ifdef ENGINE_DATA_DIR
    return fs::path(ENGINE_DATA_DIR).lexically_normal() / "data" / "scripts";
#else
    return {};
#endif
}

void test_scan_names_calls_as_the_weaver()
{
    std::printf("test_scan_names_calls_as_the_weaver\n");
    const std::string source = R"cs(
using System.Runtime.CompilerServices;
namespace Unravel.Probe
{
    // extern void internal_in_a_comment();
    public class Outer
    {
        private const string Text = "class Fake { [MethodImpl(MethodImplOptions.InternalCall)] extern void x(); }";
        private string Interpolated => $"{(Text.Length > 0 ? "}" : "{")} {{";
        private string Verbatim = @"a ""quoted"" } brace";
        private char Brace = '{';

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_outer(int value);

        public struct Inner
        {
            [MethodImpl(MethodImplOptions.InternalCall)] internal static extern Range<float> internal_inner();
        }

        [DllImport("native")]
        private static extern void not_an_internal_call();
    }

    public class Generic<TValue, TOther> where TValue : class
    {
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern TValue internal_generic<T>(Entity id);
    }
}
)cs";
    const script_extern_scan scan = find_script_internal_calls(source);
    const std::vector<std::string> expected = {
        "Unravel.Probe.Outer::internal_outer",
        "Unravel.Probe.Outer/Inner::internal_inner",
        "Unravel.Probe.Generic`2::internal_generic",
    };
    check(scan.balanced, "the scan closes every brace it opened");
    check(scan.names == expected,
          "the scan finds the three internal calls, named Namespace.Outer/Inner::method with generic arity, and "
          "skips comments, strings and DllImport externs");
}

void test_scan_reads_file_scoped_namespaces()
{
    std::printf("test_scan_reads_file_scoped_namespaces\n");
    const std::string source = R"cs(
namespace Unravel.Flat;
public static class Calls
{
    [MethodImpl(MethodImplOptions.InternalCall)] private static extern void internal_flat();
}
)cs";
    const script_extern_scan scan = find_script_internal_calls(source);
    check(scan.names == std::vector<std::string>{"Unravel.Flat.Calls::internal_flat"},
          "a file-scoped namespace names the calls of every type in the file");
}

void test_every_engine_internal_call_is_registered()
{
    std::printf("test_every_engine_internal_call_is_registered\n");
    const fs::path folder = engine_scripts_folder();
    require(!folder.empty() && fs::is_directory(folder), "ENGINE_DATA_DIR names the engine's script folder");

    register_script_bindings();

    const std::string known_call = "Unravel.Core.TransformComponent::internal_m2n_get_position_global";
    size_t declared = 0;
    bool found_known_call = false;
    std::error_code err;
    for(fs::recursive_directory_iterator it(folder, err), end; it != end; it.increment(err))
    {
        if(it->path().extension() != ".cs")
        {
            continue;
        }
        const std::string file = "engine_data/data/scripts/" + it->path().lexically_relative(folder).generic_string();
        const script_extern_scan scan = find_script_internal_calls(read_script_source(it->path()));
        check(scan.balanced, file + " scans to balanced braces, so its calls are named by the right types");
        for(const auto& name : scan.names)
        {
            ++declared;
            found_known_call = found_known_call || name == known_call;
            check(clr::find_internal_call(name) != nullptr,
                  name + " (declared in " + file + ") is registered: a script that calls it would throw "
                         "MissingMethodException");
        }
    }
    std::printf("  %zu internal calls declared\n", declared);
    check(found_known_call, "the scan names TransformComponent's position call as the engine registers it");
}

} // namespace

void run_script_bindings_suite(rtti::context& /*ctx*/)
{
    RUN_CASE(test_scan_names_calls_as_the_weaver());
    RUN_CASE(test_scan_reads_file_scoped_namespaces());
    RUN_CASE(test_every_engine_internal_call_is_registered());
}

REGISTER_TEST_SUITE("script bindings", run_script_bindings_suite)
