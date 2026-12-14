#pragma once
#include <engine/engine_export.h>

#include <base/basetypes.hpp>
#include <cmd_line/parser.h>
#include <context/context.hpp>
#include <threadpp/thread_pool.h>
#include <threadpp/when_all_any.hpp>
#include <memory>

namespace unravel
{

struct threader
{
    threader(cmd_line::parser& parser);

    /// Turns the single-threaded mode on when the command line asks for it (always on in the browser) and starts
    /// the job pool: one worker per performance core, or none in that mode, where tpp::async and then without a
    /// thread id become jobs too.
    auto init(rtti::context& ctx, const cmd_line::parser& parser) -> bool;
    auto deinit(rtti::context& ctx) -> bool;

    /// Runs the main thread's queued calls. In the single-threaded mode it first runs the pool's queued jobs for
    /// part of the frame, since no worker ever takes them.
    void process();

    /// In the single-threaded mode, runs every job still queued, as workers would have taken them by now: called as
    /// the engine shuts down, while the systems the jobs use are still up. Nothing with workers.
    void run_queued_jobs();

    /// Asks the next process() to give the queued jobs a larger share of the frame in the single-threaded mode, for
    /// a load that the frames wait on without waiting themselves. Each request lasts one frame; asked again each
    /// frame while it lasts. Nothing with workers.
    void request_loading_frame();

    /// Null until init.
    std::unique_ptr<tpp::thread_pool> pool{};

private:
    /// Whether tpp::init ran and deinit still has to shut tpp down; tpp counts its inits.
    bool is_tpp_initialized_{false};
    /// Whether request_loading_frame asked since the last process().
    bool is_loading_frame_{false};
};
} // namespace unravel
