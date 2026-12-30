#include "binary_dependencies.h"

#include "pe_imports.h"

#include <base/platform/config.hpp>
#include <logging/logging.h>
#include <process/subprocess.hpp>
#include <string_utils/utils.h>

#include <map>
#include <sstream>
#include <stdexcept>

namespace unravel::binary_dependencies
{
namespace
{
/// ldd's "name => path (address)" separator, and the start of the address.
constexpr const char* LDD_ARROW = "=> ";
constexpr const char* LDD_ADDRESS = " (0x";

/// An ldd line naming a library in `folder`; empty for any other line.
auto parse_ldd_line(const std::string& line, const fs::path& folder) -> std::string
{
    const std::size_t arrow = line.find(LDD_ARROW);
    const bool is_local = arrow == std::string::npos;
    const std::size_t start = is_local ? line.find('\t') : arrow;
    if(start == std::string::npos)
    {
        return {};
    }
    auto path = line.substr(start + (is_local ? 1 : std::string(LDD_ARROW).size()));
    path = path.substr(0, path.find(LDD_ADDRESS));
    string_utils::alterable::rtrim(path);
    fs::path library(path);
    if(is_local)
    {
        library = folder / library;
    }
    fs::error_code ec;
    const bool is_in_folder = fs::exists(library, ec) && fs::exists(folder, ec) && fs::equivalent(library.parent_path(), folder, ec);
    return is_in_folder ? library.string() : std::string{};
}

/// The files beside `executable` by their names in lower case, the way Windows matches a library's name. Throws
/// when the folder cannot be listed: a scan that saw none of its files would ship the build without its libraries.
auto list_files_by_lower_name(const fs::path& executable) -> std::map<std::string, fs::path>
{
    const auto folder = executable.has_parent_path() ? executable.parent_path() : fs::path(".");
    std::map<std::string, fs::path> files;
    fs::error_code ec;
    for(fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
    {
        fs::error_code type_ec;
        if(it->is_regular_file(type_ec))
        {
            files.emplace(string_utils::to_lower(it->path().filename().string()), it->path());
        }
    }
    if(ec)
    {
        throw std::runtime_error(fmt::format("The dependency scan of {} failed because its folder cannot be listed ({}).",
                                             executable.generic_string(),
                                             ec.message()));
    }
    return files;
}

/// The names of the libraries `binary` imports; throws when it cannot be read as a PE image.
auto read_imports_or_throw(const fs::path& binary, const fs::path& executable) -> std::vector<std::string>
{
    auto imports = read_pe_imports(binary);
    if(!imports)
    {
        throw std::runtime_error(fmt::format("The dependency scan of {} failed because {} cannot be read as a "
                                             "Windows executable or library.",
                                             executable.generic_string(),
                                             binary.generic_string()));
    }
    return std::move(*imports);
}
} // namespace

auto find_local_libraries(const fs::path& executable) -> std::vector<std::string>
{
#if UNRAVEL_PLATFORM_WINDOWS
    return find_pe_local_libraries(executable);
#else
    const auto result = subprocess::call({"ldd", executable.string()});
    if(!result.started)
    {
        throw std::runtime_error(result.out_output);
    }
    if(result.retcode != 0 || result.out_output.empty())
    {
        throw std::runtime_error(fmt::format("The dependency scan of {} failed (exit code {}): {}",
                                             executable.generic_string(),
                                             result.retcode,
                                             result.out_output.empty() ? std::string("no output") : result.out_output));
    }
    APPLOG_TRACE("Dependencies: \n{}", result.out_output);
    return parse_ldd_output(result.out_output, executable.parent_path());
#endif
}

auto find_pe_local_libraries(const fs::path& executable) -> std::vector<std::string>
{
    // A library leaves the folder's list when it is found, so each is found once; the executable leaves it first.
    auto unfound = list_files_by_lower_name(executable);
    unfound.erase(string_utils::to_lower(executable.filename().string()));
    std::vector<std::string> libraries;
    const auto follow_imports = [&](const fs::path& binary)
    {
        for(const auto& name : read_imports_or_throw(binary, executable))
        {
            auto file = unfound.extract(string_utils::to_lower(name));
            if(file)
            {
                libraries.push_back(file.mapped().string());
            }
        }
    };
    follow_imports(executable);
    // The found libraries are the queue: each one's imports are followed in turn, the newly found ones last.
    for(std::size_t index = 0; index < libraries.size(); ++index)
    {
        follow_imports(fs::path(libraries[index]));
    }
    return libraries;
}

auto parse_ldd_output(const std::string& output, const fs::path& folder) -> std::vector<std::string>
{
    std::vector<std::string> libraries;
    std::stringstream stream(output);
    std::string line;
    while(std::getline(stream, line))
    {
        auto library = parse_ldd_line(line, folder);
        if(!library.empty())
        {
            libraries.push_back(std::move(library));
        }
    }
    return libraries;
}

} // namespace unravel::binary_dependencies
