/*
 * Validation suite for asset_compiler::get_declared_script_types, which reads the types a C# source declares outside
 * any other type from its text. Duplicating a script asks it whether a copy would define a type a second time.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "script source types"
 */

#include "../tests.h"

#include <asset_compiler/script_source_types.h>

#include <string>
#include <vector>

using namespace unravel::test;

namespace
{

void check_declared_types(const std::string& source, const std::vector<std::string>& expected, const std::string& what)
{
    std::string found;
    const auto types = unravel::asset_compiler::get_declared_script_types(source);
    for(const auto& type : types)
    {
        found += (found.empty() ? "" : ", ") + type;
    }
    check(types == expected, what + " (found: " + found + ")");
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

void run_script_source_types_suite(rtti::context& /*ctx*/)
{
    RUN_CASE(test_kinds_of_types());
    RUN_CASE(test_scopes());
    RUN_CASE(test_text_that_is_no_code());
}

} // namespace

REGISTER_TEST_SUITE("script source types", run_script_source_types_suite)
