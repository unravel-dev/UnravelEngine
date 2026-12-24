#pragma once

#include "filesystem.h"

#include <string>

namespace fs
{
/**
 * @brief Moves a file, or a folder with everything in it, to the trash of the operating system (the Recycle Bin on
 *        Windows), where the user can bring it back from.
 *
 * Nothing is ever deleted for good without the user's word: where the system cannot keep the entry (a folder larger
 * than the Recycle Bin takes, a drive without one), Windows asks the user itself, and elsewhere the call fails and
 * leaves the entry in its place. Supported on Windows, Linux and macOS.
 *
 * @param entry What to move. A relative path is taken from the working directory.
 * @param error Receives the reason of a failure, as a full sentence.
 * @return Whether the entry is gone from its place.
 */
auto move_to_system_trash(const path& entry, std::string& error) -> bool;
} // namespace fs
