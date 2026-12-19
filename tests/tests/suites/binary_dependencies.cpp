/*
 * Validation suite for the scan of the libraries an executable loads from its own folder
 * (editor/core/binary_dependencies), which decides the libraries a desktop deploy ships beside the player.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "binary dependencies"
 *
 * A library the scan misses is left out of the build, which then does not start; a scan that fails stops the
 * deploy. This pins:
 *   - the names a PE image imports, from its import table and then its delay-load table, in 64-bit and 32-bit
 *     images, with delay-load descriptors that give image addresses and older ones that give virtual addresses;
 *   - files that are no PE image read as such: an empty file, text, a DOS stub alone, an image cut short
 *     anywhere, tables that point outside the file, a missing file;
 *   - the walk through a folder: libraries followed through the libraries they import, each once, whatever case
 *     their names are written in, a cycle and a name back to the executable, names with no file there passed
 *     over, a library nothing imports left out;
 *   - a scan that fails throws: a missing executable, one that is no PE image, an imported library that is none;
 *   - ldd's listing parsed: only the libraries beside the executable;
 *   - the runtime libraries beside the runner, when they are there: real images whose imports match what the
 *     linker's own dump lists, and the runner's player, whose scan holds every library of its folder it imports.
 * Everything else lives in a temp folder.
 */

#include "../tests.h"

#include <binary_dependencies/binary_dependencies.h>
#include <binary_dependencies/pe_imports.h>
#include <filesystem/filesystem.h>
#include <string_utils/utils.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

using namespace unravel::test;

namespace
{
namespace binary_dependencies = unravel::binary_dependencies;

/// Where the test images' one section lies in the loaded image, and where the file holds it.
constexpr std::uint32_t SECTION_ADDRESS = 0x1000;
constexpr std::size_t HEADERS_SIZE = 0x200;
/// An image address no section of a test image holds.
constexpr std::uint32_t OUTSIDE_ADDRESS = 0x9000;
constexpr std::uint64_t IMAGE_BASE = 0x140000000;
constexpr std::uint32_t PE32_IMAGE_BASE = 0x400000;

/// The PE layout the test images are written in: the DOS stub's pointer to the PE headers, the COFF header, the
/// optional header and its data directories, then the one section header.
constexpr std::size_t PE_OFFSET_FIELD = 0x3C;
constexpr std::size_t PE_OFFSET = 0x80;
constexpr std::uint32_t PE_SIGNATURE = 0x00004550;
constexpr std::size_t COFF_HEADER = PE_OFFSET + 4;
constexpr std::size_t COFF_SECTION_COUNT_OFFSET = 2;
constexpr std::size_t COFF_OPTIONAL_SIZE_OFFSET = 16;
constexpr std::size_t OPTIONAL_HEADER = COFF_HEADER + 20;
constexpr std::uint16_t PE32_MAGIC = 0x10B;
constexpr std::uint16_t PE32_PLUS_MAGIC = 0x20B;
constexpr std::size_t PE32_IMAGE_BASE_OFFSET = 28;
constexpr std::size_t PE32_PLUS_IMAGE_BASE_OFFSET = 24;
constexpr std::size_t PE32_DIRECTORIES_OFFSET = 96;
constexpr std::size_t PE32_PLUS_DIRECTORIES_OFFSET = 112;
constexpr std::uint32_t DIRECTORY_COUNT = 16;
constexpr std::size_t DATA_DIRECTORY_SIZE = 8;
constexpr std::uint32_t IMPORT_DIRECTORY = 1;
constexpr std::uint32_t DELAY_IMPORT_DIRECTORY = 13;
constexpr std::size_t SECTION_VIRTUAL_SIZE_OFFSET = 8;
constexpr std::size_t SECTION_ADDRESS_OFFSET = 12;
constexpr std::size_t SECTION_RAW_SIZE_OFFSET = 16;
constexpr std::size_t SECTION_RAW_POINTER_OFFSET = 20;

/// An import descriptor and a delay-load descriptor, and where each keeps its library's name.
constexpr std::size_t IMPORT_DESCRIPTOR_SIZE = 20;
constexpr std::size_t IMPORT_NAME_OFFSET = 12;
constexpr std::size_t DELAY_DESCRIPTOR_SIZE = 32;
constexpr std::size_t DELAY_NAME_OFFSET = 4;
/// A delay-load descriptor's attribute that says its addresses are image addresses.
constexpr std::uint32_t DELAY_RVA_ATTRIBUTE = 1;

using bytes = std::vector<std::uint8_t>;
using names = std::vector<std::string>;

template<typename T>
void write_at(bytes& out, std::size_t offset, T value)
{
    for(std::size_t index = 0; index < sizeof(T); ++index)
    {
        out[offset + index] = std::uint8_t(std::uint64_t(value) >> (8 * index));
    }
}

auto get_temp_folder() -> fs::path
{
    return temp_path("unravel-tests-binary-dependencies");
}

/// What a test image is made of.
struct image_spec
{
    names imports;
    names delay_imports;
    /// A 32-bit image (PE32); otherwise a 64-bit one (PE32+).
    bool is_pe32{};
    /// Delay-load descriptors that give virtual addresses, as older linkers wrote them.
    bool has_virtual_delay_addresses{};
};

/// Where the data directory `index` of a test image lies in its file.
auto get_directory_offset(bool is_pe32, std::uint32_t index) -> std::size_t
{
    return OPTIONAL_HEADER + (is_pe32 ? PE32_DIRECTORIES_OFFSET : PE32_PLUS_DIRECTORIES_OFFSET) +
           index * DATA_DIRECTORY_SIZE;
}

/// Where the delay-load descriptors start in a test image's section: after the import descriptors and the empty
/// one that ends them.
auto get_delay_table_offset(const image_spec& spec) -> std::size_t
{
    return (spec.imports.size() + 1) * IMPORT_DESCRIPTOR_SIZE;
}

/// The one section of a test image: the import descriptors, the delay-load descriptors, then the names.
auto make_section(const image_spec& spec, std::uint64_t image_base) -> bytes
{
    const auto delay_table = get_delay_table_offset(spec);
    auto name_offset = delay_table + (spec.delay_imports.size() + 1) * DELAY_DESCRIPTOR_SIZE;
    std::size_t size = name_offset;
    for(const auto& name : spec.imports)
    {
        size += name.size() + 1;
    }
    for(const auto& name : spec.delay_imports)
    {
        size += name.size() + 1;
    }
    bytes section(size, 0);
    const auto write_name = [&](const std::string& name) -> std::uint32_t
    {
        std::copy(name.begin(), name.end(), section.begin() + std::ptrdiff_t(name_offset));
        const auto address = SECTION_ADDRESS + std::uint32_t(name_offset);
        name_offset += name.size() + 1;
        return address;
    };
    for(std::size_t index = 0; index < spec.imports.size(); ++index)
    {
        write_at(section, index * IMPORT_DESCRIPTOR_SIZE + IMPORT_NAME_OFFSET, write_name(spec.imports[index]));
    }
    for(std::size_t index = 0; index < spec.delay_imports.size(); ++index)
    {
        const auto descriptor = delay_table + index * DELAY_DESCRIPTOR_SIZE;
        const auto address = write_name(spec.delay_imports[index]);
        write_at(section, descriptor, spec.has_virtual_delay_addresses ? std::uint32_t(0) : DELAY_RVA_ATTRIBUTE);
        write_at(section,
                 descriptor + DELAY_NAME_OFFSET,
                 spec.has_virtual_delay_addresses ? std::uint32_t(image_base + address) : address);
    }
    return section;
}

/// A PE image of `spec`: headers, then one section that holds its import tables.
auto make_image(const image_spec& spec) -> bytes
{
    const std::uint64_t image_base = spec.is_pe32 ? PE32_IMAGE_BASE : IMAGE_BASE;
    const auto section = make_section(spec, image_base);
    const auto delay_table = get_delay_table_offset(spec);
    bytes file(HEADERS_SIZE, 0);
    file[0] = 'M';
    file[1] = 'Z';
    write_at(file, PE_OFFSET_FIELD, std::uint32_t(PE_OFFSET));
    write_at(file, PE_OFFSET, PE_SIGNATURE);
    write_at(file, COFF_HEADER, std::uint16_t(spec.is_pe32 ? 0x14C : 0x8664));
    write_at(file, COFF_HEADER + COFF_SECTION_COUNT_OFFSET, std::uint16_t(1));
    const auto directories = get_directory_offset(spec.is_pe32, 0);
    const auto section_header = directories + DIRECTORY_COUNT * DATA_DIRECTORY_SIZE;
    write_at(file, COFF_HEADER + COFF_OPTIONAL_SIZE_OFFSET, std::uint16_t(section_header - OPTIONAL_HEADER));
    write_at(file, OPTIONAL_HEADER, spec.is_pe32 ? PE32_MAGIC : PE32_PLUS_MAGIC);
    if(spec.is_pe32)
    {
        write_at(file, OPTIONAL_HEADER + PE32_IMAGE_BASE_OFFSET, std::uint32_t(image_base));
    }
    else
    {
        write_at(file, OPTIONAL_HEADER + PE32_PLUS_IMAGE_BASE_OFFSET, image_base);
    }
    write_at(file, directories - sizeof(std::uint32_t), DIRECTORY_COUNT);
    const auto write_directory = [&](std::uint32_t index, std::size_t offset, std::size_t size)
    {
        write_at(file, get_directory_offset(spec.is_pe32, index), SECTION_ADDRESS + std::uint32_t(offset));
        write_at(file, get_directory_offset(spec.is_pe32, index) + sizeof(std::uint32_t), std::uint32_t(size));
    };
    if(!spec.imports.empty())
    {
        write_directory(IMPORT_DIRECTORY, 0, delay_table);
    }
    if(!spec.delay_imports.empty())
    {
        write_directory(DELAY_IMPORT_DIRECTORY, delay_table, (spec.delay_imports.size() + 1) * DELAY_DESCRIPTOR_SIZE);
    }
    write_at(file, section_header + SECTION_VIRTUAL_SIZE_OFFSET, std::uint32_t(section.size()));
    write_at(file, section_header + SECTION_ADDRESS_OFFSET, SECTION_ADDRESS);
    write_at(file, section_header + SECTION_RAW_SIZE_OFFSET, std::uint32_t(section.size()));
    write_at(file, section_header + SECTION_RAW_POINTER_OFFSET, std::uint32_t(HEADERS_SIZE));
    file.insert(file.end(), section.begin(), section.end());
    return file;
}

void write_file(const fs::path& file, const bytes& content)
{
    fs::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(content.data()), std::streamsize(content.size()));
}

void write_text(const fs::path& file, const std::string& text)
{
    write_file(file, bytes(text.begin(), text.end()));
}

auto read_imports(const bytes& image) -> hpp::optional<names>
{
    return binary_dependencies::read_pe_imports(hpp::span<const std::uint8_t>(image.data(), image.size()));
}

auto sorted(std::vector<std::string> list) -> std::vector<std::string>
{
    std::sort(list.begin(), list.end());
    return list;
}

/// The file names of `files` in lower case, sorted.
auto get_lower_file_names(const std::vector<std::string>& files) -> std::vector<std::string>
{
    std::vector<std::string> file_names;
    for(const auto& file : files)
    {
        file_names.push_back(string_utils::to_lower(fs::path(file).filename().string()));
    }
    return sorted(file_names);
}

auto is_scan_thrown(const fs::path& executable) -> bool
{
    try
    {
        binary_dependencies::find_pe_local_libraries(executable);
    }
    catch(const std::exception&)
    {
        return true;
    }
    return false;
}

void test_imports()
{
    std::printf("test_imports\n");
    const names imports{"KERNEL32.dll", "game.dll", "api-ms-win-crt-runtime-l1-1-0.dll"};
    const names delay_imports{"late.dll"};
    const names all{"KERNEL32.dll", "game.dll", "api-ms-win-crt-runtime-l1-1-0.dll", "late.dll"};
    check(read_imports(make_image({imports, delay_imports})) == all,
          "a 64-bit image gives its imports, then its delay-load imports, as it writes them");
    check(read_imports(make_image({imports, delay_imports, true})) == all, "a 32-bit image reads the same");
    check(read_imports(make_image({imports, delay_imports, true, true})) == all,
          "delay-load descriptors that give virtual addresses read the same");
    check(read_imports(make_image({{}, delay_imports})) == delay_imports, "an image may delay-load all it imports");
    check(read_imports(make_image({})) == names{}, "an image that imports nothing gives no names");
}

void test_other_files(const fs::path& root)
{
    std::printf("test_other_files\n");
    check(!read_imports({}), "no bytes are no image");
    check(!read_imports({'h', 'e', 'l', 'l', 'o'}), "text is no image");
    auto stub = make_image({});
    stub.resize(PE_OFFSET);
    check(!read_imports(stub), "a DOS stub without PE headers is no image");
    auto other = make_image({});
    write_at(other, OPTIONAL_HEADER, std::uint16_t(0x107));
    check(!read_imports(other), "an optional header of another kind is no image");

    const auto image = make_image({{"KERNEL32.dll", "game.dll"}, {"late.dll"}});
    bool is_any_cut_read = false;
    for(std::size_t size = 0; size < image.size(); ++size)
    {
        is_any_cut_read |=
            binary_dependencies::read_pe_imports(hpp::span<const std::uint8_t>(image.data(), size)).has_value();
    }
    check(!is_any_cut_read, "an image cut short anywhere is no image");

    auto outside = make_image({{"game.dll"}});
    write_at(outside, get_directory_offset(false, IMPORT_DIRECTORY), OUTSIDE_ADDRESS);
    check(!read_imports(outside), "an import table outside the file fails");
    auto unnamed = make_image({{"game.dll"}});
    // The first import descriptor starts the section.
    write_at(unnamed, HEADERS_SIZE + IMPORT_NAME_OFFSET, OUTSIDE_ADDRESS);
    check(!read_imports(unnamed), "a library name outside the file fails");

    write_file(root / "game.dll", image);
    check(binary_dependencies::read_pe_imports(root / "game.dll") == names{"KERNEL32.dll", "game.dll", "late.dll"},
          "a file reads as its bytes do");
    check(!binary_dependencies::read_pe_imports(root / "missing.dll"), "a missing file is no image");
}

void test_folder_walk(const fs::path& root)
{
    std::printf("test_folder_walk\n");
    write_file(root / "player.exe",
               make_image({{"KERNEL32.dll", "GAME.DLL", "api-ms-win-crt-runtime-l1-1-0.dll"}, {"late.dll"}}));
    write_file(root / "game.dll", make_image({{"helper.dll", "player.exe", "KERNEL32.dll"}}));
    write_file(root / "helper.dll", make_image({{"Game.dll"}}));
    write_file(root / "late.dll", make_image({}));
    write_file(root / "unused.dll", make_image({}));
    write_text(root / "notes.txt", "not imported, not an image");
    const auto found = binary_dependencies::find_pe_local_libraries(root / "player.exe");
    check(sorted(found) == sorted({(root / "game.dll").string(), (root / "helper.dll").string(), (root / "late.dll").string()}),
          "the libraries of the folder the executable reaches, each once and whatever the case of their names");
    check(binary_dependencies::find_pe_local_libraries(root / "late.dll").empty(),
          "a library that imports nothing has no libraries");
}

void test_scan_failures(const fs::path& root)
{
    std::printf("test_scan_failures\n");
    std::string listing_error;
    try
    {
        binary_dependencies::find_pe_local_libraries(root / "no_such_folder" / "player.exe");
    }
    catch(const std::exception& e)
    {
        listing_error = e.what();
    }
    check(listing_error.find("cannot be listed") != std::string::npos,
          "a folder that cannot be listed fails the scan, so no build ships without its libraries");
    write_text(root / "text.exe", "not an image");
    check(is_scan_thrown(root / "no_such_player.exe"), "a missing executable fails the scan");
    check(is_scan_thrown(root / "text.exe"), "an executable that is no image fails the scan");
    write_file(root / "player.exe", make_image({{"broken.dll"}}));
    write_text(root / "broken.dll", "not an image");
    check(is_scan_thrown(root / "player.exe"), "an imported library that is no image fails the scan");
    write_file(root / "player.exe", make_image({{"KERNEL32.dll"}}));
    check(!is_scan_thrown(root / "player.exe"), "a file of the folder nothing imports is not read");
}

void test_ldd_output(const fs::path& root)
{
    std::printf("test_ldd_output\n");
    write_text(root / "libgame.so", "library");
    const std::string output = "\tlinux-vdso.so.1 (0x00007ffd)\n"
                               "\tlibgame.so => " + (root / "libgame.so").string() + " (0x00007f00)\n"
                               "\tlibc.so.6 => /lib/x86_64-linux-gnu/libc.so.6 (0x00007f01)\n";
    check(binary_dependencies::parse_ldd_output(output, root) == names{(root / "libgame.so").string()},
          "only the libraries beside the executable are listed");
}

/// The runtime libraries beside the runner and the runner's player: real images.
void test_real_libraries()
{
    std::printf("test_real_libraries\n");
    const auto concurrency_runtime = fs::resolve_protocol("binary:/concrt140.dll");
    fs::error_code ec;
    if(!fs::exists(concurrency_runtime, ec))
    {
        skip("There are no runtime libraries beside the runner.");
    }
    // What the linker's dump (dumpbin /dependents) lists for the runtime's library, sorted.
    const names expected_imports{"kernel32.dll", "msvcp140.dll", "vcruntime140.dll", "vcruntime140_1.dll"};
    const auto imports =
        get_lower_file_names(binary_dependencies::read_pe_imports(concurrency_runtime).value_or(names{}));
    check(std::includes(imports.begin(), imports.end(), expected_imports.begin(), expected_imports.end()),
          "the concurrency runtime imports the C++ runtime and the system's kernel");
    check(get_lower_file_names(binary_dependencies::find_pe_local_libraries(concurrency_runtime)) ==
              names{"msvcp140.dll", "vcruntime140.dll", "vcruntime140_1.dll"},
          "the concurrency runtime loads the C++ runtime beside it, through the C++ runtime's own imports");

    const auto player = fs::resolve_protocol("binary:/unravel-player.exe");
    if(!fs::exists(player, ec))
    {
        skip("There is no player beside the runner.");
    }
    const auto player_imports = binary_dependencies::read_pe_imports(player);
    const auto found = get_lower_file_names(binary_dependencies::find_pe_local_libraries(player));
    bool has_every_import = player_imports.has_value();
    for(const auto& import : player_imports.value_or(names{}))
    {
        const auto name = string_utils::to_lower(import);
        if(fs::exists(player.parent_path() / name, ec))
        {
            has_every_import &= std::find(found.begin(), found.end(), name) != found.end();
        }
    }
    check(has_every_import, "the player's scan holds every library of its folder the player imports");
}

void run_binary_dependencies_suite(rtti::context& /*ctx*/)
{
    const auto temp = get_temp_folder();
    fs::error_code ec;
    fs::remove_all(temp, ec);
    RUN_CASE(test_imports());
    RUN_CASE(test_other_files(temp / "other"));
    RUN_CASE(test_folder_walk(temp / "walk"));
    RUN_CASE(test_scan_failures(temp / "failures"));
    RUN_CASE(test_ldd_output(temp / "ldd"));
    RUN_CASE(test_real_libraries());
    fs::remove_all(temp, ec);
}

} // namespace

REGISTER_TEST_SUITE("binary dependencies", run_binary_dependencies_suite)
