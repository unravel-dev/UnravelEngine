#pragma once

#include <engine/ui/style_sheet.h>

#include <reflection/reflection.h>
#include <serialization/serialization.h>

namespace unravel
{
SAVE_EXTERN(style_sheet);
LOAD_EXTERN(style_sheet);
REFLECT_EXTERN(style_sheet);

void save_to_file(const std::string& absolute_path, const style_sheet::sptr& obj);
void save_to_file_bin(const std::string& absolute_path, const style_sheet::sptr& obj);
/// Reads the style sheet at @p absolute_path into @p obj; false when the file cannot be read.
auto load_from_file(const std::string& absolute_path, style_sheet::sptr& obj) -> bool;
void load_from_file_bin(const std::string& absolute_path, style_sheet::sptr& obj);

} // namespace unravel
