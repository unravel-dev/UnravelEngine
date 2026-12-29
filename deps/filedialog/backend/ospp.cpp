#include "backend.h"

#include <ospp/file_dialog.h>
#include <ospp/message_box.h>

namespace native
{
namespace backend
{
namespace
{

/// The extension of a pattern: "png" of "*.png".
std::string get_extension(const std::string& pattern)
{
    const std::string prefix = "*.";
    return pattern.compare(0, prefix.size(), prefix) == 0 ? pattern.substr(prefix.size()) : pattern;
}

os::file_dialog::options to_options(const file_request& request)
{
    os::file_dialog::options options;
    options.title = request.title;
    options.location = request.start_path;
    if(!request.filters.empty())
    {
        os::file_dialog::filter filter;
        filter.name = request.filter_desc.empty() ? "Supported files" : request.filter_desc;
        for(const auto& pattern : request.filters)
        {
            const std::string extension = get_extension(pattern);
            if(extension == "*")
            {
                // Every file, which a filter without extensions stands for.
                filter.extensions.clear();
                break;
            }
            filter.extensions.push_back(extension);
        }
        options.filters = {filter, {"All files", {}}};
    }
    return options;
}

/// What was picked. A dialog that could not be shown says so in a message box, as nothing else would tell it from one
/// the user closed.
std::vector<std::string> take_paths(const os::file_dialog::result& result)
{
    if(result.type == os::file_dialog::outcome::failed)
    {
        std::string message = "The system could not show the file dialog.";
#if defined(__linux__)
        message += " It comes from zenity or a desktop portal (xdg-desktop-portal), and one of them has to be installed.";
#endif
        if(!result.error.empty())
        {
            message += "\n\n" + result.error;
        }
        os::message_box::show(os::message_box::kind::error, "File Dialog", message);
    }
    return result.paths;
}

std::string take_path(const os::file_dialog::result& result)
{
    const auto paths = take_paths(result);
    return paths.empty() ? std::string() : paths.front();
}

os::message_box::kind to_kind(icon_type i_type)
{
    switch(i_type)
    {
        case icon_type::error:
            return os::message_box::kind::error;
        case icon_type::warning:
            return os::message_box::kind::warning;
        case icon_type::info:
        case icon_type::question:
            return os::message_box::kind::information;
    }
    return os::message_box::kind::information;
}

os::message_box::button to_button(action_type action, const std::string& text)
{
    os::message_box::button button;
    button.id = int(action);
    button.text = text;
    return button;
}

std::vector<os::message_box::button> get_buttons(dialog_type d_type)
{
    switch(d_type)
    {
        case dialog_type::ok:
            return {to_button(action_type::ok_or_yes, "OK")};
        case dialog_type::ok_cancel:
            return {to_button(action_type::ok_or_yes, "OK"), to_button(action_type::no_or_cancel, "Cancel")};
        case dialog_type::yes_no:
            return {to_button(action_type::ok_or_yes, "Yes"), to_button(action_type::no_or_cancel, "No")};
        case dialog_type::yes_no_cancel:
            return {to_button(action_type::ok_or_yes, "Yes"),
                    to_button(action_type::no_in_yes_no_cancel, "No"),
                    to_button(action_type::no_or_cancel, "Cancel")};
    }
    return {to_button(action_type::ok_or_yes, "OK")};
}

}

std::vector<std::string> open_files(const file_request& request, bool allow_many)
{
    auto options = to_options(request);
    options.allow_many = allow_many;
    return take_paths(os::file_dialog::open_file(options));
}

std::string save_file(const file_request& request)
{
    return take_path(os::file_dialog::save_file(to_options(request)));
}

std::string pick_folder(const file_request& request)
{
    return take_path(os::file_dialog::pick_folder(to_options(request)));
}

action_type message_box(const std::string& message, dialog_type d_type, icon_type i_type, const std::string& title)
{
    auto buttons = get_buttons(d_type);
    buttons.back().is_return_default = true;
    buttons.back().is_escape_default = true;
    const int pressed = os::message_box::ask(to_kind(i_type), title, message, buttons);
    return pressed < 0 ? action_type::no_or_cancel : action_type(pressed);
}

}
}
