/*
 * Validation suite for the command line (engine/core/cmd_line) and the help of a program that runs a service.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "command line"
 *
 * This pins:
 *   - -h and --help are known before the application adds its parameters, print every parameter, read none and
 *     never let the application start;
 *   - the help is no error: nothing goes to the error stream, and the program ends with 0;
 *   - an invalid argument or a missing parameter stops the start as well, but as an error that names it;
 *   - so does an argument that belongs to no parameter, wherever it stands: no other parameter takes it;
 *   - without either, the values given are read and the application can start;
 *   - a real program asked for its help prints the help alone: no log line, and none of its work.
 */

#include "../tests.h"

#include <cmd_line/parser.h>

#include <chrono>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

using namespace unravel::test;

namespace
{

/// A parser over a command line, with the parameters of a small application and what a run of it printed.
struct command_line_run
{
    explicit command_line_run(std::vector<std::string> arguments) : storage(std::move(arguments))
    {
        storage.insert(storage.begin(), "application");
        for(auto& argument : storage)
        {
            pointers.push_back(argument.data());
        }
        parser = std::make_unique<cmd_line::parser>(static_cast<int>(pointers.size()), pointers.data());
        is_help_requested_at_once = parser->is_help_requested();

        parser->set_optional<std::string>("p", "project", "", "Project folder to open.");
        parser->set_optional<bool>("n", "novsync", false, "Disable vsync.");
        parser->set_optional<int>("", "port", 80, "The port to listen on.");
    }

    void run()
    {
        std::ostringstream output_stream;
        std::ostringstream error_stream;
        can_start = parser->run(output_stream, error_stream);
        output = output_stream.str();
        error = error_stream.str();
    }

    std::vector<std::string> storage;
    std::vector<char*> pointers;
    std::unique_ptr<cmd_line::parser> parser;
    bool is_help_requested_at_once{};
    bool can_start{};
    std::string output;
    std::string error;
};

auto contains(const std::string& text, const std::string& part) -> bool
{
    return text.find(part) != std::string::npos;
}

void test_help()
{
    const std::vector<std::vector<std::string>> command_lines = {{"--help"},
                                                                 {"-h"},
                                                                 {"--project", "folder", "--help"},
                                                                 {"-h", "--novsync"},
                                                                 {"--help", "stray"},
                                                                 {"--port=text", "--help"}};
    for(const auto& arguments : command_lines)
    {
        std::string name;
        for(const auto& argument : arguments)
        {
            name += argument + " ";
        }
        command_line_run line(arguments);
        check(line.is_help_requested_at_once, name + "asks for the help before any parameter is added");
        line.run();
        check(!line.can_start, name + "does not let the application start");
        check(line.parser->is_help_requested(), name + "is told apart from an error after the run");
        check_eq(line.error, "", name + "is no error");
        for(const auto* parameter : {"--help", "--project", "--novsync", "--port", "Project folder to open."})
        {
            check(contains(line.output, parameter), name + "prints " + parameter);
        }
        check(line.parser->get<std::string>("project").empty() && !line.parser->get<bool>("novsync") &&
                  line.parser->get<int>("port") == 80,
              name + "reads no parameter");
    }
}

void test_help_turned_off()
{
    command_line_run line({"--help"});
    line.parser->disable_help();
    check(!line.parser->is_help_requested(), "an application without a help is not asked for it");
    line.run();
    check(!contains(line.output, "Available parameters"), "it does not print the help");
    check(contains(line.error, "The argument \"--help\" is not a known parameter."), "the flag is unknown to it");
    check(!contains(line.error, "For more help"), "the error does not point to a help there is not");
}

void test_values()
{
    command_line_run line({"-p", "folder", "--novsync", "--port=8080"});
    check(!line.is_help_requested_at_once, "a command line without the help does not ask for it");
    line.run();
    check(line.can_start, "the application can start");
    check_eq(line.output, "", "a start prints no help");
    check_eq(line.error, "", "a start prints no error");
    check_eq(line.parser->get<std::string>("project"), "folder", "a value after its short name");
    check(line.parser->get<bool>("novsync"), "a switch turns its value around");
    check(line.parser->get<int>("port") == 8080, "a value after an equals sign");

    command_line_run negative({"--port", "-1"});
    negative.run();
    check(negative.can_start && negative.parser->get<int>("port") == -1, "a value may start with a dash");

    command_line_run empty({});
    empty.run();
    check(empty.can_start, "a command line without arguments can start");
    check(empty.parser->get<int>("port") == 80, "a parameter that is not given keeps its default");
}

void test_help_as_a_value()
{
    command_line_run line({"--project=--help"});
    check(!line.is_help_requested_at_once, "a value that reads --help does not ask for the help");
    line.run();
    check(line.can_start, "the application can start");
    check_eq(line.parser->get<std::string>("project"), "--help", "the value is read");
}

void test_invalid_arguments()
{
    command_line_run a_switch({"--novsync=1"});
    a_switch.run();
    check(!a_switch.can_start, "a switch with a value does not let the application start");
    check(!a_switch.parser->is_help_requested(), "an error does not ask for the help");
    check(contains(a_switch.error, "The parameter --novsync has invalid arguments."), "the error names the parameter");
    check(contains(a_switch.error, "--help"), "the error names the help");
    check_eq(a_switch.output, "", "an error does not print the help");

    command_line_run number({"--port", "text"});
    number.run();
    check(!number.can_start, "text for a number does not let the application start");
    check(contains(number.error, "The parameter --port has invalid arguments."),
          "the error names a parameter without a short name");

    command_line_run help({"--help=1"});
    help.run();
    check(!help.can_start, "the help with a value does not let the application start");
    check(contains(help.error, "The parameter --help has invalid arguments."), "it is an error that names the help");
}

void test_unknown_arguments()
{
    // Each command line, and the argument of it that belongs to no parameter.
    const std::vector<std::pair<std::vector<std::string>, std::string>> command_lines = {
        {{"stray"}, "stray"},
        {{"--unknown"}, "--unknown"},
        {{"-x"}, "-x"},
        {{"--unknown=5"}, "--unknown=5"},
        {{"--novsync", "stray"}, "stray"},
        {{"--novsync", "--unknown"}, "--unknown"},
        {{"--project", "folder", "stray"}, "stray"},
        {{"--port=8080", "stray"}, "stray"},
        {{"stray", "--port", "8080"}, "stray"}};
    for(const auto& [arguments, unknown] : command_lines)
    {
        std::string name;
        for(const auto& argument : arguments)
        {
            name += argument + " ";
        }
        command_line_run line(arguments);
        line.run();
        check(!line.can_start, name + "does not let the application start");
        check(!line.parser->is_help_requested(), name + "does not ask for the help");
        check_eq(line.error,
                 "The argument \"" + unknown + "\" is not a known parameter.\nFor more help use --help or -h.\n",
                 name + "names the argument and the help alone");
        check_eq(line.output, "", name + "does not print the help");
    }
}

void test_default_parameter()
{
    command_line_run line({"--novsync", "file"});
    line.parser->set_default<std::string>(false, "The file to open.");
    line.run();
    check(line.can_start, "a parameter without a name takes an argument that no other does");
    check_eq(line.error, "", "it is no error");
    check(line.parser->get<bool>("novsync") && line.parser->get<int>("port") == 80, "the others keep their own");
}

void test_missing_parameter()
{
    command_line_run line({"--novsync"});
    line.parser->set_required<std::string>("o", "output", "The file to write.");
    line.run();
    check(!line.can_start, "a missing parameter does not let the application start");
    check(contains(line.error, "The parameter --output is required."), "the error names the parameter");

    command_line_run help({"--help"});
    help.parser->set_required<std::string>("o", "output", "The file to write.");
    help.run();
    check_eq(help.error, "", "the help does not need the required parameters");
    check(contains(help.output, "(required)"), "the help says which parameters are required");
}

/// The runner is itself a service that adds the engine's parameters and its own, as the editor and the player do.
void test_program_help()
{
    // A runner that ignored --help would run the selected suites, so none is selected.
    const auto program = fs::to_utf8_string(get_tool_path("unravel-tests"));
    for(const auto* flag : {"--help", "-h"})
    {
        const auto result = run_tool({program, "--suite", "no suite has this name", flag}, std::chrono::seconds(60));
        const std::string name = std::string("unravel-tests ") + flag;
        require(result.started, name + " starts");
        check(!result.timed_out, name + " ends by itself");
        check(result.exit_code == 0, name + " ends with 0, not " + std::to_string(result.exit_code));
        check(result.output.rfind("Available parameters:", 0) == 0, name + " prints the help first");
        check(contains(result.output, "--renderer"), name + " prints the engine's parameters");
        check(contains(result.output, "--suite"), name + " prints the runner's parameters");
        for(const auto* noise : {"[Log]", "service::", "suites passed"})
        {
            check(!contains(result.output, noise), name + " prints the help alone, without " + noise);
        }
    }
}

void test_program_unknown_argument()
{
    // A runner that took the argument would run the selected suites, so none is selected.
    const auto program = fs::to_utf8_string(get_tool_path("unravel-tests"));
    for(const auto* argument : {"stray", "--unknown"})
    {
        const auto result =
            run_tool({program, "--suite", "no suite has this name", argument}, std::chrono::seconds(60));
        const std::string name = std::string("unravel-tests ") + argument;
        require(result.started, name + " starts");
        check(!result.timed_out, name + " ends by itself");
        check(result.exit_code != 0, name + " does not end with 0");
        check(contains(result.output, std::string("The argument \"") + argument + "\" is not a known parameter."),
              name + " names the argument");
        check(!contains(result.output, "suites passed"), name + " runs nothing");
    }
}

void run_command_line_suite(rtti::context& /*ctx*/)
{
    RUN_CASE(test_help());
    RUN_CASE(test_help_turned_off());
    RUN_CASE(test_values());
    RUN_CASE(test_help_as_a_value());
    RUN_CASE(test_invalid_arguments());
    RUN_CASE(test_unknown_arguments());
    RUN_CASE(test_default_parameter());
    RUN_CASE(test_missing_parameter());
    RUN_CASE(test_program_help());
    RUN_CASE(test_program_unknown_argument());
}

} // namespace

REGISTER_TEST_SUITE("command line", run_command_line_suite)
