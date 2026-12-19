#pragma once

#include <filesystem/filesystem.h>

#include <string>
#include <vector>

/// The libraries a deployed player needs beside it.
namespace unravel::deployment
{

/**
 * @brief The libraries `executable` loads from its own folder, as full paths: the ones
 * binary_dependencies::find_local_libraries finds through its import tables on Windows and ldd elsewhere.
 *
 * A scan is kept for the process until the executable or one of the libraries it found changes size or write
 * time. Throws when the scan fails: shipping a build without its libraries would delete them from the deploy
 * folder.
 */
auto find_dependencies(const fs::path& executable) -> std::vector<std::string>;

} // namespace unravel::deployment
