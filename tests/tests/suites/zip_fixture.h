#pragma once

#include <bx/hash.h>

#include <cstdint>
#include <string>
#include <vector>

/// Writes the small ZIP archives the suites read, field by field, so a case can also make a broken or hostile one.
namespace unravel::test
{

constexpr std::uint16_t ZIP_STORED = 0;
constexpr std::uint16_t ZIP_DEFLATED = 8;

struct zip_fixture_entry
{
    /// A folder's ends in a slash.
    std::string name;
    /// What the file holds.
    std::string content;
    std::uint16_t method = ZIP_STORED;
    /// The bytes in the archive; the content itself when empty.
    std::string packed{};
    std::uint16_t flags = 0;
    std::uint16_t made_by = 0;
    std::uint32_t external_attributes = 0;
    /// Added to the checksum and to the size the archive states.
    std::uint32_t checksum_error = 0;
    std::int32_t size_error = 0;
};

inline auto calc_zip_checksum(const std::string& content) -> std::uint32_t
{
    bx::HashCrc32 hash;
    hash.begin();
    hash.add(content.data(), std::int32_t(content.size()));
    return hash.end();
}

inline auto make_zip(const std::vector<zip_fixture_entry>& entries) -> std::string
{
    const auto add = [](std::string& out, std::uint32_t value, int byte_count)
    {
        for(int index = 0; index < byte_count; ++index)
        {
            out += static_cast<char>((value >> (8 * index)) & 0xFFu);
        }
    };
    std::string files;
    std::string directory;
    for(const zip_fixture_entry& entry : entries)
    {
        const std::string& packed = entry.packed.empty() ? entry.content : entry.packed;
        // The fields the header of a file and its record in the central directory share.
        std::string shared;
        add(shared, 20, 2);
        add(shared, entry.flags, 2);
        add(shared, entry.method, 2);
        add(shared, 0, 4);
        add(shared, calc_zip_checksum(entry.content) + entry.checksum_error, 4);
        add(shared, std::uint32_t(packed.size()), 4);
        add(shared, std::uint32_t(entry.content.size()) + std::uint32_t(entry.size_error), 4);
        add(shared, std::uint32_t(entry.name.size()), 2);
        add(shared, 0, 2);

        const auto offset = std::uint32_t(files.size());
        add(files, 0x04034b50, 4);
        files += shared + entry.name + packed;

        add(directory, 0x02014b50, 4);
        add(directory, entry.made_by, 2);
        directory += shared;
        add(directory, 0, 2);
        add(directory, 0, 2);
        add(directory, 0, 2);
        add(directory, entry.external_attributes, 4);
        add(directory, offset, 4);
        directory += entry.name;
    }
    std::string archive = files + directory;
    add(archive, 0x06054b50, 4);
    add(archive, 0, 4);
    add(archive, std::uint32_t(entries.size()), 2);
    add(archive, std::uint32_t(entries.size()), 2);
    add(archive, std::uint32_t(directory.size()), 4);
    add(archive, std::uint32_t(files.size()), 4);
    add(archive, 0, 2);
    return archive;
}

} // namespace unravel::test
