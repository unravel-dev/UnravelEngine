#pragma once
#include "../filedialog.h"

#include <string>
#include <vector>

/// What shows the dialogs of filedialog.h: backend/ospp.cpp or backend/tfd.cpp, as FILEDIALOG_BACKEND chooses. They
/// block until the user answered.
namespace native
{
namespace backend
{

struct file_request
{
    std::string title;
    /// The folder or the file the dialog starts at. The system chooses when it is empty.
    std::string start_path;
    /// Patterns as "*.png", all of one choice named filter_desc.
    std::vector<std::string> filters;
    std::string filter_desc;
};

/// The files picked, none when the dialog was closed or could not be shown.
std::vector<std::string> open_files(const file_request& request, bool allow_many);

/// The file to save to, empty when the dialog was closed or could not be shown.
std::string save_file(const file_request& request);

/// The folder picked, empty when the dialog was closed or could not be shown.
std::string pick_folder(const file_request& request);

/// Return and Escape press the last button, the one that does nothing.
action_type message_box(const std::string& message, dialog_type d_type, icon_type i_type, const std::string& title);

}
}
