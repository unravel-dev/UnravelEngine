#pragma once

#include "filesystem.h"

#include <hpp/string_view.hpp>

namespace fs
{

/**
 * @brief Writes @p contents as the whole of @p file, so that a crash or a power loss at any moment leaves the file
 * that was there or the new one, never a part of either: the file a player keeps (settings, saves) is written here.
 *
 * The bytes go to a temporary file beside @p file (its name and ".tmp"), are flushed to the disk, and that file is
 * renamed over @p file (rename_over). Where the system needs it, the folder is flushed too, so the rename itself is
 * kept. When @p previous is given, the file that was there is first renamed to it: the last good copy survives a new
 * file that later turns out unreadable. A temporary file a crash left behind is overwritten.
 *
 * The folder must exist. On failure @p ec says why and @p file is as it was, or, when only the last rename failed,
 * missing while @p previous holds the copy that was there.
 */
void write_file_atomically(const path& file,
                           hpp::string_view contents,
                           error_code& ec,
                           const path* previous = nullptr);

/// The temporary file write_file_atomically writes @p file through.
auto get_atomic_temporary_path(const path& file) -> path;

} // namespace fs
