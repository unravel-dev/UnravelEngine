#include "https_download.h"
#include "https_get_platform.h"

namespace unravel::https
{
namespace
{

/// Decides when a running download ends before its last byte, and keeps why.
class download_watch
{
public:
    download_watch(const download_limits& limits, const download_progress& on_progress, const stop_check& should_stop)
        : limits_(limits)
        , on_progress_(on_progress)
        , should_stop_(should_stop)
    {
    }

    /// Takes the size received so far; true ends the download.
    auto should_end_at(std::uint64_t received_size) -> bool
    {
        const auto now = std::chrono::steady_clock::now();
        if(received_size != received_size_)
        {
            received_size_ = received_size;
            last_receive_ = now;
            if(on_progress_)
            {
                on_progress_(received_size);
            }
        }
        if(should_stop_ && should_stop_())
        {
            end_reason_ = "The download was stopped.";
        }
        else if(received_size > limits_.max_size)
        {
            end_reason_ = "The file is larger than " + std::to_string(limits_.max_size) + " bytes.";
        }
        else if(now - last_receive_ >= limits_.stall_time)
        {
            end_reason_ = "Nothing arrived for " + std::to_string(limits_.stall_time.count()) + " seconds.";
        }
        return !end_reason_.empty();
    }

    /// Why the download was ended; empty when it was not.
    auto get_end_reason() const -> const std::string&
    {
        return end_reason_;
    }

private:
    const download_limits& limits_;
    const download_progress& on_progress_;
    const stop_check& should_stop_;
    std::uint64_t received_size_ = 0;
    std::chrono::steady_clock::time_point last_receive_ = std::chrono::steady_clock::now();
    std::string end_reason_;
};

/// The error of a download that ended without one of its own: its last bytes can pass the limit unseen, as the watch
/// is asked only a few times a second.
auto check_downloaded_file(const fs::path& path, download_watch& watch) -> std::string
{
    fs::error_code error;
    const std::uint64_t size = fs::file_size(path, error);
    if(error)
    {
        return "The downloaded file could not be read.";
    }
    watch.should_end_at(size);
    return watch.get_end_reason();
}

} // namespace

auto https_download(const std::string& url,
                    const fs::path& path,
                    const download_limits& limits,
                    const download_progress& on_progress,
                    const stop_check& should_stop) -> std::string
{
    if(!is_https_url(url))
    {
        return "Only https:// addresses are fetched, not " + url + ".";
    }
    download_watch watch(limits, on_progress, should_stop);
    std::string failure = detail::download_over_https(url,
                                                      path,
                                                      limits,
                                                      [&watch](std::uint64_t received_size)
                                                      {
                                                          return watch.should_end_at(received_size);
                                                      });
    if(!watch.get_end_reason().empty())
    {
        failure = watch.get_end_reason();
    }
    if(failure.empty())
    {
        failure = check_downloaded_file(path, watch);
    }
    if(!failure.empty())
    {
        fs::error_code error;
        fs::remove(path, error);
    }
    return failure;
}

} // namespace unravel::https
