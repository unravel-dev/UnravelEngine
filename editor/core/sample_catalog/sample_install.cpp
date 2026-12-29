#include "sample_install.h"
#include "sample_cache.h"

#include <archive/zip_extract.h>
#include <filesystem/shared_file.h>
#include <https/https_download.h>
#include <uuid/uuid.h>

#include <chrono>
#include <exception>
#include <thread>

namespace unravel::sample_catalog
{
namespace
{

constexpr const char* INSTALL_ARCHIVE_FILE_NAME = "sample.zip";
constexpr const char* INSTALL_PROJECT_DIR_NAME = "project";
/// The folder for samples in the user's documents.
constexpr const char* INSTALL_DEFAULT_LOCATION_NAME = "Unravel Projects";
/// The dialogs are given a folder in quotes, on a command line outside Windows.
constexpr const char* INSTALL_DIALOG_FORBIDDEN_CHARACTERS = "'\"`$";
/// How much of a random id the name of a work folder carries.
constexpr std::size_t INSTALL_WORK_ID_SIZE = 8;
/// How long the move of a project is tried, and the wait between two tries.
constexpr std::chrono::seconds INSTALL_MOVE_TIME{15};
constexpr std::chrono::milliseconds INSTALL_MOVE_INTERVAL{200};

/// A folder beside the one a sample is installed to, on the same disk so that the project moves in one step. Removed
/// with everything in it when this goes.
class install_work_dir
{
public:
    explicit install_work_dir(const fs::path& folder)
        // What a sample holds can lie deeper than the paths Windows takes in the ordinary form.
        : path_(fs::make_extended_length_path(folder))
    {
        path_ += ".download-" + hpp::to_string(generate_uuid()).substr(0, INSTALL_WORK_ID_SIZE);
        fs::error_code error;
        fs::create_directories(folder.parent_path(), error);
        // False when it is there already: one that is not this install's own is never removed.
        is_made_ = fs::create_directory(path_, error);
    }

    ~install_work_dir()
    {
        if(is_made_)
        {
            fs::error_code error;
            fs::remove_all(path_, error);
        }
    }

    install_work_dir(const install_work_dir&) = delete;
    auto operator=(const install_work_dir&) -> install_work_dir& = delete;

    auto is_made() const -> bool
    {
        return is_made_;
    }

    auto get_path() const -> const fs::path&
    {
        return path_;
    }

private:
    fs::path path_;
    bool is_made_ = false;
};

/// Moves the whole project to `folder`. Empty when it is there, else why not.
auto move_into_place(const fs::path& project, const fs::path& folder, const install_state& state) -> std::string
{
    if(!is_free_install_folder(folder))
    {
        return "The folder " + fs::to_utf8_string(folder) + " already exists and is not empty.";
    }
    fs::error_code error;
    // Windows moves no folder over an empty one. This removes nothing but an empty folder.
    fs::remove(folder, error);
    // Windows moves no folder either while a file in it is open, and a virus scanner opens each of the files that were
    // just written.
    const auto give_up_time = std::chrono::steady_clock::now() + INSTALL_MOVE_TIME;
    fs::rename_over(project, fs::make_extended_length_path(folder), error);
    while(error == std::errc::permission_denied && !state.is_stopping && std::chrono::steady_clock::now() < give_up_time)
    {
        std::this_thread::sleep_for(INSTALL_MOVE_INTERVAL);
        fs::rename_over(project, fs::make_extended_length_path(folder), error);
    }
    if(error)
    {
        return "The project could not be moved to " + fs::to_utf8_string(folder) + ". " + error.message() + ".";
    }
    return {};
}

auto download_and_unpack(const std::string& url, const fs::path& folder, install_state& state) -> std::string
{
    const install_work_dir work_dir(folder);
    if(!work_dir.is_made())
    {
        return "Nothing can be written to " + fs::to_utf8_string(folder.parent_path()) + ".";
    }
    const fs::path archive_path = work_dir.get_path() / INSTALL_ARCHIVE_FILE_NAME;
    const std::string failure = https::https_download(url,
                                                      archive_path,
                                                      {},
                                                      [&state](std::uint64_t received_size)
                                                      {
                                                          state.done_size = received_size;
                                                      },
                                                      [&state]()
                                                      {
                                                          return state.is_stopping.load();
                                                      });
    if(!failure.empty())
    {
        return failure;
    }
    return unpack_sample(archive_path, work_dir.get_path(), folder, state);
}

auto can_dialog_start_in(const fs::path& folder) -> bool
{
    return !folder.empty() &&
           fs::to_utf8_string(folder).find_first_of(INSTALL_DIALOG_FORBIDDEN_CHARACTERS) == std::string::npos;
}

} // namespace

auto get_default_install_location(const fs::path& last_location, const fs::path& documents_dir) -> fs::path
{
    fs::error_code error;
    if(can_dialog_start_in(last_location) && fs::is_directory(last_location, error))
    {
        return last_location;
    }
    return can_dialog_start_in(documents_dir) ? documents_dir / INSTALL_DEFAULT_LOCATION_NAME : fs::path{};
}

auto get_install_folder_name(hpp::string_view repository, std::uint32_t version, bool has_older_copy) -> std::string
{
    std::string name(repository);
    if(has_older_copy)
    {
        name += "-v" + std::to_string(version);
    }
    return name;
}

auto is_free_install_folder(const fs::path& folder) -> bool
{
    fs::error_code error;
    if(!fs::exists(folder, error))
    {
        return !error;
    }
    return fs::is_directory(folder, error) && fs::is_empty(folder, error) && !error;
}

auto unpack_sample(const fs::path& archive_path, const fs::path& work_dir, const fs::path& folder, install_state& state)
    -> std::string
{
    archive::zip_extract_options options;
    options.strips_root_folder = true;
    const fs::path project = work_dir / INSTALL_PROJECT_DIR_NAME;
    const std::string failure = archive::extract_zip(archive_path,
                                                     project,
                                                     options,
                                                     [&state](std::uint64_t extracted_size, std::uint64_t total_size)
                                                     {
                                                         // The total tells the reader what the other number counts.
                                                         state.done_size = extracted_size;
                                                         state.total_size = total_size;
                                                     },
                                                     [&state]()
                                                     {
                                                         return state.is_stopping.load();
                                                     });
    if(!failure.empty())
    {
        return failure;
    }
    fs::error_code error;
    if(!fs::is_regular_file(get_copy_project_info_path(project), error))
    {
        return "The archive holds no Unravel project.";
    }
    return move_into_place(project, folder, state);
}

auto install_sample(const std::string& url, const fs::path& folder, install_state& state) -> std::string
{
    // The caller waits for an outcome on another thread: a failure of any kind is one.
    try
    {
        return download_and_unpack(url, folder, state);
    }
    catch(const std::exception& e)
    {
        return std::string("The download failed: ") + e.what();
    }
}

} // namespace unravel::sample_catalog
