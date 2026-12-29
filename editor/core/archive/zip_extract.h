#pragma once

#include <filesystem/filesystem.h>

#include <hpp/string_view.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

namespace unravel::archive
{

constexpr std::uint64_t DEFAULT_MAX_EXTRACTED_SIZE = std::uint64_t(16) * 1024 * 1024 * 1024;
constexpr std::size_t DEFAULT_MAX_ENTRY_COUNT = 500'000;

struct zip_extract_options
{
    /// Leaves out the folder that holds everything in the archive, as GitHub's archives have one. An archive without
    /// such a folder is then refused.
    bool strips_root_folder = false;
    /// An archive that unpacks to more bytes is refused.
    std::uint64_t max_extracted_size = DEFAULT_MAX_EXTRACTED_SIZE;
    /// An archive with more files and folders is refused.
    std::size_t max_entry_count = DEFAULT_MAX_ENTRY_COUNT;
};

/// Told the bytes written so far and the bytes there are in all, on the thread that extracts.
using zip_progress = std::function<void(std::uint64_t extracted_size, std::uint64_t total_size)>;
/// Asked while an archive is extracted, on the thread that extracts; true ends it.
using zip_stop_check = std::function<bool()>;

/// Whether an archive's entry can be extracted under its name (fs::is_portable_relative_path). A folder's name ends in
/// one '/'.
auto is_safe_entry_name(hpp::string_view name) -> bool;

/**
 * @brief Extracts a ZIP archive into a folder, on the calling thread.
 *
 * The whole list of entries is checked before anything is written: an unsafe name (is_safe_entry_name), a link, an
 * encrypted entry, a compression other than deflate, too many or too large files and a disk without the room refuse
 * the archive. Every file's checksum is compared. A file that is already there is never written over: it ends the
 * extraction, and so do two entries of one name.
 *
 * @param folder Made when it is missing. An extraction that fails leaves in it what it wrote so far.
 * @param on_progress May be empty.
 * @param should_stop May be empty.
 * @return Empty when everything was extracted, else why not, as a sentence.
 */
auto extract_zip(const fs::path& archive,
                 const fs::path& folder,
                 const zip_extract_options& options = {},
                 const zip_progress& on_progress = {},
                 const zip_stop_check& should_stop = {}) -> std::string;

} // namespace unravel::archive
