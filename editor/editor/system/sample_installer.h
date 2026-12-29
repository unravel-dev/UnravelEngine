#pragma once

#include <context/context.hpp>
#include <filesystem/filesystem.h>
#include <sample_catalog/sample_install.h>
#include <threadpp/future.hpp>

#include <memory>
#include <string>
#include <unordered_map>

namespace unravel
{
struct sample_info;

/**
 * @brief Downloads samples into folders the user picks and adds them to the recent projects.
 *
 * Every download runs on a thread of its own and goes on while a project is open; a toast says how it ended. Closing
 * the editor stops the ones that still run, and leaves nothing of them on the disk.
 */
class sample_installer
{
public:
    /// Stops the downloads and waits until they removed what they wrote.
    auto deinit(rtti::context& ctx) -> bool;

    /**
     * @brief Starts downloading the sample into a new folder inside `location`, which the settings remember.
     *
     * The folder is named after the sample's repository, with the version when an older copy of the sample is among
     * the recent projects (sample_catalog::get_install_folder_name). A toast says so when that folder is already in
     * use. A sample that is being downloaded goes on.
     */
    void start(rtti::context& ctx, const sample_info& sample, const fs::path& location);
    /// Ends the sample's download, if one runs. It is gone from find() once it cleaned up after itself.
    void cancel(const sample_info& sample);
    /// How far the sample's download is; null when none runs.
    auto find(const sample_info& sample) const -> const sample_catalog::install_state*;

private:
    struct running_install
    {
        std::string title;
        fs::path folder;
        /// Shared with the thread that installs.
        std::shared_ptr<sample_catalog::install_state> state;
        /// Why it failed; empty when the sample is in its folder.
        tpp::shared_future<std::string> outcome;
    };

    void finish(rtti::context& ctx, const std::string& repository);

    /// By the sample's repository.
    std::unordered_map<std::string, running_install> installs_;
    /// Shared with the hand-over of an outcome, which can come after deinit.
    std::shared_ptr<bool> is_closed_ = std::make_shared<bool>(false);
};

} // namespace unravel
