#include "compile_failures.h"

#include <logging/logging.h>
#include <string_utils/utils.h>

#include <memory>

namespace unravel::asset_compiler
{
namespace
{
/// A failed compile can log an error per shader variant or per mesh; the first ones say why.
constexpr std::size_t MAX_RECORDED_ERRORS = 8;

/// An error that passes on a tool's output, such as a shader's, says why in its last lines.
constexpr std::size_t MAX_RECORDED_ERROR_LINES = 12;

/// The innermost recorder of this thread.
thread_local compile_error_recorder* current_compile_error_recorder = nullptr;

/// Adds to the application log, once, the sink that hands every error to the recorder of the thread that logs it.
void add_recorder_sink_once()
{
    static const bool is_added = []()
    {
        auto sink = std::make_shared<spdlog::sinks::callback_sink_st>(
            [](const spdlog::details::log_msg& msg)
            {
                compile_error_recorder::record(hpp::string_view(msg.payload.data(), msg.payload.size()));
            });
        sink->set_level(spdlog::level::err);
        get_mutable_logging_container()->add_sink(sink);
        return true;
    }();
    (void)is_added;
}
} // namespace

compile_error_recorder::compile_error_recorder()
    : previous_(current_compile_error_recorder)
{
    add_recorder_sink_once();
    current_compile_error_recorder = this;
}

compile_error_recorder::~compile_error_recorder()
{
    current_compile_error_recorder = previous_;
}

auto compile_error_recorder::take_errors() -> std::vector<std::string>
{
    return std::move(errors_);
}

void compile_error_recorder::record(hpp::string_view error)
{
    auto* recorder = current_compile_error_recorder;
    if(recorder == nullptr || recorder->errors_.size() >= MAX_RECORDED_ERRORS)
    {
        return;
    }
    auto lines = string_utils::get_last_lines(std::string(error.data(), error.size()), MAX_RECORDED_ERROR_LINES);
    if(!lines.empty())
    {
        recorder->errors_.push_back(std::move(lines));
    }
}

auto compile_failures::begin_compile() -> std::uint64_t
{
    const std::lock_guard<std::mutex> lock(mutex_);
    return ++sequence_;
}

void compile_failures::request(const std::string& key, const std::string& output)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    erase_failure(key, output);
    requests_[output] = ++sequence_;
}

void compile_failures::record_success(const std::string& key, const std::string& output, std::uint64_t compile)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    erase_failure(key, output);
    erase_served_request(output, compile);
}

void compile_failures::record_failure(const std::string& key,
                                      const std::string& output,
                                      std::uint64_t compile,
                                      std::vector<std::string> errors)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    if(is_overtaken(key, output, compile))
    {
        return;
    }
    failures_[key][output] = failure{compile, std::move(errors)};
    erase_served_request(output, compile);
}

void compile_failures::forget(const std::string& key, const std::string& output)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    erase_failure(key, output);
}

void compile_failures::forget_protocol(const std::string& protocol)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    for(auto source = failures_.begin(); source != failures_.end();)
    {
        source = hpp::string_view(source->first).starts_with(protocol) ? failures_.erase(source) : std::next(source);
    }
    forgotten_protocols_[protocol] = ++sequence_;
}

auto compile_failures::get(const std::string& key, std::uint64_t after) const
    -> hpp::optional<std::vector<std::string>>
{
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto source = failures_.find(key);
    if(source == failures_.end())
    {
        return hpp::nullopt;
    }
    hpp::optional<std::vector<std::string>> errors;
    for(const auto& [output, output_failure] : source->second)
    {
        if(output_failure.compile <= after)
        {
            continue;
        }
        if(!errors)
        {
            errors.emplace();
        }
        errors->insert(errors->end(), output_failure.errors.begin(), output_failure.errors.end());
    }
    return errors;
}

auto compile_failures::get_sequence() const -> std::uint64_t
{
    const std::lock_guard<std::mutex> lock(mutex_);
    return sequence_;
}

auto compile_failures::is_overtaken(const std::string& key, const std::string& output, std::uint64_t compile) const
    -> bool
{
    const auto request = requests_.find(output);
    if(request != requests_.end() && request->second > compile)
    {
        return true;
    }
    for(const auto& [protocol, forgotten] : forgotten_protocols_)
    {
        if(forgotten > compile && hpp::string_view(key).starts_with(protocol))
        {
            return true;
        }
    }
    return false;
}

void compile_failures::erase_failure(const std::string& key, const std::string& output)
{
    const auto source = failures_.find(key);
    if(source == failures_.end())
    {
        return;
    }
    source->second.erase(output);
    if(source->second.empty())
    {
        failures_.erase(source);
    }
}

void compile_failures::erase_served_request(const std::string& output, std::uint64_t compile)
{
    const auto request = requests_.find(output);
    if(request != requests_.end() && request->second < compile)
    {
        requests_.erase(request);
    }
}

} // namespace unravel::asset_compiler
