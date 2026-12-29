#include "backend.h"
#include "../tfd/tinyfiledialogs.h"

#include <sstream>

namespace native
{
namespace backend
{
namespace
{

/// The start path tinyfiledialogs can be given: it refuses quotes, and the shell it runs its dialogs with reads the
/// other two.
std::string get_start_path(const file_request& request)
{
    return request.start_path.find_first_of("'\"`$") == std::string::npos ? request.start_path : std::string();
}

std::vector<const char*> to_c_strings(const std::vector<std::string>& texts)
{
    std::vector<const char*> c_strings;
    for(const auto& text : texts)
    {
        c_strings.push_back(text.c_str());
    }
    return c_strings;
}

std::string to_string(const char* text)
{
    return text ? std::string(text) : std::string();
}

const char* get_dialog_str(dialog_type d_type)
{
    switch(d_type)
    {
        case dialog_type::ok:
            return "ok";
        case dialog_type::ok_cancel:
            return "okcancel";
        case dialog_type::yes_no:
            return "yesno";
        case dialog_type::yes_no_cancel:
            return "yesnocancel";
    }
    return "ok";
}

const char* get_icon_str(icon_type i_type)
{
    switch(i_type)
    {
        case icon_type::info:
            return "info";
        case icon_type::warning:
            return "warning";
        case icon_type::error:
            return "error";
        case icon_type::question:
            return "question";
    }
    return "info";
}

}

std::vector<std::string> open_files(const file_request& request, bool allow_many)
{
    const auto filters = to_c_strings(request.filters);
    std::istringstream picked(to_string(tinyfd_openFileDialog(request.title.c_str(),
                                                              get_start_path(request).c_str(),
                                                              int(filters.size()),
                                                              filters.data(),
                                                              request.filter_desc.c_str(),
                                                              allow_many ? 1 : 0)));
    std::vector<std::string> paths;
    std::string path;
    while(std::getline(picked, path, allow_many ? '|' : '\0'))
    {
        paths.push_back(path);
    }
    return paths;
}

std::string save_file(const file_request& request)
{
    const auto filters = to_c_strings(request.filters);
    return to_string(tinyfd_saveFileDialog(request.title.c_str(),
                                           get_start_path(request).c_str(),
                                           int(filters.size()),
                                           filters.data(),
                                           request.filter_desc.c_str()));
}

std::string pick_folder(const file_request& request)
{
    return to_string(tinyfd_selectFolderDialog(request.title.c_str(), get_start_path(request).c_str()));
}

action_type message_box(const std::string& message, dialog_type d_type, icon_type i_type, const std::string& title)
{
    const int pressed = tinyfd_messageBox(title.c_str(), message.c_str(), get_dialog_str(d_type), get_icon_str(i_type), 0);
    switch(pressed)
    {
        case 1:
            return action_type::ok_or_yes;
        case 2:
            return action_type::no_in_yes_no_cancel;
        default:
            return action_type::no_or_cancel;
    }
}

}
}
