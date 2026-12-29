#pragma once

#include "https_download.h"
#include "https_get.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>

/// The platform's half of https_get and https_download: https_get_windows.cpp or https_get_posix.cpp.
namespace unravel::https::detail
{

/// How often a waiting request asks whether to end.
constexpr std::chrono::milliseconds STOP_POLL_INTERVAL{100};
/// How many redirects a request follows.
constexpr int MAX_REDIRECTS = 5;

/// Told the bytes a download received so far, a few times a second while it runs, by one thread at a time; true ends
/// the download.
using download_poll = std::function<bool(std::uint64_t received_size)>;

/**
 * @brief Runs a GET of `url`, an https:// address, through the platform's client.
 * @param should_end True once the caller asked to stop or the request's time is up.
 */
auto get_over_https(const std::string& url, const https_limits& limits, const stop_check& should_end) -> https_result;

/**
 * @brief Runs a GET of `url`, an https:// address, through the platform's client, and writes the body to `path`.
 *
 * The file is closed when this returns. One that did not arrive whole can be left at `path`.
 *
 * @return Empty when the whole body was written, else why not.
 */
auto download_over_https(const std::string& url,
                         const fs::path& path,
                         const download_limits& limits,
                         const download_poll& should_end_at) -> std::string;

} // namespace unravel::https::detail
