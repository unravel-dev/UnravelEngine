#pragma once

#include <filesystem/filesystem.h>

#include <hpp/optional.hpp>
#include <hpp/span.hpp>

#include <cstdint>
#include <string>
#include <vector>

/// What a Windows executable or library (a PE file) says it loads.
namespace unravel::binary_dependencies
{

/**
 * @brief The names of the libraries a PE image imports: the entries of its import table, then the entries of its
 * delay-load import table, each as the file writes it ("KERNEL32.dll") and in the order the file lists them.
 *
 * Reads 32-bit (PE32) and 64-bit (PE32+) images. Empty for an image that imports nothing; no value for bytes
 * that are no PE image, or whose tables point outside the file.
 */
auto read_pe_imports(hpp::span<const std::uint8_t> bytes) -> hpp::optional<std::vector<std::string>>;

/// read_pe_imports of the file `file`; no value when the file cannot be read.
auto read_pe_imports(const fs::path& file) -> hpp::optional<std::vector<std::string>>;

} // namespace unravel::binary_dependencies
