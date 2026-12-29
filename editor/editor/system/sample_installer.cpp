#include "sample_installer.h"

#include <editor/imgui/integration/imgui_notify.h>
#include <editor/system/project_manager.h>
#include <editor/system/sample_catalog_manager.h>
#include <logging/logging.h>

namespace unravel
{
namespace sample_installer_detail
{

constexpr int INSTALL_TOAST_MILLISECONDS = 8000;

void report_failure(const std::string& title, const std::string& reason)
{
    APPLOG_ERROR("The sample {} was not downloaded. {}", title, reason);
    ImGui::PushNotification(ImGuiToast(ImGuiToastType_Error,
                                       INSTALL_TOAST_MILLISECONDS,
                                       "%s was not downloaded. %s",
                                       title.c_str(),
                                       reason.c_str()));
}

} // namespace sample_installer_detail

auto sample_installer::deinit(rtti::context& ctx) -> bool
{
    *is_closed_ = true;
    for(const auto& [repository, install] : installs_)
    {
        install.state->is_stopping = true;
    }
    for(const auto& [repository, install] : installs_)
    {
        if(!install.outcome.get().empty())
        {
            APPLOG_INFO("The download of the sample {} was stopped as the editor closed.", install.title);
        }
    }
    installs_.clear();
    return true;
}

void sample_installer::start(rtti::context& ctx, const sample_info& sample, const fs::path& location)
{
    if(find(sample) != nullptr)
    {
        return;
    }
    auto& pm = ctx.get_cached<project_manager>();
    auto& projects = pm.get_editor_settings().projects;
    const auto copy = ctx.get_cached<sample_catalog_manager>().find_copy(sample, projects.recent_projects);
    const fs::path folder =
        location / sample_catalog::get_install_folder_name(sample.repository, sample.version, !copy.path.empty());
    if(!sample_catalog::is_free_install_folder(folder))
    {
        sample_installer_detail::report_failure(sample.title,
                                                "The folder " + fs::to_utf8_string(folder) +
                                                    " already exists and is not empty. Pick another location, or open "
                                                    "that folder as a project.");
        return;
    }
    projects.sample_location = location;
    pm.save_editor_settings();
    running_install install;
    install.title = sample.title;
    install.folder = folder;
    install.state = std::make_shared<sample_catalog::install_state>();
    install.outcome = tpp::async(
                          [url = sample.download_url, folder, state = install.state]()
                          {
                              return sample_catalog::install_sample(url, folder, *state);
                          })
                          .share();
    APPLOG_INFO("Downloading the sample {} into {}.", sample.title, fs::to_utf8_string(folder));
    auto outcome = install.outcome;
    installs_.emplace(sample.repository, std::move(install));
    // Last, as an outcome that is already there is handed over at once.
    outcome.then(tpp::this_thread::get_id(),
                 [this, &ctx, repository = sample.repository, is_closed = is_closed_](auto /*outcome*/)
                 {
                     // Once the editor closed, the installer may be gone.
                     if(!*is_closed)
                     {
                         finish(ctx, repository);
                     }
                 });
}

void sample_installer::cancel(const sample_info& sample)
{
    const auto found = installs_.find(sample.repository);
    if(found != installs_.end())
    {
        found->second.state->is_stopping = true;
    }
}

auto sample_installer::find(const sample_info& sample) const -> const sample_catalog::install_state*
{
    const auto found = installs_.find(sample.repository);
    return found != installs_.end() ? found->second.state.get() : nullptr;
}

void sample_installer::finish(rtti::context& ctx, const std::string& repository)
{
    const auto entry = installs_.extract(repository);
    const running_install& install = entry.mapped();
    const std::string& failure = install.outcome.get();
    const std::string folder = fs::to_utf8_string(install.folder);
    if(failure.empty())
    {
        ctx.get_cached<project_manager>().add_recent_project(install.folder);
        APPLOG_INFO("The sample {} is in {}.", install.title, folder);
        ImGui::PushNotification(ImGuiToast(ImGuiToastType_Success,
                                           sample_installer_detail::INSTALL_TOAST_MILLISECONDS,
                                           "%s is ready to open.\n%s",
                                           install.title.c_str(),
                                           folder.c_str()));
        return;
    }
    if(install.state->is_stopping)
    {
        APPLOG_INFO("The download of the sample {} was cancelled.", install.title);
        return;
    }
    sample_installer_detail::report_failure(install.title, failure);
}

} // namespace unravel
