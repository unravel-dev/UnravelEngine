/*
 * Validation suite for what the editor reads from C# sources without compiling them: the types a source declares outside
 * any other type (asset_compiler::get_declared_script_types), which duplicating a script and the content packages ask
 * for, and the names a failed build did not find (asset_compiler::missing_script_names), which a package's script check
 * and the build's hint about editor scripts look up.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "script source types"
 */

#include "../tests.h"

#include <asset_compiler/script_missing_names.h>
#include <asset_compiler/script_source_types.h>
#include <filesystem/filesystem.h>
#include <uuid/generate_uuid.h>

#include <fstream>
#include <string>
#include <vector>

using namespace unravel;
using namespace unravel::test;
using namespace unravel::asset_compiler;

namespace
{

using name_reader = std::string (*)(const declared_script_type&);

/// Checks what `read` gives for each type the source declares.
void check_types(const std::string& source, const std::vector<std::string>& expected, const std::string& what, name_reader read)
{
    std::string found;
    std::vector<std::string> names;
    for(const auto& type : get_declared_script_types(source))
    {
        names.push_back(read(type));
        found += (found.empty() ? "" : ", ") + names.back();
    }
    check(names == expected, what + " (found: " + found + ")");
}

void check_declared_types(const std::string& source, const std::vector<std::string>& expected, const std::string& what)
{
    check_types(source, expected, what, [](const auto& type) { return type.name; });
}

/// Checks the names .NET gives the types, each followed by " partial" when it is.
void check_full_names(const std::string& source, const std::vector<std::string>& expected, const std::string& what)
{
    check_types(source, expected, what, [](const auto& type) { return type.full_name + (type.is_partial ? " partial" : ""); });
}

void test_kinds_of_types()
{
    check_declared_types("public class Mover : ScriptComponent { }", {"Mover"}, "a class");
    check_declared_types("struct A { }\ninterface IB { }\nenum C { X }\nrecord D(int X);\nrecord struct E(int X);\nrecord class F;",
                         {"A", "IB", "C", "D", "E", "F"},
                         "every kind of type");
    check_declared_types("public delegate Dictionary<string, int> Changed<T>(T value);", {"Changed"}, "a delegate");
    check_declared_types("class Pool<T> where T : class, new() { }\nclass Bag<T> where T : struct where U : class { }",
                         {"Pool", "Bag"},
                         "constraints name no type");
    check_declared_types("using System;\n[assembly: Foo]\n", {}, "a file without types");
}

void test_scopes()
{
    check_declared_types("namespace Game.Ui;\nclass Menu { class Row { } enum State { A } }", {"Menu"}, "nested types stay out");
    check_declared_types("namespace Game\n{\n  namespace Ui { class Menu { } }\n  class Hud { void F() { } }\n}\nclass Last { }",
                         {"Menu", "Hud", "Last"},
                         "types of namespace blocks and after them");
    check_declared_types("partial class Mover { }\npartial class Mover { }", {"Mover"}, "a name counts once");
}

void test_full_names()
{
    check_full_names("class A { }\nnamespace Game { namespace Ui.Menus { class B { } }\n enum C { X } }\nstruct D { }",
                     {"A", "Game.Ui.Menus.B", "Game.C", "D"},
                     "types of nested namespace blocks");
    check_full_names("using System;\nnamespace Game.Ui;\nclass A { }\nrecord B(int X);", {"Game.Ui.A", "Game.Ui.B"}, "a namespace of the file");
    check_full_names("namespace G;\nclass Pool { }\nclass Pool<T> { }\nclass Pool<TKey, [Tag(1, 2)] TValue> : Base<int, int> { }",
                     {"G.Pool", "G.Pool`1", "G.Pool`2"},
                     "types of one name with other type parameters");
    check_full_names("delegate Map<A, B> Changed<T>(T value);\ndelegate (int x, List<int> y) Split<A, B>(A a);\ndelegate void Done();",
                     {"Changed`1", "Split`2", "Done"},
                     "delegates");
    check_full_names("public partial class A { }\nclass B { }\n[Tag] partial record struct C(int X);\nstruct D { }",
                     {"A partial", "B", "C partial", "D"},
                     "partial types");
    check_full_names("file class A { }\nfile static partial class B { }\nrecord C(string file, int partial);\nclass D { }",
                     {"C", "D"},
                     "types of the file alone stay out");
    check_full_names("\xEF\xBB\xBFnamespace Game;\nclass A { }", {"Game.A"}, "a namespace after a byte order mark");
}

void test_text_that_is_no_code()
{
    check_declared_types("// class A { }\n/* class B { */\n#region class C {\nclass D { }", {"D"}, "comments and directives");
    check_declared_types("class A { string s = \"} class B { \\\" \"; char c = '}'; char q = '\\''; }\nclass C { }",
                         {"A", "C"},
                         "strings and characters");
    check_declared_types("class A { string s = @\"} \"\" \\\"; string t = $@\"}\"; }\nclass C { }", {"A", "C"}, "verbatim strings");
    check_declared_types("class A { string s = \"\"\"\n} \" class B {\n\"\"\"; }\nclass C { }", {"A", "C"}, "raw strings");
    check_declared_types("class A { string s = \"\"; }\nclass C { }", {"A", "C"}, "empty strings");
    check_declared_types("class A { string s = \"open\n}\nclass C { }", {"A", "C"}, "a string that is not closed ends at its line");
}

/// The missing names of a build whose compiler points at each place of `source` a '^' marks; the marks are no part of it.
auto read_missing_names(const std::string& marked_source, const std::string& code = "CS0246", bool has_byte_order_mark = false)
    -> missing_script_names
{
    std::string source;
    std::vector<script_compilation_entry> errors;
    fs::error_code ec;
    const auto file = fs::temp_directory_path(ec) / ("unravel-missing-names-" + hpp::to_string(generate_uuid()) + ".cs");
    int line = 1;
    int column = 1;
    for(const char value : marked_source)
    {
        if(value == '^')
        {
            errors.push_back({.file = file.string(), .line = line, .column = column, .code = code});
            continue;
        }
        source += value;
        // The compiler counts UTF-16 units, without a byte order mark: the bytes that go on a character add none, and a lead byte of four adds two.
        const auto byte = static_cast<unsigned char>(value);
        column += (byte & 0xC0) == 0x80 ? 0 : byte >= 0xF0 ? 2 : 1;
        if(value == '\n')
        {
            ++line;
            column = 1;
        }
    }
    std::ofstream(file, std::ios::binary) << (has_byte_order_mark ? "\xEF\xBB\xBF" : "") << source;
    missing_script_names names(errors);
    fs::remove(file, ec);
    return names;
}

/// The missing name that stands for the one type `declaration` declares.
auto find_name(const missing_script_names& missing, const std::string& declaration) -> std::string
{
    return missing.find_name_of(get_declared_script_types(declaration).front());
}

void test_missing_names()
{
    const auto plain = read_missing_names("namespace Game { class A { ^Enemy enemy; } }");
    check(find_name(plain, "namespace Game { class Enemy { } }") == "Enemy", "a type of the script's own namespace");
    check(find_name(plain, "class Enemy { }") == "Enemy", "a type outside any namespace");
    check(find_name(plain, "namespace Other { class Enemy { } }").empty(), "a type of a namespace the script does not write");
    check(find_name(plain, "namespace Game { class Enem { } }").empty() && find_name(plain, "namespace Game { class A { } }").empty(),
          "a type of another name");
    const auto used = read_missing_names("using ^Kit.Ui;\nclass A { ^Button button; }");
    check(find_name(used, "namespace Kit.Ui { class Button { } }") == "Button", "a type of a namespace of a using line");
    const auto namespace_alone = read_missing_names("using ^Kit.Ui;\nclass A { Button button; }");
    check(find_name(namespace_alone, "namespace Kit.Ui { class Button { } }") == "Button",
          "a type the script names while the compiler reports the using line alone");
    check(find_name(namespace_alone, "namespace Kit.Ui { class Slider { } }").empty(), "a type of that namespace it does not name");
    check(namespace_alone.is_namespace_missing(get_declared_script_types("namespace Kit.Ui { class Slider { } }").front()) &&
              !namespace_alone.is_namespace_missing(get_declared_script_types("namespace Kit { class Slider { } }").front()),
          "the namespace of the using line is missing");
    const auto qualified = read_missing_names("class A { ^Kit.Ui.Button button; void F() { Kit.^Tools.Pick(); } }", "CS0234");
    check(find_name(qualified, "namespace Kit.Ui { class Button { } }") == "Kit.Ui.Button", "a full name");
    check(find_name(qualified, "namespace Kit { class Tools { } }") == "Kit.Tools", "a full name before a member");
    check(find_name(qualified, "namespace Kit.Ui { class Tools { } }").empty(), "a full name of another namespace");
    const auto attribute = read_missing_names("[^Marked] class A { ^Pool<int> pool; }");
    check(find_name(attribute, "class MarkedAttribute : System.Attribute { }") == "Marked", "an attribute without its suffix");
    check(find_name(attribute, "class Pool<T> { }") == "Pool", "a generic type");
    const auto wide = read_missing_names("class A { /* \xC3\xA9 \xF0\x9F\x98\x80 */ ^Enemy enemy; }");
    check(find_name(wide, "class Enemy { }") == "Enemy", "a name after characters of several bytes");
    const auto marked = read_missing_names("using ^Kit.Ui;\nclass A { Button button; }", "CS0246", true);
    check(find_name(marked, "namespace Kit.Ui { class Button { } }") == "Button", "a name on the first line of a file with a byte order mark");
    const auto other_error = read_missing_names("class A { ^Enemy enemy; }", "CS1002");
    check(find_name(other_error, "class Enemy { }").empty(), "another error names nothing that is missing");
}

void run_script_source_types_suite(rtti::context& /*ctx*/)
{
    RUN_CASE(test_kinds_of_types());
    RUN_CASE(test_scopes());
    RUN_CASE(test_full_names());
    RUN_CASE(test_text_that_is_no_code());
    RUN_CASE(test_missing_names());
}

} // namespace

REGISTER_TEST_SUITE("script source types", run_script_source_types_suite)
