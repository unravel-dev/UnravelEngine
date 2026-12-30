#include "project_libraries.h"
#include "asset_compiler.h"

#include <core/base/platform/config.hpp>
#include <engine/assets/impl/asset_extensions.h>
#include <engine/scripting/ecs/systems/script_system.h>
#include <engine/scripting/script.h>
#include <filesystem/mirror.h>
#include <hpp/string_view.hpp>
#include <logging/logging.h>
#include <string_utils/utils.h>

#include <algorithm>
#include <fstream>
#include <set>
#include <tuple>

namespace unravel::asset_compiler
{
namespace
{
constexpr hpp::string_view PROJECT_ROOT_KEY = "app:/";

/// How much of a library is read: the headers that tell its kind lie at its start.
constexpr std::size_t LIBRARY_HEADER_SIZE = 4096;

/// The start of a library, read by offset. What lies past its end reads as 0.
class library_header
{
public:
    explicit library_header(hpp::string_view bytes) : bytes_(bytes)
    {
    }

    auto read_u16(std::size_t offset) const -> std::uint32_t
    {
        return read_u8(offset) | (read_u8(offset + 1) << 8u);
    }

    auto read_u32(std::size_t offset) const -> std::uint32_t
    {
        return read_u16(offset) | (read_u16(offset + 2) << 16u);
    }

private:
    auto read_u8(std::size_t offset) const -> std::uint32_t
    {
        return offset < bytes_.size() ? std::uint8_t(bytes_[offset]) : 0u;
    }

    hpp::string_view bytes_;
};

/// A Windows library, or a .NET one, which has the same container: the entry of its CLI header tells them apart.
auto read_pe_kind(const library_header& header) -> library_kind
{
    constexpr std::uint32_t PE_SIGNATURE = 0x00004550;
    constexpr std::uint32_t PE32_PLUS = 0x20b;
    constexpr std::uint32_t MACHINE_X64 = 0x8664;
    constexpr std::size_t CLI_HEADER_ENTRY = 14;
    const std::size_t start = header.read_u32(0x3c);
    if(header.read_u32(start) != PE_SIGNATURE)
    {
        return library_kind::unknown;
    }
    const std::size_t optional = start + 24;
    const std::size_t directories = optional + (header.read_u16(optional) == PE32_PLUS ? 112 : 96);
    const bool has_cli_header = header.read_u32(directories - 4) > CLI_HEADER_ENTRY &&
                                header.read_u32(directories + CLI_HEADER_ENTRY * 8) != 0;
    if(has_cli_header)
    {
        return library_kind::dotnet;
    }
    return header.read_u16(start + 4) == MACHINE_X64 ? library_kind::windows : library_kind::unknown;
}

auto read_elf_kind(const library_header& header) -> library_kind
{
    constexpr std::uint32_t MACHINE_X64 = 62;
    constexpr std::uint32_t MACHINE_ARM64 = 183;
    switch(header.read_u16(18))
    {
        case MACHINE_X64:
            return library_kind::linux_desktop;
        case MACHINE_ARM64:
            return library_kind::android;
        default:
            return library_kind::unknown;
    }
}

/// The name scripts find a library by, as file systems that ignore letter case see it.
auto get_library_file_key(const project_library& library) -> std::string
{
    return string_utils::to_lower(library.file.filename().generic_string());
}

/// The library that scripts get under the name of `library`, one of `libraries`, which can be that one: the first by key of
/// those with its kind and name. Editor scripts use the game's libraries too, and get the game's one before their own.
auto find_used_library(const std::vector<project_library>& libraries, const project_library& library) -> const project_library&
{
    const auto name = get_library_file_key(library);
    const auto* used = &library;
    for(const auto& other : libraries)
    {
        const bool is_in_reach = library.is_editor || !other.is_editor;
        if(is_in_reach && other.kind == library.kind && get_library_file_key(other) == name &&
           std::tie(other.is_editor, other.key) < std::tie(used->is_editor, used->key))
        {
            used = &other;
        }
    }
    return *used;
}

/// The libraries directly in `folder`.
auto list_installed_libraries(const fs::path& folder) -> std::vector<fs::path>
{
    std::vector<fs::path> files;
    fs::error_code ec;
    for(const auto& entry : fs::directory_iterator(folder, ec))
    {
        if(entry.is_regular_file(ec) && is_library_key(entry.path().filename().generic_string()))
        {
            files.push_back(entry.path());
        }
    }
    return files;
}

/// Says that the file of a library in a plugin folder could not be written or removed.
void log_failed_install(const fs::path& file, const fs::error_code& ec)
{
    APPLOG_ERROR("The library {} could not be updated: {}. When the editor has it loaded, restart the editor.",
                 file.generic_string(),
                 ec.message());
}

} // namespace

auto read_library_kind(const fs::path& file) -> library_kind
{
    std::string bytes(LIBRARY_HEADER_SIZE, '\0');
    std::ifstream stream(file, std::ios::binary);
    stream.read(bytes.data(), std::streamsize(bytes.size()));
    return detect_library_kind(bytes);
}

auto detect_library_kind(hpp::string_view bytes) -> library_kind
{
    constexpr std::uint32_t ELF_MAGIC = 0x464c457f;
    constexpr std::uint32_t MACH_O_MAGIC = 0xfeedfacf;
    // A library for several processors, stored with the high byte first.
    constexpr std::uint32_t MACH_O_FAT_MAGIC = 0xbebafeca;
    const library_header header(bytes);
    if(header.read_u16(0) == 0x5a4d)
    {
        return read_pe_kind(header);
    }
    switch(header.read_u32(0))
    {
        case ELF_MAGIC:
            return read_elf_kind(header);
        case MACH_O_MAGIC:
        case MACH_O_FAT_MAGIC:
            return library_kind::macos;
        default:
            return library_kind::unknown;
    }
}

auto get_host_library_kind() -> library_kind
{
#if UNRAVEL_PLATFORM_WINDOWS
    return library_kind::windows;
#elif UNRAVEL_PLATFORM_OSX
    return library_kind::macos;
#else
    return library_kind::linux_desktop;
#endif
}

auto get_native_library_kind(target_platform platform) -> library_kind
{
    switch(platform)
    {
        case target_platform::desktop:
            return get_host_library_kind();
        case target_platform::android:
            return library_kind::android;
        case target_platform::web:
            break;
    }
    return library_kind::unknown;
}

auto is_native_library(library_kind kind) -> bool
{
    return kind != library_kind::unknown && kind != library_kind::dotnet;
}

auto get_native_library_name(const std::string& file_name) -> std::string
{
    constexpr hpp::string_view PREFIX = "lib";
    auto name = string_utils::to_lower(file_name);
    const auto dot = name.rfind('.');
    if(dot != std::string::npos && is_library_key(name))
    {
        name.resize(dot);
    }
    return hpp::string_view(name).starts_with(PREFIX) ? name.substr(PREFIX.size()) : name;
}

auto is_library_key(const std::string& key) -> bool
{
    const auto& formats = ex::get_suported_formats<plugin_library>();
    return std::any_of(formats.begin(),
                       formats.end(),
                       [&key](const std::string& format)
                       {
                           return hpp::string_view(key).ends_with(format);
                       });
}

auto list_project_libraries(const fs::path& project_root, const asset_database::database_t& database)
    -> std::vector<project_library>
{
    std::vector<project_library> libraries;
    for(const auto& [uid, meta] : database)
    {
        if(!is_library_key(meta.location) || !hpp::string_view(meta.location).starts_with(PROJECT_ROOT_KEY))
        {
            continue;
        }
        project_library library;
        library.key = meta.location;
        library.uid = uid;
        library.file = project_root / meta.location.substr(PROJECT_ROOT_KEY.size());
        library.kind = read_library_kind(library.file);
        library.is_editor = is_editor_script_key(meta.location);
        libraries.push_back(std::move(library));
    }
    std::sort(libraries.begin(),
              libraries.end(),
              [](const project_library& lhs, const project_library& rhs)
              {
                  return lhs.key < rhs.key;
              });
    return libraries;
}

auto pick_libraries(const std::vector<project_library>& libraries, library_kind kind, bool is_editor) -> std::vector<project_library>
{
    std::vector<project_library> picked;
    for(const auto& library : libraries)
    {
        if(kind != library_kind::unknown && library.kind == kind && library.is_editor == is_editor &&
           &find_used_library(libraries, library) == &library)
        {
            picked.push_back(library);
        }
    }
    return picked;
}

auto list_shadowed_libraries(const std::vector<project_library>& libraries) -> std::vector<shadowed_library>
{
    std::vector<shadowed_library> shadowed;
    for(const auto& library : libraries)
    {
        const auto& used = find_used_library(libraries, library);
        if(library.kind != library_kind::unknown && &used != &library)
        {
            shadowed.push_back({library, used});
        }
    }
    return shadowed;
}

void warn_about_unusable_libraries(const std::vector<project_library>& libraries)
{
    for(const auto& library : libraries)
    {
        if(library.kind == library_kind::unknown)
        {
            APPLOG_WARNING("Scripts cannot use {}. It is neither a .NET library nor a 64-bit native library of a platform "
                           "the engine runs on.",
                           library.key);
        }
    }
    for(const auto& shadowed : list_shadowed_libraries(libraries))
    {
        APPLOG_WARNING("The project has two libraries named {}. Scripts use {}, not {}.",
                       shadowed.library.file.filename().generic_string(),
                       shadowed.used.key,
                       shadowed.library.key);
    }
}

auto get_library_references(const std::vector<project_library>& libraries, bool is_editor) -> std::vector<fs::path>
{
    auto used = pick_libraries(libraries, library_kind::dotnet, false);
    if(is_editor)
    {
        const auto own = pick_libraries(libraries, library_kind::dotnet, true);
        used.insert(used.end(), own.begin(), own.end());
    }
    std::vector<fs::path> references;
    for(const auto& library : used)
    {
        references.push_back(library.file);
    }
    return references;
}

auto install_libraries_into(const std::vector<project_library>& libraries, const fs::path& folder) -> bool
{
    bool is_installed = true;
    std::set<std::string> names;
    fs::error_code ec;
    for(const auto& library : libraries)
    {
        const auto copy = folder / library.file.filename();
        names.insert(fs::make_path_key(copy.filename().generic_string()));
        bool is_copied = false;
        if(!fs::copy_file_if_changed(library.file, copy, is_copied, ec))
        {
            log_failed_install(copy, ec);
            is_installed = false;
        }
    }
    for(const auto& file : list_installed_libraries(folder))
    {
        if(names.count(fs::make_path_key(file.filename().generic_string())) == 0 && !fs::remove(file, ec))
        {
            log_failed_install(file, ec);
            is_installed = false;
        }
    }
    return is_installed;
}

auto install_libraries(const std::vector<project_library>& dotnet_libraries,
                       const std::vector<project_library>& native_libraries,
                       const fs::path& script_library) -> bool
{
    const bool is_dotnet_installed = install_libraries_into(dotnet_libraries, script_system::get_plugin_folder(script_library));
    return install_libraries_into(native_libraries, script_system::get_native_plugin_folder(script_library)) && is_dotnet_installed;
}

} // namespace unravel::asset_compiler
