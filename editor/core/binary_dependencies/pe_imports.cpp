#include "pe_imports.h"

#include <filesystem/mapped_file.h>

#include <cstring>

// The layout read here is the PE/COFF one: a DOS stub points at the PE headers, whose optional header lists the
// data directories, and its section headers tell where in the file each range of image addresses (RVAs) lies. The
// import and delay-load import directories each point at a table of descriptors, one per library, ended by an
// empty one; a descriptor holds the image address of its library's name.
namespace unravel::binary_dependencies
{
namespace
{
/// "MZ".
constexpr std::uint16_t DOS_SIGNATURE = 0x5A4D;
constexpr std::size_t PE_OFFSET_FIELD = 0x3C;
/// "PE\0\0".
constexpr std::uint32_t PE_SIGNATURE = 0x00004550;
constexpr std::size_t COFF_HEADER_SIZE = 20;
constexpr std::size_t COFF_SECTION_COUNT_OFFSET = 2;
constexpr std::size_t COFF_OPTIONAL_SIZE_OFFSET = 16;
constexpr std::uint16_t PE32_MAGIC = 0x10B;
constexpr std::uint16_t PE32_PLUS_MAGIC = 0x20B;

/// Where an optional header keeps the image's preferred base address and its data directories, whose count is the
/// 32-bit field just before them; the two formats differ by the width of the base and of the stack and heap sizes.
struct optional_header_layout
{
    std::size_t image_base{};
    std::size_t directories{};
};
constexpr optional_header_layout PE32_LAYOUT{28, 96};
constexpr optional_header_layout PE32_PLUS_LAYOUT{24, 112};

/// A data directory is an image address and a size; the import directories by their places in the list.
constexpr std::size_t DATA_DIRECTORY_SIZE = 8;
constexpr std::uint32_t IMPORT_DIRECTORY = 1;
constexpr std::uint32_t DELAY_IMPORT_DIRECTORY = 13;

constexpr std::size_t SECTION_HEADER_SIZE = 40;
constexpr std::size_t SECTION_ADDRESS_OFFSET = 12;
constexpr std::size_t SECTION_RAW_SIZE_OFFSET = 16;
constexpr std::size_t SECTION_RAW_POINTER_OFFSET = 20;

/// How a table of import descriptors is laid out.
struct descriptor_table
{
    std::size_t descriptor_size{};
    /// Where a descriptor keeps the address of its library's name.
    std::size_t name_offset{};
    /// Whether a descriptor starts with attributes that say how its addresses count, as a delay-load one does.
    bool has_attributes{};
};
constexpr descriptor_table IMPORT_TABLE{20, 12, false};
constexpr descriptor_table DELAY_IMPORT_TABLE{32, 4, true};
/// Set in a delay-load descriptor's attributes when its addresses are image addresses; older linkers wrote
/// virtual addresses, which count from the image's base.
constexpr std::uint32_t DELAY_RVA_ATTRIBUTE = 1;

/// Bounds-checked reads of an image's bytes; a read outside them marks the reader failed and gives zero.
class image_reader
{
public:
    explicit image_reader(hpp::span<const std::uint8_t> bytes) : bytes_(bytes)
    {
    }

    template<typename T>
    auto read(std::size_t offset) -> T
    {
        T value{};
        if(offset > bytes_.size() || sizeof(T) > bytes_.size() - offset)
        {
            has_failed_ = true;
            return value;
        }
        std::memcpy(&value, bytes_.data() + offset, sizeof(T));
        return value;
    }

    /// The text that starts at `offset` and ends at its zero byte; empty, and failed, when it does not end.
    auto read_text(std::size_t offset) -> std::string
    {
        if(offset >= bytes_.size())
        {
            has_failed_ = true;
            return {};
        }
        const auto* start = bytes_.data() + offset;
        const auto* end = static_cast<const std::uint8_t*>(std::memchr(start, 0, bytes_.size() - offset));
        if(end == nullptr)
        {
            has_failed_ = true;
            return {};
        }
        return {reinterpret_cast<const char*>(start), static_cast<std::size_t>(end - start)};
    }

    auto has_failed() const -> bool
    {
        return has_failed_;
    }

private:
    hpp::span<const std::uint8_t> bytes_;
    bool has_failed_{};
};

/// A range of image addresses, and where the file holds its bytes.
struct image_section
{
    std::uint32_t address{};
    std::uint32_t size{};
    std::uint32_t file_offset{};
};

/// What the headers of a PE image say of its import tables.
struct image_headers
{
    std::uint64_t image_base{};
    /// The image addresses of the import tables; 0 for a table the image does not have.
    std::uint32_t import_table{};
    std::uint32_t delay_import_table{};
    std::vector<image_section> sections;
};

auto read_headers(image_reader& image) -> hpp::optional<image_headers>
{
    if(image.read<std::uint16_t>(0) != DOS_SIGNATURE)
    {
        return {};
    }
    const std::size_t pe = image.read<std::uint32_t>(PE_OFFSET_FIELD);
    if(image.read<std::uint32_t>(pe) != PE_SIGNATURE)
    {
        return {};
    }
    const auto coff = pe + sizeof(std::uint32_t);
    const auto optional = coff + COFF_HEADER_SIZE;
    const auto magic = image.read<std::uint16_t>(optional);
    if(magic != PE32_MAGIC && magic != PE32_PLUS_MAGIC)
    {
        return {};
    }
    const bool is_pe32 = magic == PE32_MAGIC;
    const auto& layout = is_pe32 ? PE32_LAYOUT : PE32_PLUS_LAYOUT;
    image_headers headers;
    headers.image_base = is_pe32 ? image.read<std::uint32_t>(optional + layout.image_base)
                                 : image.read<std::uint64_t>(optional + layout.image_base);
    const auto directory_count = image.read<std::uint32_t>(optional + layout.directories - sizeof(std::uint32_t));
    const auto read_directory = [&](std::uint32_t index) -> std::uint32_t
    {
        return index < directory_count ? image.read<std::uint32_t>(optional + layout.directories + index * DATA_DIRECTORY_SIZE)
                                       : 0;
    };
    headers.import_table = read_directory(IMPORT_DIRECTORY);
    headers.delay_import_table = read_directory(DELAY_IMPORT_DIRECTORY);
    const auto section_headers = optional + image.read<std::uint16_t>(coff + COFF_OPTIONAL_SIZE_OFFSET);
    const auto section_count = image.read<std::uint16_t>(coff + COFF_SECTION_COUNT_OFFSET);
    for(std::size_t index = 0; index < section_count && !image.has_failed(); ++index)
    {
        const auto header = section_headers + index * SECTION_HEADER_SIZE;
        image_section section;
        section.address = image.read<std::uint32_t>(header + SECTION_ADDRESS_OFFSET);
        // The bytes the file holds of the section; an image address past them has none to read.
        section.size = image.read<std::uint32_t>(header + SECTION_RAW_SIZE_OFFSET);
        section.file_offset = image.read<std::uint32_t>(header + SECTION_RAW_POINTER_OFFSET);
        headers.sections.push_back(section);
    }
    if(image.has_failed())
    {
        return {};
    }
    return headers;
}

/// Where the file holds the image address `address`; no value when no section holds it.
auto get_file_offset(const image_headers& headers, std::uint32_t address) -> hpp::optional<std::size_t>
{
    for(const auto& section : headers.sections)
    {
        if(address >= section.address && address - section.address < section.size)
        {
            return std::size_t(section.file_offset) + (address - section.address);
        }
    }
    return {};
}

/// The image address of the name of the library the descriptor at `descriptor` names; 0 for the empty descriptor
/// that ends its table.
auto get_name_address(image_reader& image,
                      const image_headers& headers,
                      std::size_t descriptor,
                      const descriptor_table& table) -> std::uint32_t
{
    const auto name = image.read<std::uint32_t>(descriptor + table.name_offset);
    const bool is_virtual_address =
        table.has_attributes && name != 0 && (image.read<std::uint32_t>(descriptor) & DELAY_RVA_ATTRIBUTE) == 0;
    return is_virtual_address ? std::uint32_t(name - headers.image_base) : name;
}

/// Appends the library names of the descriptor table at the image address `address` to `names`. False when a
/// descriptor or a name lies outside the file.
auto read_table_names(image_reader& image,
                      const image_headers& headers,
                      std::uint32_t address,
                      const descriptor_table& table,
                      std::vector<std::string>& names) -> bool
{
    if(address == 0)
    {
        return true;
    }
    const auto start = get_file_offset(headers, address);
    if(!start)
    {
        return false;
    }
    // A table that never ends runs out of the file, which fails the read.
    for(std::size_t descriptor = *start;; descriptor += table.descriptor_size)
    {
        const auto name = get_name_address(image, headers, descriptor, table);
        if(image.has_failed())
        {
            return false;
        }
        if(name == 0)
        {
            return true;
        }
        const auto name_offset = get_file_offset(headers, name);
        if(!name_offset)
        {
            return false;
        }
        names.push_back(image.read_text(*name_offset));
        if(image.has_failed())
        {
            return false;
        }
    }
}
} // namespace

auto read_pe_imports(hpp::span<const std::uint8_t> bytes) -> hpp::optional<std::vector<std::string>>
{
    image_reader image(bytes);
    const auto headers = read_headers(image);
    if(!headers)
    {
        return {};
    }
    std::vector<std::string> names;
    const bool has_read = read_table_names(image, *headers, headers->import_table, IMPORT_TABLE, names) &&
                          read_table_names(image, *headers, headers->delay_import_table, DELAY_IMPORT_TABLE, names);
    if(!has_read)
    {
        return {};
    }
    return names;
}

auto read_pe_imports(const fs::path& file) -> hpp::optional<std::vector<std::string>>
{
    fs::mapped_file mapped;
    std::string error;
    if(!mapped.open(file, error))
    {
        return {};
    }
    return read_pe_imports(hpp::span<const std::uint8_t>(mapped.data(), std::size_t(mapped.size())));
}

} // namespace unravel::binary_dependencies
