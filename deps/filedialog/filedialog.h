#pragma once
#include <string>
#include <vector>

/// The system's dialogs and message boxes. They block until the user answered. A file dialog returns false when it was
/// closed or could not be shown.
namespace native
{

bool open_file_dialog(std::string& out_path,
                      const std::vector<std::string>& filters,  //{"*.jpg","*.png"}
                      const std::string& filter_desc = "",      //"image files"
                      const std::string& title = "",            //""
                      const std::string& default_path = "");    //""

bool open_files_dialog(std::vector<std::string>& out_paths,
                      const std::vector<std::string>& filters,  //{"*.jpg","*.png"}
                      const std::string& filter_desc = "",      //"image files"
                      const std::string& title = "",            //""
                      const std::string& default_path = "");    //""

bool pick_folder_dialog(std::string& out_path,
                        const std::string& title = "",          //""
                        const std::string& default_path = "");  //""


bool save_file_dialog(std::string& out_path,
                      const std::vector<std::string>& filters,  //{"*.jpg","*.png"}
                      const std::string& filter_desc = "",      //"image files"
                      const std::string& title = "",            //""
                      const std::string& default_path = "");    //""

enum class dialog_type
{
    ok,
    ok_cancel,
    yes_no,
    yes_no_cancel
};

enum class icon_type
{
    info,
    warning,
    error,
    question
};

enum class action_type
{
    no_or_cancel,
    ok_or_yes,
    no_in_yes_no_cancel
};

action_type message_box(const std::string& message,
                 dialog_type d_type,
                 icon_type i_type,
                 const std::string& title = "");

}

