#pragma once

#include <filesystem/filesystem.h>

#include <functional>
#include <string>

namespace unravel::asset_compiler
{

/// Writes @p path, a file that the compile of @p source_name makes, with @p write, which gets the path to write to. False, with the
/// reason in the log, when that fails.
auto write_output_file(const fs::path& path, const std::string& source_name, const std::function<void(const fs::path&)>& write) -> bool;

} // namespace unravel::asset_compiler
