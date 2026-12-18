#pragma once

#include <engine/rendering/render_texture.h>

#include <reflection/reflection.h>
#include <serialization/serialization.h>

#include <string>

namespace unravel
{
SAVE_EXTERN(render_texture_desc);
LOAD_EXTERN(render_texture_desc);
REFLECT_EXTERN(render_texture_desc);

/// Writes @p desc as a Render Texture asset's source file (text).
void save_to_file(const std::string& absolute_path, const render_texture_desc& desc);
/// Writes @p desc as the compiled file of a Render Texture asset.
void save_to_file_bin(const std::string& absolute_path, const render_texture_desc& desc);
/// Reads the Render Texture source file at @p absolute_path into @p desc; false when there is no such file or it holds
/// no description that loads.
auto load_from_file(const std::string& absolute_path, render_texture_desc& desc) -> bool;
/// Reads the compiled Render Texture at @p absolute_path into @p desc; false when there is no such file or it holds no
/// description that loads.
auto load_from_file_bin(const std::string& absolute_path, render_texture_desc& desc) -> bool;

} // namespace unravel
