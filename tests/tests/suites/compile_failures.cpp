/*
 * The record of failed compiles (editor/core/asset_compiler/compile_failures.h), which the Content Browser and the
 * editor's tools read:
 *   - a failed compile is recorded with its errors under its source, and a later compile that succeeds forgets it;
 *   - a compile that a newer request for its file overtook records nothing;
 *   - a file named in another spelling (separators) is the same file: the watcher names compiled files as the file
 *     system lists them, and a save that compiles its file at once (asset_watcher::compile_now) names it from its key.
 */

#include "../tests.h"

#include <asset_compiler/compile_failures.h>

#include <string>
#include <vector>

using namespace unravel::test;

namespace
{
using unravel::asset_compiler::compile_failures;

constexpr const char* k_source = "app:/data/Levels/Village.spfb";
constexpr const char* k_output = "C:/Projects/Valley/compiled/Levels/Village.spfb.asset";
constexpr const char* k_output_other_spelling = "C:\\Projects\\Valley\\compiled\\Levels\\Village.spfb.asset";

void test_failure_then_success()
{
    compile_failures failures;
    check(!failures.get(k_source), "a source that never failed has no failure");

    const auto first = failures.begin_compile();
    failures.record_failure(k_source, k_output, first, {"The source is not a JSON document."});
    const auto errors = failures.get(k_source);
    require(errors.has_value(), "a failed compile is recorded under its source");
    check(errors->size() == 1 && errors->front() == "The source is not a JSON document.", "with the errors it logged");
    check(!failures.get(k_source, first), "a caller asking about later compiles only is not shown it");

    const auto second = failures.begin_compile();
    failures.record_success(k_source, k_output, second);
    check(!failures.get(k_source), "a compile that succeeds forgets the failure");
}

void test_request_overtakes_a_running_compile()
{
    compile_failures failures;
    const auto compile = failures.begin_compile();
    failures.request(k_source, k_output);
    failures.record_failure(k_source, k_output, compile, {"Old settings."});
    check(!failures.get(k_source), "a compile that began before a newer request records nothing");

    const auto next = failures.begin_compile();
    failures.record_failure(k_source, k_output, next, {"New settings."});
    check(failures.get(k_source).has_value(), "the compile asked for after it records");
}

void test_two_spellings_of_one_file()
{
    compile_failures failures;
    const auto first = failures.begin_compile();
    failures.record_failure(k_source, k_output, first, {"Broken."});
    const auto second = failures.begin_compile();
    failures.record_success(k_source, k_output_other_spelling, second);
    check(!failures.get(k_source), "a success under another spelling of the file forgets its failure");

    const auto compile = failures.begin_compile();
    failures.request(k_source, k_output_other_spelling);
    failures.record_failure(k_source, k_output, compile, {"Old settings."});
    check(!failures.get(k_source), "a request under another spelling overtakes the running compile of the file");

    const auto third = failures.begin_compile();
    failures.record_failure(k_source, k_output, third, {"Broken again."});
    failures.forget(k_source, k_output_other_spelling);
    check(!failures.get(k_source), "and forgetting it under another spelling forgets it");
}

void test_forget_protocol()
{
    compile_failures failures;
    const auto compile = failures.begin_compile();
    failures.record_failure(k_source, k_output, compile, {"Broken."});
    failures.record_failure("engine:/data/meshes/cube.emesh", "C:/bin/data/engine/compiled/meshes/cube.emesh.asset",
                            compile, {"Broken."});
    failures.forget_protocol("app:/");
    check(!failures.get(k_source), "closing a project forgets the failures of its sources");
    check(failures.get("engine:/data/meshes/cube.emesh").has_value(), "and keeps those of the other protocols");
}

void run_compile_failures_suite(rtti::context&)
{
    RUN_CASE(test_failure_then_success());
    RUN_CASE(test_request_overtakes_a_running_compile());
    RUN_CASE(test_two_spellings_of_one_file());
    RUN_CASE(test_forget_protocol());
}

} // namespace

REGISTER_TEST_SUITE("compile failures", run_compile_failures_suite)
