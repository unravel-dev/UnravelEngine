/*
 * The compile gate (editor/core/asset_compiler/compile_gate.h), which keeps the compiles of one compiled file from
 * running together:
 *   - a request compiles, and so does the next once the first is done;
 *   - a request that arrives while the file compiles starts nothing, and the running compile compiles once more
 *     for all of them, so the file ends up with the settings of the last request and not with those the first
 *     compile started with;
 *   - other files compile meanwhile;
 *   - a compile that ends by an exception lets its file go;
 *   - a waiting request (run_waiting) compiles a free file at once, and waits for a running compile of the file to
 *     end before it compiles, so the file holds the source as it was when the request began;
 *   - two spellings of one file share its place in the gate.
 */

#include "../tests.h"

#include <asset_compiler/compile_gate.h>

#include <atomic>
#include <chrono>
#include <stdexcept>
#include <string>
#include <thread>

using namespace unravel::test;
using namespace std::chrono_literals;

namespace
{
using unravel::asset_compiler::compile_gate;

void test_requests_one_after_another()
{
    compile_gate gate;
    int runs = 0;
    const auto compile = [&runs]
    {
        ++runs;
    };
    check(gate.run("wall.png.asset", compile) && runs == 1, "a request compiles the file");
    check(gate.run("wall.png.asset", compile) && runs == 2, "and the next request compiles it again once the first is done");
}

/// A compile that holds its file on its first run until it is let finish.
struct held_compile
{
    /// What a compile reads when it starts: the source or settings the compile is for.
    std::atomic<int> input{1};
    /// What the last compile to finish wrote from the input it read.
    std::atomic<int> compiled{0};
    std::atomic<int> runs{0};
    std::atomic<bool> is_first_running{false};
    std::atomic<bool> may_first_finish{false};
    std::thread first;

    ~held_compile()
    {
        finish();
    }

    void operator()()
    {
        const int read = input.load();
        if(++runs == 1)
        {
            is_first_running = true;
            while(!may_first_finish.load())
            {
                std::this_thread::sleep_for(1ms);
            }
        }
        compiled = read;
    }

    /// Starts the first compile of `file` on a thread of its own and returns once it runs.
    void start(compile_gate& gate, const std::string& file)
    {
        first = std::thread(
            [this, &gate, file]
            {
                gate.run(file, *this);
            });
        require(wait_until(
                    [this]
                    {
                        return is_first_running.load();
                    },
                    5s,
                    "the first compile starts"),
                "the first compile runs");
    }

    /// Lets the first compile end and waits for it.
    void finish()
    {
        may_first_finish = true;
        if(first.joinable())
        {
            first.join();
        }
    }
};

void test_request_during_a_compile()
{
    compile_gate gate;
    held_compile compile;
    compile.start(gate, "map.png.asset");

    // The settings change while the first compile runs, and each change asks for a compile.
    compile.input = 2;
    const bool did_second_compile = gate.run("map.png.asset", compile);
    compile.input = 3;
    const bool did_third_compile = gate.run("map.png.asset", compile);
    check(!did_second_compile && !did_third_compile && compile.runs.load() == 1, "a request during a compile starts no compile of its own");

    int other_runs = 0;
    check(gate.run("other.png.asset",
                   [&other_runs]
                   {
                       ++other_runs;
                   }) &&
              other_runs == 1,
          "another file compiles meanwhile");

    compile.finish();
    check_eq(std::size_t(compile.runs.load()), 2, "the running compile compiles once more for the requests that came meanwhile");
    check_eq(std::size_t(compile.compiled.load()), 3, "so the file holds the last settings, not those the first compile started with");
    check(gate.run("map.png.asset", compile) && compile.runs.load() == 3, "and the file is free for the next request");
}

void test_compile_that_throws()
{
    compile_gate gate;
    bool is_thrown = false;
    try
    {
        gate.run("broken.png.asset",
                 []
                 {
                     throw std::runtime_error("the compile failed");
                 });
    }
    catch(const std::runtime_error&)
    {
        is_thrown = true;
    }
    int runs = 0;
    check(is_thrown && gate.run("broken.png.asset",
                                [&runs]
                                {
                                    ++runs;
                                }) &&
              runs == 1,
          "a compile that ends by an exception lets its file go, and the next request compiles it");
}

void test_waiting_request_on_a_free_file()
{
    compile_gate gate;
    int runs = 0;
    const auto compile = [&runs]
    {
        ++runs;
    };
    gate.run_waiting("level.spfb.asset", compile);
    check(runs == 1, "a waiting request on a file no compile holds compiles it at once");
    check(gate.run("level.spfb.asset", compile) && runs == 2, "and lets the file go when it is done");
}

void test_waiting_request_during_a_compile()
{
    compile_gate gate;
    held_compile compile;
    compile.start(gate, "level.spfb.asset");

    // The source is saved again while the first compile runs, and the save compiles it before it returns.
    compile.input = 2;
    std::atomic<bool> is_waiting_done{false};
    std::thread waiting(
        [&]
        {
            gate.run_waiting("level.spfb.asset", compile);
            is_waiting_done = true;
        });
    std::this_thread::sleep_for(50ms);
    check(!is_waiting_done.load() && compile.runs.load() == 1, "a waiting request does not compile while the file compiles");

    int other_runs = 0;
    check(gate.run("other.spfb.asset",
                   [&other_runs]
                   {
                       ++other_runs;
                   }) &&
              other_runs == 1,
          "another file compiles meanwhile");

    compile.finish();
    waiting.join();
    check_eq(std::size_t(compile.runs.load()),
             2,
             "the waiting request compiles once the running compile ends, which does not compile again for it");
    check_eq(std::size_t(compile.compiled.load()), 2, "so the file holds the source as it was when the waiting request began");
}

void test_two_spellings_of_one_file()
{
    compile_gate gate;
    held_compile compile;
    compile.start(gate, "project/compiled/map.png.asset");

    check(!gate.run("project\\compiled\\map.png.asset", compile),
          "a request for the file spelled with other separators starts no compile of its own");
    compile.finish();
    check_eq(std::size_t(compile.runs.load()), 2, "the running compile compiles once more for it");
}

void run_compile_gate_suite(rtti::context&)
{
    RUN_CASE(test_requests_one_after_another());
    RUN_CASE(test_request_during_a_compile());
    RUN_CASE(test_compile_that_throws());
    RUN_CASE(test_waiting_request_on_a_free_file());
    RUN_CASE(test_waiting_request_during_a_compile());
    RUN_CASE(test_two_spellings_of_one_file());
}

} // namespace

REGISTER_TEST_SUITE("compile gate", run_compile_gate_suite)
