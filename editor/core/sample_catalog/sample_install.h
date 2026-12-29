#pragma once

#include <filesystem/filesystem.h>

#include <hpp/string_view.hpp>

#include <atomic>
#include <cstdint>
#include <string>

/// Downloading a sample into a folder of the user's: its ZIP archive is fetched, extracted beside the folder and
/// moved into place once it is whole, so a folder with the sample's name always holds all of it.
namespace unravel::sample_catalog
{

/// How far an install is, written by the thread that runs it and read by the one that shows it.
struct install_state
{
    /// The bytes downloaded, or the bytes extracted once there is a total.
    std::atomic<std::uint64_t> done_size{0};
    /// The bytes there are to extract. 0 while it downloads, as GitHub does not say how large an archive is.
    std::atomic<std::uint64_t> total_size{0};
    /// Set by whoever wants the install to end early.
    std::atomic<bool> is_stopping{false};
};

/**
 * @brief The folder a dialog that asks where a sample goes starts in: `last_location`, or "Unravel Projects" in
 * `documents_dir` when there is none, it is gone, or its name holds a character the system dialogs cannot be given.
 *
 * The folder in `documents_dir` need not exist. Empty when neither can be used.
 */
auto get_default_install_location(const fs::path& last_location, const fs::path& documents_dir) -> fs::path;

/**
 * @brief The name of the folder a download makes: the repository's, as a clone has it, or, beside a copy of an older
 * version, the repository's with the version ("UnravelEngine-Sample-2048-v3"). find_sample_copy knows both, the second
 * by the sample's project_guid.
 */
auto get_install_folder_name(hpp::string_view repository, std::uint32_t version, bool has_older_copy) -> std::string;

/// Whether a sample can be installed as `folder`: nothing is there, or an empty folder.
auto is_free_install_folder(const fs::path& folder) -> bool;

/**
 * @brief Extracts a sample's ZIP archive, as GitHub makes them, into `work_dir` and moves the project to `folder`.
 *
 * An archive without a project.cfg is refused. `folder` is never written into: it must be free
 * (is_free_install_folder), and appears with everything in it.
 *
 * @param work_dir A folder on the disk of `folder`; what a failure leaves in it is the caller's to remove.
 * @return Empty when the project is in `folder`, else why not, as a sentence.
 */
auto unpack_sample(const fs::path& archive_path, const fs::path& work_dir, const fs::path& folder, install_state& state)
    -> std::string;

/**
 * @brief Downloads a sample's ZIP archive from `url` and unpacks it as `folder` (unpack_sample).
 *
 * Works in a folder of its own beside `folder` and removes it, also when it fails or is stopped. Blocks the calling
 * thread for as long as the download takes; run it off the frame. It does not throw.
 *
 * @return Empty when the project is in `folder`, else why not, as a sentence.
 */
auto install_sample(const std::string& url, const fs::path& folder, install_state& state) -> std::string;

} // namespace unravel::sample_catalog
