#pragma once

#include "https_get.h"

#include <filesystem/filesystem.h>

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>

namespace unravel::https
{

constexpr std::chrono::seconds DEFAULT_STALL_TIME{30};
constexpr std::uint64_t DEFAULT_MAX_DOWNLOAD_SIZE = std::uint64_t(4) * 1024 * 1024 * 1024;

/// The bounds of one download. Its whole time has none: a large file over a slow line takes as long as it takes.
struct download_limits
{
    /// A download that receives nothing for this long ends.
    std::chrono::seconds stall_time = DEFAULT_STALL_TIME;
    /// A larger file ends the download.
    std::uint64_t max_size = DEFAULT_MAX_DOWNLOAD_SIZE;
};

/// Told the bytes received so far whenever there are more, on a thread of the download's own.
using download_progress = std::function<void(std::uint64_t received_size)>;

/**
 * @brief GETs an https:// address into a file, on the calling thread.
 *
 * The body goes to the disk as it arrives, so its size does not matter to memory. The rest is as in https_get: only
 * https:// addresses, the system's proxies and certificates, no cookies.
 *
 * @param path The file to write. Its folder must exist. A file already there is replaced, and a download that does
 * not complete leaves none.
 * @param on_progress May be empty.
 * @param should_stop Ends the download early when it returns true; may be empty.
 * @return Empty when the whole file arrived, else why not, as a sentence.
 */
auto https_download(const std::string& url,
                    const fs::path& path,
                    const download_limits& limits = {},
                    const download_progress& on_progress = {},
                    const stop_check& should_stop = {}) -> std::string;

} // namespace unravel::https
