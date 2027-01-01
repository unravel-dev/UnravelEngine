#include "output_file.h"

#include <engine/assets/impl/asset_writer.h>
#include <logging/logging.h>

namespace unravel::asset_compiler
{

auto write_output_file(const fs::path& path, const std::string& source_name, const std::function<void(const fs::path&)>& write) -> bool
{
    fs::error_code err;
    asset_writer::atomic_write_file(path, write, err);
    if(err)
    {
        APPLOG_ERROR("Failed to write {0} for {1}: {2}", path.string(), source_name, err.message());
    }
    return !err;
}

} // namespace unravel::asset_compiler
