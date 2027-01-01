#pragma once

#include "audio_compression.h"
#include "mesh_defaults.h"
#include "texture_target.h"

#include <filesystem/filesystem.h>
#include <graphics/texture.h>

#include <string>
#include <type_traits>

namespace unravel
{
struct audio_clip;
class mesh;
}

/// The asset types whose import settings may be Project Default, and what such an asset compiles with.
namespace unravel::asset_compiler
{

/// Whether the import settings of a T may follow the project's defaults.
template<typename T>
inline constexpr bool follows_import_defaults =
    std::is_same_v<T, gfx::texture> || std::is_same_v<T, audio_clip> || std::is_same_v<T, mesh>;

/// The compile parameters the T at `key` (its source or its .meta) compiles with in the editor now. One whose manifest records
/// others is out of date.
template<typename T>
auto get_editor_compile_parameters(const fs::path& key) -> std::string
{
    static_assert(follows_import_defaults<T>);
    if constexpr(std::is_same_v<T, gfx::texture>)
    {
        return get_editor_texture_compile_parameters(key);
    }
    else if constexpr(std::is_same_v<T, audio_clip>)
    {
        return get_editor_audio_compile_parameters(key);
    }
    else
    {
        return get_editor_mesh_compile_parameters(key);
    }
}

} // namespace unravel::asset_compiler
