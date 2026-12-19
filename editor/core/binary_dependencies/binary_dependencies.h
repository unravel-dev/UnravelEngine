#pragma once

#include <filesystem/filesystem.h>

#include <string>
#include <vector>

/// Which libraries of its own folder an executable loads: the ones a build ships beside it.
namespace unravel::binary_dependencies
{

/**
 * @brief The libraries `executable` loads from its own folder, as full paths: on Windows the ones
 * find_pe_local_libraries follows, elsewhere the ones ldd lists in that folder.
 *
 * Throws when the scan fails, since a build shipped without its libraries would not start.
 */
auto find_local_libraries(const fs::path& executable) -> std::vector<std::string>;

/**
 * @brief The libraries of its own folder a Windows executable loads, as full paths: the ones its import tables
 * name, the ones their tables name, and so on, each once. A name matches a file of the folder whatever its case,
 * as on Windows; a name with no file there (a system library, an API set) is not followed.
 *
 * Reads the files themselves, so it runs on any platform. Throws when the executable, or a library of the folder
 * it loads, cannot be read as a PE image.
 */
auto find_pe_local_libraries(const fs::path& executable) -> std::vector<std::string>;

/// ldd's listing of an executable's libraries parsed: the ones in `folder`, one full path each.
auto parse_ldd_output(const std::string& output, const fs::path& folder) -> std::vector<std::string>;

} // namespace unravel::binary_dependencies
