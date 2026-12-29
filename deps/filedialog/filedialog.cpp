#include "filedialog.h"
#include "backend/backend.h"

namespace native
{
namespace
{

/// Dialogs start at the caller's path, else at `last_path`, what was picked last.
backend::file_request make_request(const std::string& title,
                                   const std::string& default_path,
                                   const std::string& last_path,
                                   const std::vector<std::string>& filters = {},
                                   const std::string& filter_desc = {})
{
    return {title, !default_path.empty() ? default_path : last_path, filters, filter_desc};
}

/// Hands a picked path to the caller and keeps it for the next dialog. False when nothing was picked.
bool take_path(const std::string& picked, std::string& out_path, std::string& last_path)
{
    if(picked.empty())
    {
        return false;
    }
    out_path = picked;
    last_path = picked;
    return true;
}

std::string get_fallback_title(icon_type i_type)
{
    switch(i_type)
    {
        case icon_type::info:
            return "Info.";
        case icon_type::warning:
            return "Warning!";
        case icon_type::error:
            return "Error!";
        case icon_type::question:
            return "Question?";
    }
    return "Info.";
}

}

bool open_file_dialog(std::string& out_path,
                      const std::vector<std::string>& filters,
                      const std::string& filter_desc,
                      const std::string& title,
                      const std::string& default_path)
{
    static std::string last_path;
    const auto picked = backend::open_files(make_request(title, default_path, last_path, filters, filter_desc), false);
    return !picked.empty() && take_path(picked.front(), out_path, last_path);
}

bool open_files_dialog(std::vector<std::string>& out_paths,
                       const std::vector<std::string>& filters,
                       const std::string& filter_desc,
                       const std::string& title,
                       const std::string& default_path)
{
    static std::string last_path;
    const auto picked = backend::open_files(make_request(title, default_path, last_path, filters, filter_desc), true);
    if(picked.empty())
    {
        return false;
    }
    out_paths = picked;
    last_path = picked.back();
    return true;
}

bool pick_folder_dialog(std::string& out_path, const std::string& title, const std::string& default_path)
{
    static std::string last_path;
    return take_path(backend::pick_folder(make_request(title, default_path, last_path)), out_path, last_path);
}

bool save_file_dialog(std::string& out_path,
                      const std::vector<std::string>& filters,
                      const std::string& filter_desc,
                      const std::string& title,
                      const std::string& default_path)
{
    static std::string last_path;
    return take_path(backend::save_file(make_request(title, default_path, last_path, filters, filter_desc)),
                     out_path,
                     last_path);
}

action_type message_box(const std::string& message, dialog_type d_type, icon_type i_type, const std::string& title)
{
    return backend::message_box(message, d_type, i_type, !title.empty() ? title : get_fallback_title(i_type));
}

}
