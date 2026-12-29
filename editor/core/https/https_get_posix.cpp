#include "https_get_platform.h"

#include <subprocess/subprocess.hpp>

#include <algorithm>
#include <vector>

// There is no HTTPS client in the base system, so the request runs an installed tool: wget, which every Ubuntu
// desktop has, else curl. Both check certificates against the system's store and read the proxy from the
// environment. Each is told to print the body, or to write it to a file, and nothing else, as the output and the errors
// arrive as one stream.
namespace unravel::https::detail
{
namespace
{

/// GNU wget's exit code for a failure without a closer code, and BusyBox wget's for an option it does not know.
constexpr int WGET_GENERIC_ERROR_EXIT_CODE = 1;
/// GNU wget's exit code for an option it cannot parse (older than 1.17 knows no --no-hsts).
constexpr int WGET_PARSE_ERROR_EXIT_CODE = 2;
/// curl's exit code for an option it does not know.
constexpr int CURL_INIT_ERROR_EXIT_CODE = 2;

/// The exit codes for a file that could not be written.
constexpr int WGET_WRITE_ERROR_EXIT_CODE = 3;
constexpr int CURL_WRITE_ERROR_EXIT_CODE = 23;
/// What a tool that writes the body to a file may print: its errors.
constexpr std::size_t MAX_TOOL_MESSAGE_SIZE = 64 * 1024;

/// A tool that can run the request, and the exit codes it ends with when it could not run it at all, such as for an
/// option it does not know: the next tool is tried then. Any other failure is the answer, as a check makes one
/// request.
struct download_tool
{
    std::vector<std::string> arguments;
    std::vector<int> unusable_exit_codes;
    int write_error_exit_code;
};

/// `output` is a file, or "-" for the standard output.
auto make_wget(const std::string& url, const std::string& output, std::chrono::seconds timeout) -> download_tool
{
    return {{"wget",
             "--quiet",
             "--output-document=" + output,
             "--tries=1",
             "--timeout=" + std::to_string(timeout.count()),
             "--max-redirect=" + std::to_string(MAX_REDIRECTS),
             // Nothing is written to the user's home folder.
             "--no-hsts",
             "--no-cookies",
             std::string("--user-agent=") + USER_AGENT,
             url},
            {WGET_GENERIC_ERROR_EXIT_CODE, WGET_PARSE_ERROR_EXIT_CODE},
            WGET_WRITE_ERROR_EXIT_CODE};
}

/// `output` as for make_wget. The timeout covers the connection only: the callers end the rest of the request.
auto make_curl(const std::string& url,
               const std::string& output,
               std::chrono::seconds timeout,
               std::uint64_t max_size) -> download_tool
{
    return {{"curl",
             "--silent",
             "--fail",
             "--location",
             "--output",
             output,
             "--max-redirs",
             std::to_string(MAX_REDIRECTS),
             "--connect-timeout",
             std::to_string(timeout.count()),
             "--max-filesize",
             std::to_string(max_size),
             "--proto",
             "=https",
             "--proto-redir",
             "=https",
             "--user-agent",
             USER_AGENT,
             url},
            {CURL_INIT_ERROR_EXIT_CODE},
            CURL_WRITE_ERROR_EXIT_CODE};
}

auto fail(std::string error) -> https_result
{
    return {hpp::nullopt, std::move(error)};
}

auto is_unusable_exit_code(const download_tool& tool, int exit_code) -> bool
{
    return std::find(tool.unusable_exit_codes.begin(), tool.unusable_exit_codes.end(), exit_code) !=
           tool.unusable_exit_codes.end();
}

/// Runs one tool to its end; the body is what it printed. Nothing when the tool is not installed or could not run the
/// request at all.
auto run_tool(const download_tool& tool, std::size_t max_output_size, const stop_check& should_end)
    -> hpp::optional<https_result>
{
    auto result = subprocess::call(tool.arguments, {}, {}, should_end, max_output_size);
    if(!result.started)
    {
        return hpp::nullopt;
    }
    if(result.is_output_cut)
    {
        return fail("The answer is larger than " + std::to_string(max_output_size) + " bytes.");
    }
    if(result.retcode == 0)
    {
        return https_result{std::move(result.out_output), {}};
    }
    if(is_unusable_exit_code(tool, result.retcode))
    {
        return hpp::nullopt;
    }
    if(result.retcode == tool.write_error_exit_code)
    {
        return fail("The file could not be written. The disk may be full.");
    }
    return fail(tool.arguments.front() + " ended with exit code " + std::to_string(result.retcode) + ".");
}

/// The answer of the first tool that can run the request. The body goes to `output`, as for make_wget.
auto run_first_usable_tool(const std::string& url,
                           const std::string& output,
                           std::chrono::seconds timeout,
                           std::uint64_t max_size,
                           std::size_t max_output_size,
                           const stop_check& should_end) -> https_result
{
    for(const download_tool& tool : {make_wget(url, output, timeout), make_curl(url, output, timeout, max_size)})
    {
        if(should_end())
        {
            return fail("The request was stopped or ran out of time.");
        }
        if(auto result = run_tool(tool, max_output_size, should_end))
        {
            return std::move(*result);
        }
    }
    return fail("Neither wget nor curl is installed and able to run the request.");
}

} // namespace

auto get_over_https(const std::string& url, const https_limits& limits, const stop_check& should_end) -> https_result
{
    return run_first_usable_tool(url, "-", limits.total_time, limits.max_body_size, limits.max_body_size, should_end);
}

auto download_over_https(const std::string& url,
                         const fs::path& path,
                         const download_limits& limits,
                         const download_poll& should_end_at) -> std::string
{
    // The tool writes the file itself, so what it received is what the file holds.
    const stop_check should_end = [&path, &should_end_at]()
    {
        fs::error_code error;
        const std::uint64_t size = fs::file_size(path, error);
        return should_end_at(error ? 0 : size);
    };
    return run_first_usable_tool(url,
                                 fs::to_utf8_string(path),
                                 limits.stall_time,
                                 limits.max_size,
                                 MAX_TOOL_MESSAGE_SIZE,
                                 should_end)
        .error;
}

} // namespace unravel::https::detail
