#include "asset_compiler.h"
#include "asset_dependencies.h"
#include "audio_compression.h"
#include "eshader_file.h"
#include "normal_map_green.h"
#include "texture_target.h"
#include "vorbis_encoder.h"
#include <engine/assets/impl/asset_reader.h>
#include <engine/assets/impl/asset_writer.h>
#include "asset_manifest.h"
#include "generated_asset.h"
#include "bimg/bimg.h"
#include "fracture/destructible_build.h"
#include "importers/mesh_importer.h"
#include "importers/video/mp4_reader.h"

#include <bx/string.h>

#include <graphics/shader.h>
#include <graphics/texture.h>
#include <graphics/utils/bgfx_utils.h>
#include <logging/logging.h>
#include <uuid/generate_uuid.h>

#include <serialization/associative_archive.h>
#include <serialization/binary_archive.h>
#include <serialization/document_convert.h>
#include <filesystem/atomic_file.h>
#include <filesystem/file_istream.h>
#include <filesystem/file_ostream.h>
#include <filesystem/mapped_file.h>

#include <engine/assets/impl/asset_extensions.h>
#include <engine/engine.h>
#include <engine/settings/settings.h>
#include <engine/meta/animation/animation.hpp>
#include <engine/meta/animation/animation_controller.hpp>
#include <engine/meta/assets/asset_database.hpp>
#include <engine/meta/assets/asset_importer_meta.hpp>
#include <engine/meta/audio/audio_clip.hpp>
#include <engine/meta/ecs/entity.hpp>
#include <engine/meta/physics/physics_material.hpp>
#include <engine/meta/foliage/foliage_type.hpp>
#include <engine/meta/physics/destructible.hpp>
#include <engine/meta/ui/ui_tree.hpp>
#include <engine/meta/ui/style_sheet.hpp>
#include <engine/meta/rendering/font.hpp>
#include <engine/meta/rendering/graph_material.hpp>
#include <engine/meta/rendering/material.hpp>
#include <engine/meta/rendering/mesh.hpp>
#include <engine/meta/rendering/render_texture.hpp>
#include <engine/meta/rendering/shader_variants.hpp>
#include <engine/meta/video/video_clip.hpp>

#include <engine/meta/scripting/script.hpp>

#include <engine/rendering/gi/gi_mesh_cards.h>
#include <engine/rendering/gi/mesh_sdf_source.h>
#include <engine/rendering/tracing/traced_mesh.h>
#include <engine/scripting/ecs/systems/script_system.h>
#include <engine/profiler/profiler.h>

#include <concurrency/parallel.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cmath>
#include <functional>
#include <iterator>
#include <numeric>
#include <set>
#include <stdexcept>
#include <thread>
#include <fstream>
#include <dotnetpp/dotnetpp.h>
#include <regex>
#include <sstream>
#include <hpp/string_view.hpp>
#include <process/subprocess.hpp>
#include <string_utils/utils.h>

#include <core/base/platform/config.hpp>

#include <mutex>

#include <map>
#include <unordered_map>

namespace unravel::asset_compiler
{

namespace
{

auto resolve_path(const std::string& key) -> fs::path
{
    return fs::absolute(fs::resolve_protocol(key));
}

auto resolve_input_file(const fs::path& key) -> fs::path
{
    fs::path absolute_path = fs::convert_to_protocol(key);
    absolute_path = fs::resolve_protocol(fs::replace(absolute_path, ex::get_meta_directory(), ex::get_data_directory()));
    if(absolute_path.extension() == ".meta")
    {
        absolute_path.replace_extension();
    }
    return absolute_path;
}

/// The id of the asset whose .meta is @p key: from the .meta itself, else from the database.
auto get_source_uid(asset_manager& am, const fs::path& key, const fs::path& source_path) -> hpp::uuid
{
    asset_meta meta;
    if(load_from_file(fs::resolve_protocol(key).string(), meta) && !meta.uid.is_nil())
    {
        return meta.uid;
    }
    return am.get_metadata_for_path(source_path).meta.uid;
}

/**
 * @brief Where a model writes its default material @p material_name: next to the model and named after it, so
 * two models in one folder never write the same file. An unnamed material takes the model's own name.
 */
auto get_default_material_path(const fs::path& dir, const fs::path& model_stem, const std::string& material_name)
    -> fs::path
{
    if(material_name.empty())
    {
        return (dir / model_stem).string() + ".mat";
    }
    return dir / (model_stem.string() + "_" + material_name + ".mat");
}

/// Conversions an older import baked an external texture into, as "<texture>_<conversion>.png" beside it.
constexpr std::array<const char*, 7> FORMER_TEXTURE_CONVERSIONS = {"SpecularToMetallicRoughness",
                                                                   "MetallicRoughness",
                                                                   "GlossinessToRoughness",
                                                                   "ShininessToRoughness",
                                                                   "ExtractMetallicChannel",
                                                                   "ExtractRoughnessChannel",
                                                                   "converted"};

/// A file name in UTF-8, which never fails as the narrow string of the system code page can.
auto get_utf8_file_name(const fs::path& path) -> std::string
{
    const auto name = path.filename().u8string();
    return std::string(name.begin(), name.end());
}

auto is_texture_file_name(const std::string& name) -> bool
{
    const size_t dot = name.rfind('.');
    if(dot == std::string::npos)
    {
        return false;
    }
    return ex::is_image_texture_format(string_utils::to_lower(name.substr(dot)));
}

/// Whether @p name is how an import of the model @p model_stem names a texture it extracts or converts from the
/// model's file: "[<index>] <semantic> <model><extension>".
auto is_embedded_texture_output_of(const std::string& name, const std::string& model_stem) -> bool
{
    const size_t close = name.find("] ");
    const auto is_digit = [](char c)
    {
        return std::isdigit(static_cast<unsigned char>(c)) != 0;
    };
    if(name.empty() || name.front() != '[' || close == std::string::npos || close < 2 ||
       !std::all_of(name.begin() + 1, name.begin() + static_cast<std::ptrdiff_t>(close), is_digit))
    {
        return false;
    }
    const size_t semantic_end = name.find(' ', close + 2);
    if(semantic_end == std::string::npos || semantic_end == close + 2)
    {
        return false;
    }
    const std::string model_part = name.substr(semantic_end + 1);
    const size_t extension = model_part.rfind('.');
    return extension != std::string::npos && model_part.substr(0, extension) == model_stem &&
           is_texture_file_name(model_part);
}

/**
 * @brief Textures an older import of the model @p model_stem wrote beside it that this import, which wrote or read
 * @p textures, does not: embedded ones it extracted or converted, and conversions of the external ones it reads.
 */
auto find_former_texture_outputs(const fs::path& dir,
                                 const fs::path& model_stem,
                                 const std::vector<importer::imported_texture>& textures) -> std::vector<fs::path>
{
    std::set<fs::path> current;
    for(const auto& texture : textures)
    {
        current.insert((dir / texture.name).lexically_normal());
    }
    std::set<fs::path> former;
    const auto add_if_former = [&](const fs::path& path)
    {
        fs::error_code err;
        const auto normal = path.lexically_normal();
        if(current.count(normal) == 0 && fs::is_regular_file(normal, err))
        {
            former.insert(normal);
        }
    };
    const auto model = get_utf8_file_name(model_stem);
    fs::error_code err;
    for(fs::directory_iterator it(dir, err), end; it != end && !err; it.increment(err))
    {
        if(is_embedded_texture_output_of(get_utf8_file_name(it->path()), model))
        {
            add_if_former(it->path());
        }
    }
    for(const auto& texture : textures)
    {
        if(texture.embedded_index >= 0 || texture.is_found_by_name)
        {
            continue;
        }
        const fs::path source = dir / texture.name;
        for(const char* conversion : FORMER_TEXTURE_CONVERSIONS)
        {
            fs::path converted = source.stem();
            converted += std::string("_") + conversion + ".png";
            add_if_former(source.parent_path() / converted);
        }
    }
    return {former.begin(), former.end()};
}

/// The folder the references to a model's textures are looked for in: the project's data folder holding it, or the
/// model's own folder outside one.
auto get_reference_root(const fs::path& dir) -> fs::path
{
    const auto data = fs::absolute(fs::resolve_protocol(ex::get_data_directory_no_slash("app:/"))).lexically_normal();
    const auto folder = fs::absolute(dir).lexically_normal();
    return folder == data || fs::is_any_parent_path(data, folder) ? data : folder;
}

/// Deletes the textures an older import of the model wrote that this import no longer does, once nothing names them.
void remove_former_texture_outputs(asset_manager& am,
                                   const fs::path& dir,
                                   const fs::path& model_stem,
                                   const std::vector<importer::imported_texture>& textures,
                                   const std::string& str_input)
{
    const auto former = find_former_texture_outputs(dir, model_stem, textures);
    if(former.empty())
    {
        return;
    }
    const auto removed = generated_asset::remove_unreferenced_files(am, get_reference_root(dir), former);
    std::vector<std::string> names;
    std::transform(removed.begin(), removed.end(), std::back_inserter(names), get_utf8_file_name);
    if(!names.empty())
    {
        APPLOG_INFO("{0}: deleted {1} texture(s) an older import made that this import no longer uses and nothing "
                    "in the project names: {2}.",
                    str_input,
                    names.size(),
                    fmt::join(names, ", "));
    }
}

auto escape_str(const std::string& str) -> std::string
{
    return "\"" + str + "\"";
}

auto run_process(const std::string& process,
                 const std::vector<std::string>& args_array,
                 bool check_retcode,
                 std::string& err) -> bool
{
    auto result = subprocess::call(process, args_array);
    err = result.out_output;

    if(!result.err_output.empty())
    {
        if(!err.empty())
        {
            err += "\n";
        }

        err += result.err_output;
    }

    if(err.find("error") != std::string::npos)
    {
        return false;
    }

    return result.retcode == 0;
}

/// Runs the script compiler; @p output receives what it printed. Its command names files as path::string() does, on
/// Windows in the system code page, and a program is started with UTF-8.
auto run_script_compiler(const dotnet::compile_cmd& command, std::string& output) -> bool
{
    std::vector<std::string> arguments;
    arguments.reserve(command.args.size());
    for(const auto& argument : command.args)
    {
        arguments.push_back(fs::to_utf8_string(fs::path(argument)));
    }
    return run_process(fs::to_utf8_string(fs::path(command.cmd)), arguments, true, output);
}

struct input_texture_info
{
    bgfx::TextureFormat::Enum format{bgfx::TextureFormat::RGBA8};
    uint32_t width{};
    uint32_t height{};
    uint32_t num_mips{1};
    bool fits_max_size{true};
};

/// Lat-long HDRIs are authored at 2:1. Allow a small tolerance for odd sizes.
constexpr float k_equirect_aspect_ratio = 2.0f;
constexpr float k_equirect_aspect_tolerance = 0.05f;

auto texture_size_to_pixel_limit(texture_importer_meta::texture_size size) -> uint32_t
{
    switch(size)
    {
        case texture_importer_meta::texture_size::size_32:
            return 32;
        case texture_importer_meta::texture_size::size_64:
            return 64;
        case texture_importer_meta::texture_size::size_128:
            return 128;
        case texture_importer_meta::texture_size::size_256:
            return 256;
        case texture_importer_meta::texture_size::size_512:
            return 512;
        case texture_importer_meta::texture_size::size_1024:
            return 1024;
        case texture_importer_meta::texture_size::size_2048:
            return 2048;
        case texture_importer_meta::texture_size::size_4096:
            return 4096;
        case texture_importer_meta::texture_size::size_8192:
            return 8192;
        case texture_importer_meta::texture_size::size_16384:
            return 16384;
        case texture_importer_meta::texture_size::project_default:
        default:
            return 0;
    }
}

auto append_texture_max_size_args(std::vector<std::string>& args, texture_importer_meta::texture_size max_size) -> void
{
    const uint32_t limit = texture_size_to_pixel_limit(max_size);
    if(limit > 0)
    {
        args.emplace_back("--max");
        args.emplace_back(std::to_string(limit));
    }
}

/// The format texturec is asked to write. bimg reads BC6H_UF16 inputs as BC6HU, which
/// texturec cannot encode; signed BC6H holds every value the unsigned variant can.
auto get_texturec_output_format(bgfx::TextureFormat::Enum format) -> bgfx::TextureFormat::Enum
{
    return format == bgfx::TextureFormat::BC6HU ? bgfx::TextureFormat::BC6H : format;
}

auto fill_input_texture_info_from_container(const bimg::ImageContainer& info, input_texture_info& out) -> void
{
    out.format = static_cast<bgfx::TextureFormat::Enum>(info.m_format);
    out.width = info.m_width;
    out.height = info.m_height;
    out.num_mips = info.m_numMips;
}

auto get_input_texture_info(const fs::path& input_path, texture_importer_meta::texture_size max_size) -> input_texture_info
{
    input_texture_info result{};
    const bx::FilePath file_path(input_path.string().c_str());

    bimg::ImageContainer header{};
    if(imageParseInfo(file_path, header))
    {
        fill_input_texture_info_from_container(header, result);
    }
    else
    {
        bimg::ImageContainer* image = imageLoad(file_path, bgfx::TextureFormat::Count);
        if(image == nullptr)
        {
            return result;
        }

        fill_input_texture_info_from_container(*image, result);
        bimg::imageFree(image);
    }

    const uint32_t limit = texture_size_to_pixel_limit(max_size);
    if(limit > 0)
    {
        const uint32_t largest_dimension = std::max(result.width, result.height);
        result.fits_max_size = largest_dimension <= limit;
    }

    return result;
}

auto is_approximately_equirect_aspect(uint32_t width, uint32_t height) -> bool
{
    if(width == 0 || height == 0)
    {
        return false;
    }
    const float aspect = static_cast<float>(width) / static_cast<float>(height);
    return std::fabs(aspect - k_equirect_aspect_ratio) <= k_equirect_aspect_tolerance;
}

/**
 * @brief Builds default texture importer settings for a newly discovered source.
 *
 * Radiance HDR panoramas almost always feed sky/IBL cubemaps, so
 * `.hdr` defaults to equirect. EXR is also used for regular HDR maps, so only
 * promote when the image is a ~2:1 lat-long panorama.
 */
auto create_default_texture_importer_meta(const fs::path& input_path) -> std::shared_ptr<texture_importer_meta>
{
    auto importer = std::make_shared<texture_importer_meta>();
    const auto extension = string_utils::to_lower(input_path.extension().string());
    if(extension == ".hdr")
    {
        importer->type = texture_importer_meta::texture_type::equirect;
        return importer;
    }
    if(extension == ".exr")
    {
        const auto info = get_input_texture_info(input_path, texture_importer_meta::texture_size::project_default);
        if(is_approximately_equirect_aspect(info.width, info.height))
        {
            importer->type = texture_importer_meta::texture_type::equirect;
        }
    }
    return importer;
}

bool copy_compiled_file(const fs::path& from, const fs::path& to)
{
    fs::error_code err;
    asset_writer::atomic_copy_file(from, to, err);

    if(err)
    {
        APPLOG_ERROR("Failed compilation of {0} -> {1} with error: {2}", from.string(), to.filename().string(), err.message());
    }

    return !err;
}

auto select_bc_format(bgfx::TextureFormat::Enum input_format,
                      const fs::path& extension,
                      texture_importer_meta::compression_quality quality) -> bgfx::TextureFormat::Enum
{
    if(input_format == bgfx::TextureFormat::BC1)
    {
        return bgfx::TextureFormat::BC3;
    }

    if(gfx::is_compressed_format(input_format))
    {
        return input_format;
    }

    auto info = gfx::get_format_info(input_format);

    if(extension == ".hdr" || extension == ".exr")
    {
        info.is_hdr = true;
    }

    // 1) HDR? Use BC6H for color data, ignoring alpha (HDR with alpha is non-trivial).
    if(info.is_hdr)
    {
        // BC6H: color (RGB) 16F
        // No standard BC format for HDR alpha in the block-compression range.
        return bgfx::TextureFormat::BC6H;
    }

    // 2) Single channel => BC4
    //    e.g., for grayscale height map or single-channel mask
    if(info.num_channels == 1)
    {
        return bgfx::TextureFormat::BC4;
    }

    // 3) Two channel => BC5
    //    e.g., typical for 2D vector data, normal map XY
    if(info.num_channels == 2)
    {
        return bgfx::TextureFormat::BC5;
    }

    // 4) If we reach here, we have 3 or 4 channels in LDR.

    // 4a) No alpha needed => choose BC1 or BC7, etc.
    if(!info.has_alpha_channel)
    {
        switch(quality)
        {
            case texture_importer_meta::compression_quality::low_quality:
                // BC1 is cheap and has no alpha
                return bgfx::TextureFormat::BC1;
            case texture_importer_meta::compression_quality::normal_quality:
                // BC1 is standard for color w/out alpha
                return bgfx::TextureFormat::BC1;
            case texture_importer_meta::compression_quality::high_quality:
                // BC7 is higher quality for color, also supports alpha but not needed here.
                // It is also really slow for encoding so don't use it for now.
                return bgfx::TextureFormat::BC1;
            default:
                break;
        }
        // fallback
        return bgfx::TextureFormat::BC1;
    }
    else
    {
        // 4b) We do have alpha => choose BC2, BC3, or BC7.
        // BC2 (DXT3) is old and rarely used except for sharp alpha transitions.
        // BC3 (DXT5) is the typical solution for alpha textures if BC7 is not an option.
        // BC7 is better (but bigger decode cost).
        switch(quality)
        {
            case texture_importer_meta::compression_quality::low_quality:
                return bgfx::TextureFormat::BC3;
            case texture_importer_meta::compression_quality::normal_quality:
                return bgfx::TextureFormat::BC3; // DXT5
            case texture_importer_meta::compression_quality::high_quality:
                //  BC7 is best BC for RGBA
                // It is also really slow for encoding so don't use it for now.
                return bgfx::TextureFormat::BC3;
            default:
                break;
        }
        // fallback
        return bgfx::TextureFormat::BC3;
    }

    return input_format;
}

/// Whether @p source stores linear light in floats, which has no display encoding.
auto is_float_image(const fs::path& source) -> bool
{
    const auto extension = string_utils::to_lower(source.extension().string());
    return extension == ".hdr" || extension == ".exr";
}

/// The source's channels and range as the format choice reads them: a float file is HDR whatever its format.
auto get_source_format_details(bgfx::TextureFormat::Enum input_format, const fs::path& extension) -> gfx::format_details
{
    auto info = gfx::get_format_info(input_format);
    if(extension == ".hdr" || extension == ".exr")
    {
        info.is_hdr = true;
    }
    return info;
}

/// ASTC for every LDR texture (select_astc_ldr_format). ASTC's HDR profile is on few devices, so HDR
/// textures take a small float format.
auto select_astc_format(const input_texture_info& input,
                        const fs::path& extension,
                        const texture_compile_parameters& parameters) -> bgfx::TextureFormat::Enum
{
    if(get_source_format_details(input.format, extension).is_hdr)
    {
        return bgfx::TextureFormat::RG11B10F;
    }
    return select_astc_ldr_format(input.width, input.height, texture_size_to_pixel_limit(parameters.max_size), parameters.compression);
}

/// ETC2 for color and EAC for one and two channels. ETC has no HDR format, so HDR textures take a small
/// float format.
auto select_etc2_format(bgfx::TextureFormat::Enum input_format, const fs::path& extension) -> bgfx::TextureFormat::Enum
{
    const auto info = get_source_format_details(input_format, extension);
    if(info.is_hdr)
    {
        return bgfx::TextureFormat::RG11B10F;
    }
    if(info.num_channels == 1)
    {
        return bgfx::TextureFormat::EACR11;
    }
    if(info.num_channels == 2)
    {
        return bgfx::TextureFormat::EACRG11;
    }
    return info.has_alpha_channel ? bgfx::TextureFormat::ETC2A : bgfx::TextureFormat::ETC2;
}

auto select_compressed_format(const input_texture_info& input,
                              const fs::path& extension,
                              const texture_compile_parameters& parameters) -> bgfx::TextureFormat::Enum
{
    if(parameters.compression == texture_importer_meta::compression_quality::none)
    {
        return input.format;
    }
    switch(parameters.family)
    {
        case texture_compression_family::astc:
            return select_astc_format(input, extension, parameters);
        case texture_compression_family::etc2:
            return select_etc2_format(input.format, extension);
        case texture_compression_family::bc:
        default:
            return select_bc_format(input.format, extension, parameters.compression);
    }
}

/**
 * @brief The format a normal map compiles to: its X and Y in two channels, from which the shaders rebuild Z
 * (gfx::normal_map_channels). BC5 and EAC RG11 hold just those two; ASTC has no two-channel format, so a normal
 * map takes the block its size and quality take (select_astc_ldr_format) and texturec's normal map mode fills it
 * with X in red, green and blue and Y in alpha, the layout ASTC compresses best. The runtime reads it so from the
 * texture's import settings (gfx::get_normal_map_channels).
 */
auto select_normal_map_format(const input_texture_info& input, const texture_compile_parameters& parameters)
    -> bgfx::TextureFormat::Enum
{
    switch(parameters.family)
    {
        case texture_compression_family::astc:
            return select_astc_ldr_format(input.width,
                                          input.height,
                                          texture_size_to_pixel_limit(parameters.max_size),
                                          parameters.compression);
        case texture_compression_family::etc2:
            return bgfx::TextureFormat::EACRG11;
        case texture_compression_family::bc:
        default:
            return bgfx::TextureFormat::BC5;
    }
}

/**
 * @brief The image of a texture that compiles with its Y turned over, loaded to be turned; null for one that
 * compiles as it is. The settings and the file's name decide it where they can
 * (get_stated_normal_y_inversion); a normal map on Auto whose name states nothing is loaded and read, and is
 * turned over when its green channel points down.
 */
auto load_normal_map_to_invert(const fs::path& input_path, const texture_importer_meta& importer) -> bimg::ImageContainer*
{
    const auto stated = get_stated_normal_y_inversion(importer, input_path);
    if(stated && !*stated)
    {
        return nullptr;
    }
    bimg::ImageContainer* image = imageLoad(bx::FilePath(input_path.string().c_str()));
    if(nullptr == image)
    {
        if(stated)
        {
            APPLOG_ERROR("Failed to load texture for normal Y bake: {0}", input_path.string());
        }
        return nullptr;
    }
    if(!stated && read_normal_green(*image).direction != normal_green::down)
    {
        bimg::imageFree(image);
        return nullptr;
    }
    return image;
}

auto bake_normal_map_input_if_needed(const fs::path& input_path,
                                     const texture_importer_meta& importer,
                                     fs::path& temp_baked_path) -> fs::path
{
    temp_baked_path.clear();

    bimg::ImageContainer* image = load_normal_map_to_invert(input_path, importer);
    if(nullptr == image)
    {
        return input_path;
    }

    if(!imageFlipTangentSpaceNormalY(image))
    {
        bimg::imageFree(image);
        APPLOG_ERROR("Failed to flip normal map Y for: {0}", input_path.string());
        return input_path;
    }

    if(!imagePrepareNormalMapBakePng(image))
    {
        bimg::imageFree(image);
        APPLOG_ERROR("Failed to prepare baked normal map PNG for: {0}", input_path.string());
        return input_path;
    }

    fs::error_code err;
    // Always feed texturec a lossless RGBA8 PNG (avoids broken BC re-encode and zero-alpha PNG previews).
    // Unique per compile: textures that share a name, or one texture compiled for two targets, can bake at once.
    temp_baked_path =
        fs::temp_directory_path(err) / fmt::format("{}_normal_y_{}.png", input_path.stem().string(), hpp::to_string(generate_uuid()));
    if(err || temp_baked_path.empty())
    {
        bimg::imageFree(image);
        APPLOG_ERROR("Failed to resolve temp path for normal Y bake: {0}", input_path.string());
        return input_path;
    }

    if(!imageSave(temp_baked_path.string().c_str(), image))
    {
        bimg::imageFree(image);
        fs::remove(temp_baked_path, err);
        temp_baked_path.clear();
        APPLOG_ERROR("Failed to write baked normal map: {0}", input_path.string());
        return input_path;
    }

    bimg::imageFree(image);
    APPLOG_INFO("Baked invert normal Y for {0} -> {1}", input_path.filename().string(), temp_baked_path.filename().string());
    return temp_baked_path;
}

auto compile_texture_to_file(const fs::path& input_path,
                             const fs::path& output_path,
                             const texture_importer_meta& importer,
                             const std::string& protocol,
                             const texture_compile_parameters& parameters) -> bool
{
    fs::path temp_baked_path;
    const fs::path compile_input = bake_normal_map_input_if_needed(input_path, importer, temp_baked_path);
    const bool using_temp_input = !temp_baked_path.empty();

    std::string str_input = compile_input.string();
    std::string str_output = output_path.string();
    
    // The game's and the engine's textures compress; the editor's own (its icons and UI) stay exact. A texture that must
    // stay exact, such as a lookup table, says so in its import settings (compression none).
    bool try_compress = protocol != "editor";

    const auto& quality = parameters;
    const auto input_info = get_input_texture_info(compile_input, quality.max_size);

    // Resolve the effective color space. Data-typed imports are always linear no
    // matter the tag: normal maps are vectors, and float sources (.hdr/.exr) have
    // no display encoding to begin with. Everything else honors the meta, with
    // `automatic` meaning raw/linear (legacy behavior -- UI textures, icons and
    // untagged content keep sampling exactly as before). One exception: LDR
    // equirect imports are display-encoded by construction (authored/rendered sky
    // panoramas feeding the skybox dome and the irradiance bake), and no other
    // stage can tag them (the mesh importer only classifies material slots) -- so
    // `automatic` resolves to sRGB for those. An explicit `linear` tag still wins.
    const bool source_is_float = is_float_image(compile_input);
    const bool is_normal_map = importer.type == texture_importer_meta::texture_type::normal_map;
    const bool auto_srgb_equirect = importer.colorspace == texture_importer_meta::color_space::automatic &&
                                    importer.type == texture_importer_meta::texture_type::equirect;
    const bool resolved_srgb = (importer.colorspace == texture_importer_meta::color_space::srgb ||
                                auto_srgb_equirect) &&
                               !is_normal_map && !source_is_float;
    // A texture sampled through an sRGB view needs a format that has one (select_srgb_format). The project's
    // textures take the family's color format; the others keep their source's format, RGBA8 when it has none.
    const bool compresses_normal_map =
        is_normal_map && parameters.compression != texture_importer_meta::compression_quality::none;
    auto format = compresses_normal_map ? select_normal_map_format(input_info, parameters)
                                        : select_compressed_format(input_info, compile_input.extension(), parameters);
    if(resolved_srgb)
    {
        format = select_srgb_format(format, parameters.family);
    }
    const bool needs_srgb_format = resolved_srgb && !try_compress && !has_srgb_view(input_info.format);

    const bool needs_format_conversion = input_info.format != format;
    const bool needs_downscale = !input_info.fits_max_size;
    // Equirect must always run through texturec; a raw copy cannot produce a cubemap.
    const bool needs_equirect_projection = importer.type == texture_importer_meta::texture_type::equirect;
    // sRGB-tagged textures must run through texturec even when a raw copy would do:
    // only the compiled KTX2 container carries the sRGB tag the runtime loader
    // turns into BGFX_TEXTURE_SRGB. A raw-copied PNG cannot express it.
    const bool needs_srgb_container = resolved_srgb;
    // Raster sources (PNG, JPG, ...) parse with a single mip, so a raw copy would drop
    // the requested chain. Containers that already carry mips are kept: texturec passes
    // an authored chain through unchanged when -m is set, so running it adds nothing.
    const bool needs_mip_generation = importer.generate_mipmaps && input_info.num_mips <= 1;
    // Mips that keep the alpha test's coverage are made again from the full size, whatever mips the file has.
    const bool keeps_alpha_coverage = importer.generate_mipmaps && importer.keep_alpha_coverage &&
                                      importer.type != texture_importer_meta::texture_type::normal_map &&
                                      importer.type != texture_importer_meta::texture_type::equirect;
    // The mip generator keeps the coverage of 8-bit channels only; a deeper source's mips keep the plain average.
    if(keeps_alpha_coverage && bimg::getBlockInfo(bimg::TextureFormat::Enum(input_info.format)).rBits != 8)
    {
        APPLOG_WARNING("{} keeps its alpha coverage only with 8 bits per channel, and it has more, so its mips keep "
                       "the plain average of its alpha.",
                       compile_input.filename().string());
    }

    if(needs_format_conversion || needs_downscale || needs_equirect_projection || needs_srgb_container ||
       needs_mip_generation || keeps_alpha_coverage)
    {
        if(needs_downscale && !needs_format_conversion)
        {
            APPLOG_INFO("Downscaling {0} ({1}x{2}) to fit max size {3}",
                        compile_input.filename().string(),
                        input_info.width,
                        input_info.height,
                        texture_size_to_pixel_limit(quality.max_size));
        }

        // KTX2 container: unlike legacy DDS fourcc, its data format descriptor
        // carries the sRGB/linear transfer tag, which the runtime loader maps to
        // BGFX_TEXTURE_SRGB (see loadTexture). texturec tags the container sRGB
        // unless --linear is passed, so the flag below must mirror resolved_srgb.
        std::vector<std::string> args_array = {
            "-f",
            fs::to_utf8_string(compile_input),
            "-o",
            fs::to_utf8_string(output_path),
            "--as",
            "ktx2",
        };

        if(!resolved_srgb)
        {
            args_array.emplace_back("--linear");
        }

        if(try_compress)
        {
            const auto output_format = get_texturec_output_format(format);
            args_array.emplace_back("-t");
            args_array.emplace_back(gfx::to_string(output_format));

            if(output_format == bgfx::TextureFormat::BC7 || output_format == bgfx::TextureFormat::BC6H)
            {
                APPLOG_INFO("Compressing to {0}. May take a while.", gfx::to_string(output_format));

                args_array.emplace_back("-q");
                args_array.emplace_back("fastest");
            }
            else if(needs_format_conversion
                    && quality.compression == texture_importer_meta::compression_quality::high_quality)
            {
                args_array.emplace_back("-q");
                args_array.emplace_back("highest");
            }
        }
        else if(needs_srgb_format)
        {
            args_array.emplace_back("-t");
            args_array.emplace_back(gfx::to_string(bgfx::TextureFormat::RGBA8));
        }

        if(importer.generate_mipmaps)
        {
            args_array.emplace_back("-m");
        }
        if(keeps_alpha_coverage)
        {
            args_array.emplace_back("--ref");
            args_array.emplace_back(fmt::format("{}", std::clamp(importer.alpha_cutoff, 0.01f, 0.99f)));
        }

        append_texture_max_size_args(args_array, quality.max_size);

        switch(importer.type)
        {
            case texture_importer_meta::texture_type::equirect:
            {
                args_array.emplace_back("--equirect");
                break;
            }

            case texture_importer_meta::texture_type::normal_map:
            {
                args_array.emplace_back("--normalmap");
                break;
            }

            default:
                break;
        }

        std::string error;
        
        // Create an empty file at the output location so the process can write to it
        {
            std::ofstream output_file(str_output);
            (void)output_file;
        }
        
        auto texturec = fs::resolve_protocol("binary:/texturec");
        
        // Run the texture compiler directly to the temporary output location
        bool compiled = run_process(fs::to_utf8_string(texturec), args_array, false, error);
        if(!compiled)
        {
            APPLOG_ERROR("Failed compilation of {0} with error: {1}", str_input, error);
            fs::error_code remove_err;
            fs::remove(str_output, remove_err);
            if(using_temp_input)
            {
                fs::remove(temp_baked_path, remove_err);
            }
            return false;
        }
    }
    else
    {
        copy_compiled_file(compile_input, output_path);
    }

    if(using_temp_input)
    {
        fs::error_code remove_err;
        fs::remove(temp_baked_path, remove_err);
    }

    
    return true;
}

/// What one shaderc run reads.
struct shader_compile_input
{
    /// The file holding the code.
    fs::path source;
    /// The shader's name, whose vs_, fs_ or cs_ prefix gives the stage.
    std::string name;
    /// The file holding the varyings.
    fs::path varying;
    /// The include folders (UTF-8), separated by ';'.
    std::string include_dirs;
    /// Defines beside the engine's own, each NAME or NAME=VALUE.
    std::vector<std::string> defines;
};

/// Runs shaderc once. @p error receives what it reported.
auto run_shaderc(const shader_compile_input& input,
                 const fs::path& output_path,
                 bgfx::RendererType::Enum renderer,
                 std::string& error) -> bool
{
    std::string str_input = fs::to_utf8_string(input.source);
    std::string str_output = fs::to_utf8_string(output_path);

    const std::string& file = input.name;
    std::string str_varying = fs::to_utf8_string(input.varying);

    std::string str_platform;
    std::string str_profile;
    std::string str_type;

    bool optimize = true;
// #if UNRAVEL_DEBUG
//     optimize = false;
// #endif

    std::string str_opt = optimize ? "3" : "0";

    const auto stage = get_shader_stage(file);
    bool vs = stage == shader_stage::vertex;
    bool fs = stage == shader_stage::fragment;
    bool cs = stage == shader_stage::compute;

    if(renderer == bgfx::RendererType::Vulkan)
    {
        str_platform = "windows";
        str_profile = "spirv";
    }

    if(renderer == bgfx::RendererType::Direct3D11 || renderer == bgfx::RendererType::Direct3D12)
    {
        str_platform = "windows";

        if(vs || fs)
        {
            str_profile = "s_5_0";
            if(renderer == bgfx::RendererType::Direct3D12)
            {
                str_profile = "s_6_0";
            }
        }
        else if(cs)
        {
            str_profile = "s_5_0";
            if(renderer == bgfx::RendererType::Direct3D12)
            {
                str_profile = "s_6_0";
            }
            str_opt = optimize ? "1" : "0";
        }
    }
    else if(renderer == bgfx::RendererType::OpenGLES)
    {
        // The OpenGL ES shaders are WebGL 2's: GLSL ES 3.00, shaderc's asm.js platform. shaderc raises a
        // vertex/fragment shader to ES 3.1 itself when it uses storage buffers or images, which WebGL 2 cannot
        // compile (compile_eshader_variants leaves those variants without code), and no compute shader is compiled.
        str_platform = "asm.js";
        str_profile = cs ? "310_es" : "300_es";
    }
    else if(renderer == bgfx::RendererType::OpenGL)
    {
        // OpenGL 4.3 is the bgfx baseline: the backend runs every shader as GLSL 4.30.
        str_platform = "linux";
        str_profile = "430";
    }
    else if(renderer == bgfx::RendererType::Metal)
    {
        str_platform = "osx";
        str_profile = "metal";
    }
    else if(renderer == bgfx::RendererType::WebGPU)
    {
        // WGSL through tint, the only shading language a browser's WebGPU takes. The platform is linux: shaderc's
        // asm.js platform means GLSL ES for WebGL.
        str_platform = "linux";
        str_profile = "wgsl";
    }

    if(vs)
        str_type = "vertex";
    else if(fs)
        str_type = "fragment";
    else if(cs)
        str_type = "compute";
    else
        str_type = "unknown";

    // shaderc reads --define once, as one list.
    std::string str_defines;
    for(const auto& define : input.defines)
    {
        str_defines += (str_defines.empty() ? "" : ";") + define;
    }

    std::vector<std::string> args_array = {
        "-f",
        str_input,
        "-o",
        str_output,
        "-i",
        input.include_dirs,
        "--varyingdef",
        str_varying,
        "--type",
        str_type
        //        "--Werror"
    };

    if(!str_defines.empty())
    {
        args_array.emplace_back("--define");
        args_array.emplace_back(str_defines);
    }

    if(!str_platform.empty())
    {
        args_array.emplace_back("--platform");
        args_array.emplace_back(str_platform);
    }

    if(!str_profile.empty())
    {
        args_array.emplace_back("-p");
        args_array.emplace_back(str_profile);
    }

    if(!str_opt.empty())
    {
        args_array.emplace_back("-O");
        args_array.emplace_back(str_opt);
    }

    // Create an empty file at the output location
    {
        std::ofstream output_file(output_path);
        (void)output_file;
    }

    auto shaderc = fs::resolve_protocol("binary:/shaderc");

    return run_process(fs::to_utf8_string(shaderc), args_array, true, error);
}

/// The manifest of the source at `input_path` as it is now, with its dependencies' fingerprints.
template<typename T>
auto make_manifest(const fs::path& input_path, const std::string& compile_parameters = {}) -> asset_manifest
{
    std::vector<fs::path> deps;
    resolve_dependencies<T>(input_path, deps);
    asset_manifest manifest(input_path);
    manifest.compute_source_fingerprint(input_path, deps);
    manifest.compile_parameters = compile_parameters;
    return manifest;
}

/// Writes `manifest` beside the compiled file at `output_path`, atomically.
auto write_manifest(const fs::path& output_path, const asset_manifest& manifest) -> bool;

template<typename T>
auto write_manifest_file(const fs::path& input_path, const fs::path& output_path, const std::string& compile_parameters = {})
    -> bool
{
    APP_SCOPE_PERF("Write Manifest File");
    return write_manifest(output_path, make_manifest<T>(input_path, compile_parameters));
}

/**
 * @brief Whether `output` holds the source at `key` as a compile would write it now: the file and its manifest
 *        exist, the manifest is of the current format and records `compile_parameters`, and the source and its
 *        dependencies have the fingerprint it records.
 */
template<typename T>
auto is_compiled_with(const fs::path& key, const fs::path& output, const std::string& compile_parameters) -> bool
{
    fs::error_code err;
    const auto manifest_path = get_manifest_path(output);
    if(!fs::exists(output, err) || !fs::exists(manifest_path, err))
    {
        return false;
    }
    asset_manifest manifest;
    if(!load_manifest(manifest_path, manifest))
    {
        return false;
    }
    const auto source = resolve_input_file(key);
    if(is_compiled_format_changed(source, manifest) || manifest.compile_parameters != compile_parameters)
    {
        return false;
    }
    std::vector<fs::path> deps;
    resolve_dependencies<T>(source, deps);
    return !is_source_file_changed(source, manifest, deps);
}

auto write_manifest(const fs::path& output_path, const asset_manifest& manifest) -> bool
{
    auto manifest_path = get_manifest_path(output_path);

    bool ok = false;

    int attempts = 0;
    while(!ok && attempts < 3)
    {
        fs::error_code err;
        bool success = true;
        asset_writer::atomic_write_file(manifest_path, [&](const fs::path& temp_manifest_path) 
        {
            success = save_manifest(temp_manifest_path, manifest);
        }, err);
        ok = !err && success;
        attempts++;
    }

    return ok;
}

/// The files one compile writes beside its output and reads back. Removed when the compile ends, however it ends; a
/// crash leaves them to asset_writer::cleanup_stale_temp_files, which knows make_temp_path's names.
class compile_temp_files
{
public:
    explicit compile_temp_files(fs::path dir) : dir_(std::move(dir))
    {
    }

    compile_temp_files(const compile_temp_files&) = delete;
    auto operator=(const compile_temp_files&) -> compile_temp_files& = delete;

    ~compile_temp_files()
    {
        for(const auto& path : paths_)
        {
            fs::error_code err;
            fs::remove(path, err);
        }
    }

    /// Makes @p path a new path in the folder, removed with this object. False when there is none to make.
    auto add_path(fs::path& path) -> bool
    {
        fs::error_code err;
        if(!asset_writer::make_temp_path(dir_, path, err))
        {
            return false;
        }
        paths_.push_back(path);
        return true;
    }

private:
    fs::path dir_;
    std::vector<fs::path> paths_;
};

auto write_compile_input(const fs::path& path, const std::string& text) -> bool
{
    std::ofstream stream(path, std::ios::binary);
    stream << text;
    return stream.good();
}

/// One variant's shaderc run: what it wrote, or why there is nothing.
struct eshader_variant_job
{
    const eshader_variant* variant = nullptr;
    fs::path output;
    std::vector<std::uint8_t> bytes;
    std::string error;
};

auto is_failed_job(const eshader_variant_job& job) -> bool
{
    return job.bytes.empty();
}

void run_eshader_variant_job(eshader_variant_job& job, shader_compile_input input, bgfx::RendererType::Enum renderer)
{
    input.defines = job.variant->defines;
    if(!run_shaderc(input, job.output, renderer, job.error))
    {
        return;
    }
    std::ifstream stream(job.output, std::ios::binary);
    job.bytes = fs::read_stream(stream);
    if(job.bytes.empty())
    {
        job.error = "shaderc reported success and wrote nothing.";
    }
}

/// The lines of a shaderc log that state errors, without the source it echoes; the log's end when none does.
auto summarize_shader_error(const std::string& log) -> std::string
{
    constexpr size_t MAX_SUMMARY_LINES = 12;
    std::vector<std::string> lines;
    std::vector<std::string> errors;
    std::istringstream stream(log);
    for(std::string line; std::getline(stream, line);)
    {
        if(line.empty())
        {
            continue;
        }
        lines.push_back(line);
        if(line.find("error") != std::string::npos || line.find("Error") != std::string::npos)
        {
            errors.push_back(line);
        }
    }
    auto& kept = errors.empty() ? lines : errors;
    if(kept.size() > MAX_SUMMARY_LINES)
    {
        kept.erase(kept.begin(), kept.end() - std::ptrdiff_t(MAX_SUMMARY_LINES));
    }
    return fmt::format("{}", fmt::join(kept, "\n"));
}

/// Logs the first failed job in full. One broken line usually fails every variant, with the same error each.
void log_failed_eshader_variants(const fs::path& source_path, const std::vector<eshader_variant_job>& jobs)
{
    const auto first_failed = std::find_if(jobs.begin(), jobs.end(), is_failed_job);
    APPLOG_ERROR("Failed compilation of {0} variant {1} [{2}] ({3} of {4} variants failed) with error: {5}",
                 source_path.string(),
                 first_failed->variant->name,
                 fmt::join(first_failed->variant->defines, " "),
                 std::count_if(jobs.begin(), jobs.end(), is_failed_job),
                 jobs.size(),
                 first_failed->error);
}

/// One job per variant of @p file, with the files they read written to @p temp_files.
auto prepare_eshader_jobs(const fs::path& source_path,
                          const eshader_file& file,
                          compile_temp_files& temp_files,
                          shader_compile_input& input,
                          std::vector<eshader_variant_job>& jobs) -> bool
{
    if(!temp_files.add_path(input.source) || !temp_files.add_path(input.varying) ||
       !write_compile_input(input.source, make_eshader_source_text(file, source_path)) ||
       !write_compile_input(input.varying, make_eshader_varying_text(file)))
    {
        return false;
    }
    jobs.resize(file.variants.size());
    for(std::size_t i = 0; i < jobs.size(); ++i)
    {
        jobs[i].variant = &file.variants[i];
        if(!temp_files.add_path(jobs[i].output))
        {
            return false;
        }
    }
    return true;
}

/// Whether compiled GLSL ES code needs OpenGL ES 3.1, by the test bgfx starts it with (ShaderGL::create): storage
/// buffers and images come out of shaderc with layout bindings, and cube map arrays are ES 3.1 too.
auto needs_essl_310(const std::vector<std::uint8_t>& bytes) -> bool
{
    const std::string_view code(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    return code.find("binding = ") != std::string_view::npos || code.find("CubeArray") != std::string_view::npos;
}

/// What a GLSL ES shader's manifest records beside its sources: shaderc keeps the shaders that use bit encoders in
/// GLSL ES 3.00, and a cooked file without this record compiles again.
constexpr std::string_view ESSL_COMPILE_PARAMETERS = "bit encoders in essl 300";

/// What a WGSL shader's manifest records beside its sources: shaderc writes its loops without `continuing` blocks
/// (the bgfx patch shaderc-wgsl-loops-without-continuing-blocks), and a cooked file without this record compiles again.
constexpr std::string_view WGSL_COMPILE_PARAMETERS = "loops without continuing blocks";

/// The compile parameters of a shader compiled to @p output, by its renderer's file name extension.
auto get_shader_compile_parameters(const fs::path& output) -> std::string
{
    const auto renderer = gfx::get_renderer_based_on_filename_extension(output.extension().string());
    if(renderer == bgfx::RendererType::OpenGLES)
    {
        return std::string(ESSL_COMPILE_PARAMETERS);
    }
    if(renderer == bgfx::RendererType::WebGPU)
    {
        return std::string(WGSL_COMPILE_PARAMETERS);
    }
    return {};
}

/// @p file's variants named, without code: what a renderer gets of a shader it never runs.
auto make_variants_without_code(const eshader_file& file) -> std::vector<compiled_shader_variant>
{
    std::vector<compiled_shader_variant> compiled;
    compiled.reserve(file.variants.size());
    for(const auto& variant : file.variants)
    {
        compiled.push_back({variant.name, {}, {}});
    }
    return compiled;
}

/// The engine's shader files: what every shader's includes are looked for in.
auto get_engine_shader_folder() -> fs::path
{
    return fs::resolve_protocol("engine:/data/shaders");
}

/**
 * @brief Runs shaderc once per variant, on the current pool.
 *
 * The OpenGL ES shaders are WebGL 2's (OpenGL ES 3.0), which runs no compute shader and compiles no shader that needs
 * ES 3.1: a compute shader keeps its variants' names without code, and so does a variant that needs ES 3.1. The loader
 * leaves such a variant empty, and the features that use it do not run there (render_feature_support).
 *
 * @param[out] compiled Every variant's output, filled only when all of them compile: a renderer's compiled file holds
 *             a source's variants or does not change.
 */
auto compile_eshader_variants(const fs::path& source_path,
                              const eshader_file& file,
                              const fs::path& temp_dir,
                              bgfx::RendererType::Enum renderer,
                              const std::string& include_dirs,
                              std::vector<compiled_shader_variant>& compiled,
                              std::string* error = nullptr) -> bool
{
    const bool is_webgl2 = renderer == bgfx::RendererType::OpenGLES;
    if(is_webgl2 && get_shader_stage(source_path.stem().string()) == shader_stage::compute)
    {
        compiled = make_variants_without_code(file);
        return true;
    }
    compile_temp_files temp_files(temp_dir);
    shader_compile_input input;
    input.name = source_path.stem().string();
    input.include_dirs = include_dirs;
    std::vector<eshader_variant_job> jobs;
    if(!prepare_eshader_jobs(source_path, file, temp_files, input, jobs))
    {
        APPLOG_ERROR("Failed compilation of {0}: its temp files cannot be written to {1}.", source_path.string(), temp_dir.string());
        return false;
    }
    poolstl::for_each_par_if(jobs.size() > 1,
                             jobs.begin(),
                             jobs.end(),
                             [&](eshader_variant_job& job)
                             {
                                 run_eshader_variant_job(job, input, renderer);
                             });
    if(std::any_of(jobs.begin(), jobs.end(), is_failed_job))
    {
        log_failed_eshader_variants(source_path, jobs);
        if(error != nullptr)
        {
            const auto failed = std::find_if(jobs.begin(), jobs.end(), is_failed_job);
            *error = "variant " + failed->variant->name + ": " + summarize_shader_error(failed->error);
        }
        return false;
    }
    const auto varyings = get_eshader_varyings(file);
    compiled.reserve(jobs.size());
    for(auto& job : jobs)
    {
        if(is_webgl2 && needs_essl_310(job.bytes))
        {
            job.bytes.clear();
        }
        compiled.push_back({job.variant->name, std::move(job.bytes), varyings});
    }
    return true;
}

auto compile_eshader_to_file(const fs::path& source_path, const fs::path& output, bgfx::RendererType::Enum renderer) -> bool
{
    eshader_file file;
    std::string error;
    if(!load_eshader_file(source_path, file, error))
    {
        APPLOG_ERROR("Failed compilation of {0} -> {1} with error: {2}", source_path.string(), output.filename().string(), error);
        return false;
    }
    std::vector<compiled_shader_variant> compiled;
    // The code compiles from a temp folder, so the source's own folder comes first in the include list: what the code
    // includes relative to itself is there.
    const auto include_dirs = fs::to_utf8_string(source_path.parent_path()) + ";" + fs::to_utf8_string(get_engine_shader_folder());
    if(!compile_eshader_variants(source_path, file, output.parent_path(), renderer, include_dirs, compiled))
    {
        return false;
    }
    fs::error_code err;
    asset_writer::atomic_write_file(output, [&](const fs::path& temp_output) -> void
    {
        save_to_file_bin(temp_output.string(), compiled);
    }, err);
    if(err)
    {
        APPLOG_ERROR("Failed compilation of {0} -> {1} with error: {2}", source_path.string(), output.filename().string(), err.message());
        return false;
    }
    return true;
}

/**
 * @brief Compiles a scene or prefab source - a JSON document people edit - into the binary document the
 *        runtime loads: smaller, and read without parsing text. It loads exactly as the JSON would.
 */
auto write_binary_document_file(const fs::path& input_path, const fs::path& output_path) -> bool
{
    fs::file_istream input(input_path);
    if(!input.is_open())
    {
        APPLOG_ERROR("The source {0} could not be opened.", input_path.string());
        return false;
    }
    const auto json = fs::read_stream_str(input);

    std::string error;
    const auto document = serialization::json_to_binary_document(json, error);
    if(document.empty())
    {
        APPLOG_ERROR("The source {0} is not a JSON document that compiles ({1}).", input_path.string(), error);
        return false;
    }

    fs::error_code err;
    // A write that fails throws, so the file in place is kept rather than replaced by part of the document.
    asset_writer::atomic_write_file(output_path,
                                    [&](const fs::path& temp_path)
                                    {
                                        fs::file_ostream file(temp_path);
                                        if(!file.is_open())
                                        {
                                            throw std::runtime_error("The file could not be opened.");
                                        }
                                        file.write(reinterpret_cast<const char*>(document.data()),
                                                   static_cast<std::streamsize>(document.size()));
                                        file.flush();
                                        if(!file.good())
                                        {
                                            throw std::runtime_error("The document could not be written in full.");
                                        }
                                    },
                                    err);
    return !err;
}

/**
 * @brief Compiles the scene or prefab source of `key` (its .meta) into `output` and its manifest. When the manifest
 *        says `output` holds the source as it is, nothing is written: the watcher of compiled files reloads the asset,
 *        and re-syncs a prefab's instances, when the compiled file changes. A save that compiles its file at once
 *        leaves the watcher's compile of the same change nothing to write, so that happens once per save.
 * @param kind What the source is, for the log: "scene" or "prefab".
 */
template<typename T>
auto compile_document(const fs::path& key, const fs::path& output, const char* kind) -> bool
{
    if(is_compiled_with<T>(key, output, {}))
    {
        return true;
    }
    const auto source = resolve_input_file(key);
    // A save in a new folder compiles before the watcher has made that folder's compiled one.
    fs::error_code err;
    fs::create_directories(output.parent_path(), err);
    if(!write_binary_document_file(source, output))
    {
        APPLOG_ERROR("The compiled {0} {1} could not be written.", kind, output.string());
        return false;
    }
    if(!write_manifest_file<T>(source, output))
    {
        APPLOG_ERROR("The manifest of the compiled {0} {1} could not be written.", kind, output.string());
        return false;
    }
    return true;
}

/**
 * @brief Triangles submesh @p submesh_index has at @p lod, which is 0 for the base topology and at most the number of
 *        generated levels. A submesh the level holds no entry for has none.
 */
auto get_submesh_face_count(const mesh::load_data& data, uint32_t lod, size_t submesh_index) -> uint32_t
{
    if(lod == 0)
    {
        return data.submeshes[submesh_index].face_count;
    }
    const auto& lod_submeshes = data.lods[lod - 1].submeshes;
    return submesh_index < lod_submeshes.size() ? lod_submeshes[submesh_index].face_count : 0u;
}

/**
 * @brief Builds the surface cache cards of every submesh that has a distance field, from LOD
 *        @p lod_index and for the sidedness of the material the submesh imported with.
 *
 * Only a submesh with a field takes part in the GI, so the others get an empty set. A placement whose material
 * changes the sidedness gets the other variant from the runtime card library. @p lod_index is clamped to the
 * generated levels, as the distance field's is.
 */
void build_submesh_gi_cards(mesh::load_data& data,
                            const std::vector<importer::imported_material>& materials,
                            uint32_t max_cards,
                            uint32_t lod_index,
                            const std::string& source_name)
{
    APP_SCOPE_PERF("Build Surface Cache Cards");
    const auto start = std::chrono::steady_clock::now();
    data.submesh_cards.assign(data.submeshes.size(), gi_mesh_cards{});
    const uint32_t lod = math::min<uint32_t>(lod_index, uint32_t(data.lods.size()));
    data.cards_lod_index = lod;
    std::atomic<uint64_t> card_count{0};
    const auto build_submesh = [&](size_t i)
    {
        const uint32_t data_group = data.submeshes[i].data_group_id;
        const auto& mat = data_group < materials.size() ? materials[data_group].mat : nullptr;
        const bool two_sided = mat && mat->get_cull_type() == cull_type::none;
        gi_mesh_cards& cards = data.submesh_cards[i];
        cards.is_mostly_two_sided = two_sided;
        if(i >= data.submesh_sdfs.size() || !data.submesh_sdfs[i].is_sampleable())
        {
            return;
        }
        sdf_source_geometry geometry;
        if(!extract_sdf_source_geometry(data, lod, i, geometry))
        {
            return;
        }
        build_gi_mesh_cards(geometry, two_sided, max_cards, cards);
        card_count += cards.cards.size();
    };
    // A submesh's build takes from milliseconds to tens of seconds, the most triangles the longest, so the builds
    // start in that order, each pool worker pulling the next. Each build runs serially.
    std::vector<uint32_t> face_counts(data.submeshes.size());
    for(size_t i = 0; i < face_counts.size(); ++i)
    {
        face_counts[i] = get_submesh_face_count(data, lod, i);
    }
    poolstl::for_each_costliest_first_par_if(true, face_counts, build_submesh);
    const auto elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start);
    APPLOG_INFO("Built {0} surface cache cards for {1} ({2} submeshes, LOD {3}) in {4:.1f} ms",
                card_count.load(),
                source_name,
                data.submeshes.size(),
                lod,
                elapsed.count());
}

/// The importer settings of the texture whose source is at `source_path`, read without writing: a texture
/// without settings gets the ones a new texture gets.
auto read_texture_importer_settings(const fs::path& source_path) -> texture_importer_meta
{
    asset_meta meta;
    if(load_from_file(source_path.string() + ".meta", meta) && meta.importer)
    {
        if(auto importer = safe_pointer_cast<texture_importer_meta>(meta.importer))
        {
            return *importer;
        }
    }
    return *create_default_texture_importer_meta(source_path);
}

/**
 * @brief Compiles the texture at `key` with `importer`'s settings for `target` into `output`, and its manifest.
 * @param manifest The source's manifest (make_manifest), taken before `importer` was read: a source or settings
 * edit made meanwhile leaves the manifest older than they are, so the next check compiles the texture again.
 */
auto compile_texture_with_importer(const fs::path& key,
                                   const fs::path& output,
                                   const texture_importer_meta& importer,
                                   const texture_target& target,
                                   asset_manifest manifest) -> bool
{
    const auto protocol = fs::extract_protocol(fs::convert_to_protocol(key)).generic_string();
    const auto absolute_path = resolve_input_file(key);
    const auto parameters = resolve_texture_parameters(importer, target);
    manifest.compile_parameters = to_string(parameters);
    // Without its manifest an interrupted compile leaves a file no check takes as current.
    fs::error_code manifest_err;
    fs::remove(get_manifest_path(output), manifest_err);
    bool is_compiled = false;
    fs::error_code err;
    asset_writer::atomic_write_file(
        output,
        [&](const fs::path& temp_output) -> void
        {
            is_compiled = compile_texture_to_file(absolute_path, temp_output, importer, protocol, parameters);
            if(!is_compiled)
            {
                // Without its temp file the write keeps the earlier compiled file instead of a partial one.
                fs::error_code remove_err;
                fs::remove(temp_output, remove_err);
            }
        },
        err);
    if(err || !is_compiled)
    {
        APPLOG_ERROR("Failed compilation of {0} -> {1}{2}",
                     absolute_path.string(),
                     output.filename().string(),
                     err ? fmt::format(" with error: {}", err.message()) : std::string{});
        return false;
    }
    if(!write_manifest(output, manifest))
    {
        APPLOG_ERROR("Failed to write manifest for compiled texture: {0}", output.string());
        return false;
    }
    return true;
}

/// The import settings in @p key's .meta. A meta without them (written before they existed) is given the defaults,
/// and the compile goes on with those: the rewritten .meta may or may not start another compile, so none waits on it.
auto read_or_create_importer(asset_manager& am, const fs::path& key) -> std::shared_ptr<asset_importer_meta>
{
    const auto absolute = fs::resolve_protocol(key).string();
    asset_meta meta;
    if(!load_from_file(absolute, meta) || meta.importer)
    {
        return meta.importer;
    }
    const fs::path input_path = resolve_input_file(key);
    meta.importer = create_default_importer(input_path);
    meta.uid = am.add_asset_info_for_path(input_path, meta, true);
    fs::error_code err;
    asset_writer::atomic_write_file(absolute,
                                    [&](const fs::path& temp) -> void
                                    {
                                        save_to_file(temp.string(), meta);
                                    },
                                    err);
    return meta.importer;
}

} // namespace

auto is_color_space_undecided(const texture_importer_meta& importer, const std::string& key) -> bool
{
    if(importer.colorspace != texture_importer_meta::color_space::automatic ||
       importer.type != texture_importer_meta::texture_type::automatic)
    {
        return false;
    }
    const fs::path source(key);
    return ex::is_image_texture_format(string_utils::to_lower(source.extension().string())) && !is_float_image(source);
}

auto create_default_importer(const fs::path& source_path) -> std::shared_ptr<asset_importer_meta>
{
    const auto extension = source_path.extension().string();
    // A Render Texture is a description the user writes, with nothing to import.
    if(ex::is_image_texture_format(string_utils::to_lower(extension)))
    {
        return create_default_texture_importer_meta(source_path);
    }
    if(ex::is_format<mesh>(extension))
    {
        return std::make_shared<mesh_importer_meta>();
    }
    if(ex::is_format<animation_clip>(extension))
    {
        return std::make_shared<animation_importer_meta>();
    }
    if(ex::is_format<audio_clip>(extension))
    {
        return std::make_shared<audio_importer_meta>();
    }
    return nullptr;
}

template<>
auto compile<gfx::shader>(asset_manager& am, const fs::path& key, const fs::path& output, uint32_t flags) -> bool
{
    return compile_shader(key, output);
}

auto compile_shader(const fs::path& key, const fs::path& output) -> bool
{
    auto absolute_path = resolve_input_file(key);
    auto renderer = gfx::get_renderer_based_on_filename_extension(output.extension().string());
    // Before the source is read: an edit during the compile leaves a manifest the source no longer matches, so it compiles again.
    const auto manifest = make_manifest<gfx::shader>(absolute_path, get_shader_compile_parameters(output));
    if(!compile_eshader_to_file(absolute_path, output, renderer))
    {
        return false;
    }
    if(!write_manifest(output, manifest))
    {
        APPLOG_ERROR("Failed to write manifest for compiled shader: {0}", output.string());
        return false;
    }
    return true;
}

auto is_shader_compiled(const fs::path& key, const fs::path& output) -> bool
{
    return is_compiled_with<gfx::shader>(key, output, get_shader_compile_parameters(output));
}

namespace
{
/// A graph material's generated shaders and the hash of what they compile from: the code, the engine files it includes
/// and the shader format.
struct graph_material_shader_source
{
    std::string text;
    /// Empty for a graph whose World Position Offset moves nothing.
    std::string vertex_text;
    std::string code_hash;
    /// What a draw of this code binds: the compiled material keeps it.
    material_graph_binding binding;
};

/// A fingerprint of files' contents, each on a line, for a code hash: the files are listed and read again only when
/// one of them changed on disk (the list comes from their text, so it is valid as long as they are).
class stamped_fingerprint
{
public:
    /// The fingerprint of the files @p list_files appends to the list it is given.
    template<typename List>
    auto get(const List& list_files) -> std::string
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if(!are_file_stamps_current(stamps_))
        {
            std::vector<fs::path> files;
            list_files(files);
            stamps_.clear();
            fingerprint_.clear();
            for(const auto& file : files)
            {
                stamps_.push_back(make_file_stamp(file));
                fingerprint_ += "\n" + fs::hash_file_fingerprint(file, true);
            }
        }
        return fingerprint_;
    }

private:
    std::mutex mutex_;
    std::vector<file_stamp> stamps_;
    std::string fingerprint_;
};

/// The part of a graph material's code hash the engine shader files it includes give. Every material's check and
/// compile reads it.
auto get_graph_material_includes_fingerprint() -> std::string
{
    static stamped_fingerprint fingerprint;
    return fingerprint.get(
        [](std::vector<fs::path>& files)
        {
            resolve_graph_material_shader_dependencies(files);
        });
}

/// The part of a path hit shader's code hash its main() and what that includes give, beside what every graph
/// material's includes give.
auto get_graph_material_path_hit_fingerprint() -> std::string
{
    static stamped_fingerprint fingerprint;
    return fingerprint.get(
        [](std::vector<fs::path>& files)
        {
            const auto main = fs::resolve_protocol("engine:/data/shaders") / get_material_graph_path_hit_main_include();
            files.push_back(main);
            resolve_dependencies<gfx::shader>(main, files);
        });
}

/// The shader @p options make of @p graph and the hash of its code. Named after no file: materials of the same graph
/// code (Standard materials of other values) generate the same text and hash, so they share the shader's compile and,
/// once loaded, its programs. A Quality Switch is resolved into the code, so a graph without one has the same hash at
/// every quality.
auto make_graph_material_shader_source(const material_graph& graph, const material_graph_compile_options& options)
    -> graph_material_shader_source
{
    graph_material_shader_source source;
    auto compiled = compile_material_graph(graph, options);
    source.binding = make_material_graph_binding(compiled);
    source.text = std::move(compiled.shader);
    source.vertex_text = std::move(compiled.vertex_shader);
    std::string hashed = source.text + source.vertex_text;
    hashed += fmt::format("\nshader format {}", ex::get_format_version<gfx::shader>());
    hashed += get_graph_material_includes_fingerprint();
    if(options.is_path_hit)
    {
        hashed += get_graph_material_path_hit_fingerprint();
    }
    source.code_hash = fs::hash_bytes_fingerprint(hashed.data(), hashed.size());
    return source;
}

/// The G-buffer shader of graph material @p mat at @p quality.
auto make_graph_material_shader_source(const graph_material& mat, material_graph_quality quality = material_graph_quality::high)
    -> graph_material_shader_source
{
    material_graph_compile_options options;
    options.quality = quality;
    return make_graph_material_shader_source(mat.get_graph(), options);
}

/// The name a graph material's generated shader compiles under, beside the material: shaderc takes the stage from its
/// fs_ prefix (vs_ for the vertex shader), the code's own includes are looked for in its folder first, and compile
/// messages name it.
auto get_graph_material_shader_name(const fs::path& material_path, const char* stage_prefix = "fs_") -> fs::path
{
    return material_path.parent_path() / (stage_prefix + material_path.filename().string());
}

/// Whether @p output holds the code of @p code_hash, compiled for its renderer as a compile would compile it now. The
/// record of a compile that failed (no variants) does not count.
auto is_graph_material_shader_current(const fs::path& output, const std::string& code_hash) -> bool
{
    fs::error_code ec;
    compiled_graph_material_shader_header header;
    return fs::exists(output, ec) && load_header_from_file_bin(output.string(), header) && header.code_hash == code_hash &&
           header.compile_parameters == get_shader_compile_parameters(output) && header.has_variants;
}

/// Writes @p compiled to @p output in place of what it held; false with the error logged when it cannot.
auto write_graph_material_shader(const fs::path& output, const compiled_graph_material_shader& compiled) -> bool
{
    fs::error_code ec;
    asset_writer::atomic_write_file(output,
                                    [&](const fs::path& temp_output) -> void
                                    {
                                        save_to_file_bin(temp_output.string(), compiled);
                                    },
                                    ec);
    if(ec)
    {
        APPLOG_ERROR("Failed writing the material shader {0}: {1}", output.string(), ec.message());
        return false;
    }
    return true;
}

/**
 * @brief The graph material shader files this session compiled, by what they were compiled from (code hash and
 * compile parameters): a material of the same code (a Standard material of other values) takes a copy of one rather
 * than running the compiler again.
 */
struct compiled_graph_shader_index
{
    std::mutex mutex;
    std::unordered_map<std::string, fs::path> files;
};

auto get_compiled_graph_shader_index() -> compiled_graph_shader_index&
{
    static compiled_graph_shader_index index;
    return index;
}

auto make_graph_shader_identity(const std::string& code_hash, const fs::path& output) -> std::string
{
    return code_hash + "|" + get_shader_compile_parameters(output);
}

/// Notes that @p output holds the shader of @p code_hash, compiled for its renderer.
void remember_graph_material_shader(const std::string& code_hash, const fs::path& output)
{
    auto& index = get_compiled_graph_shader_index();
    const auto identity = make_graph_shader_identity(code_hash, output);
    std::lock_guard<std::mutex> lock(index.mutex);
    index.files[identity] = output;
}

/// Writes to @p output the shader of @p code_hash another material compiled this session; false when there is none,
/// or its file holds other code by now.
auto copy_graph_material_shader_of_same_code(const std::string& code_hash, const fs::path& output) -> bool
{
    auto& index = get_compiled_graph_shader_index();
    const auto identity = make_graph_shader_identity(code_hash, output);
    fs::path compiled_file;
    {
        std::lock_guard<std::mutex> lock(index.mutex);
        const auto found = index.files.find(identity);
        if(found == index.files.end())
        {
            return false;
        }
        compiled_file = found->second;
    }
    compiled_graph_material_shader compiled;
    return compiled_file != output && is_graph_material_shader_current(compiled_file, code_hash) &&
           load_from_file_bin(compiled_file.string(), compiled) && compiled.code_hash == code_hash &&
           !compiled.variants.empty() && write_graph_material_shader(output, compiled);
}

/// Compiles @p source, the shader of the graph material at @p material_path, into @p output for its renderer.
auto compile_graph_material_shader_source(const fs::path& material_path,
                                          const graph_material_shader_source& source,
                                          const fs::path& output) -> bool
{
    if(is_graph_material_shader_current(output, source.code_hash))
    {
        // Compiled in an earlier session: other materials of the same code copy it from here.
        remember_graph_material_shader(source.code_hash, output);
        return true;
    }
    if(copy_graph_material_shader_of_same_code(source.code_hash, output))
    {
        return true;
    }
    const auto shader_name = get_graph_material_shader_name(material_path);
    fs::error_code ec;
    fs::create_directories(output.parent_path(), ec);
    const auto renderer = gfx::get_renderer_based_on_filename_extension(output.extension().string());
    compiled_graph_material_shader compiled{source.code_hash, get_shader_compile_parameters(output), {}, {}};
    const auto vertex_shader_name = get_graph_material_shader_name(material_path, "vs_");
    const bool is_compiled =
        compile_shader_text(shader_name, source.text, renderer, output.parent_path(), compiled.variants) &&
        (source.vertex_text.empty() ||
         compile_shader_text(vertex_shader_name, source.vertex_text, renderer, output.parent_path(), compiled.vertex_variants));
    if(!is_compiled)
    {
        // Recorded with no variants: the material draws as a default one. The editor tries again at its next start
        // (the failure may have been the compiler's, not the code's), or when the code changes.
        compiled.variants.clear();
        compiled.vertex_variants.clear();
    }
    if(!write_graph_material_shader(output, compiled) || !is_compiled)
    {
        return false;
    }
    remember_graph_material_shader(source.code_hash, output);
    return true;
}

/// The graph material at @p key as its source holds it; null for another material or none.
auto load_graph_material_source(const fs::path& key) -> std::shared_ptr<graph_material>
{
    std::shared_ptr<material> loaded;
    load_from_file(resolve_input_file(key).string(), loaded);
    return safe_pointer_cast<graph_material>(loaded);
}

/// Gives graph material @p mat the hash of its generated code and compiles the code beside the compiled material at
/// @p output, for the renderer the editor draws with.
void compile_graph_material_shaders(const fs::path& material_path, const fs::path& output, graph_material& mat)
{
    const auto source = make_graph_material_shader_source(mat);
    mat.set_shader_hash(source.code_hash);
    // The renderer the editor draws with, before the compiled material is written: its reload finds the shader there.
    // A deploy compiles the renderers it ships (deployment::cook_shader_variants).
    if(compiles_shaders_for_current_renderer())
    {
        const auto& renderer = gfx::get_current_renderer_filename_extension();
        compile_graph_material_shader_source(material_path, source, get_graph_material_shader_file(output.string(), renderer));
    }
}
} // namespace

auto compile_shader_text(const fs::path& shader_name,
                         const std::string& text,
                         bgfx::RendererType::Enum renderer,
                         const fs::path& temp_dir,
                         std::vector<compiled_shader_variant>& variants,
                         std::string* error) -> bool
{
    const auto stage = get_shader_stage(shader_name.stem().string());
    eshader_file file;
    std::string parse_error;
    if(!stage)
    {
        parse_error = "the name must start with vs_, fs_ or cs_, which gives the shader's stage";
    }
    if(!stage || !parse_eshader_file(text, *stage, file, parse_error))
    {
        APPLOG_ERROR("Failed compilation of {0} with error: {1}", shader_name.string(), parse_error);
        if(error != nullptr)
        {
            *error = parse_error;
        }
        return false;
    }
    // Generated code lives in no folder: its includes are the engine's, never a project file of the same name.
    return compile_eshader_variants(shader_name, file, temp_dir, renderer, fs::to_utf8_string(get_engine_shader_folder()), variants, error);
}

auto compile_graph_material_shader(const fs::path& key, const fs::path& output, material_graph_quality quality) -> bool
{
    const auto mat = load_graph_material_source(key);
    if(!mat)
    {
        APPLOG_ERROR("{0} is not a material graph, so it has no shader to compile.", key.generic_string());
        return false;
    }
    const auto material_path = resolve_input_file(key);
    return compile_graph_material_shader_source(material_path, make_graph_material_shader_source(*mat, quality), output);
}

auto get_graph_material_path_hit_shader_file(const std::string& compiled_material_path, const std::string& renderer_extension)
    -> std::string
{
    return get_graph_material_shader_file(compiled_material_path, ".path_hit" + renderer_extension);
}

namespace
{
/// Ends the name of the file get_missing_textures_file names.
constexpr const char* MISSING_TEXTURES_EXTENSION = ".missing_textures";
} // namespace

auto is_editor_only_compiled_file(const fs::path& file) -> bool
{
    return file.extension() == traced_mesh_extension || file.stem().extension() == ".path_hit" ||
           file.extension() == MISSING_TEXTURES_EXTENSION;
}

auto get_missing_textures_file(const std::string& compiled_mesh_path) -> std::string
{
    return compiled_mesh_path + MISSING_TEXTURES_EXTENSION;
}

auto read_missing_textures(const std::string& compiled_mesh_path) -> std::vector<std::string>
{
    std::ifstream file(get_missing_textures_file(compiled_mesh_path));
    std::vector<std::string> textures;
    for(std::string line; std::getline(file, line);)
    {
        if(!line.empty())
        {
            textures.push_back(std::move(line));
        }
    }
    return textures;
}

auto compile_graph_material_path_hit_shader(const material_graph& graph,
                                            const fs::path& output,
                                            std::vector<compiled_shader_variant>& variants) -> bool
{
    material_graph_compile_options options;
    options.is_path_hit = true;
    const auto source = make_graph_material_shader_source(graph, options);
    // Named after its file: the compile's messages say which material's hits it shades.
    if(!compile_graph_material_shader_source(output, source, output))
    {
        return false;
    }
    compiled_graph_material_shader compiled;
    if(!load_from_file_bin(output.string(), compiled) || compiled.code_hash != source.code_hash)
    {
        APPLOG_ERROR("The path tracer's shader {0} could not be read back after its compile.", output.string());
        return false;
    }
    variants = std::move(compiled.variants);
    return !variants.empty();
}

auto compiles_shaders_for_current_renderer() -> bool
{
    return bgfx::getRendererType() != bgfx::RendererType::Noop &&
           gfx::get_renderer_platform_supported_filename_extensions().contains(gfx::get_current_renderer_filename_extension());
}

auto is_graph_material_shader_compiled(const fs::path& key, const fs::path& output, material_graph_quality quality) -> bool
{
    const auto mat = load_graph_material_source(key);
    return mat && is_graph_material_shader_current(output, make_graph_material_shader_source(*mat, quality).code_hash);
}

auto cook_graph_material(const fs::path& key, const fs::path& output, material_graph_quality quality) -> bool
{
    // The compiled material as the editor wrote it (its base values, the copies of its functions), with the code of
    // the cooked quality in place of the editor's.
    const auto compiled_path = asset_reader::resolve_compiled_path(key.generic_string());
    std::shared_ptr<material> loaded;
    fs::error_code ec;
    if(fs::exists(compiled_path, ec))
    {
        load_from_file_bin(compiled_path.string(), loaded);
    }
    const auto mat = safe_pointer_cast<graph_material>(loaded);
    if(!mat)
    {
        APPLOG_ERROR("{0} has no compiled material graph to cook; compile it in the editor first.", key.generic_string());
        return false;
    }
    auto source = make_graph_material_shader_source(*mat, quality);
    mat->set_compiled_code(std::move(source.code_hash), std::move(source.binding));
    fs::create_directories(output.parent_path(), ec);
    asset_writer::atomic_write_file(output,
                                    [&](const fs::path& temp) -> void
                                    {
                                        save_to_file_bin(temp.string(), loaded);
                                    },
                                    ec);
    if(ec)
    {
        APPLOG_ERROR("Failed writing the cooked material {0}: {1}", output.string(), ec.message());
        return false;
    }
    return true;
}

template<>
auto read_importer<gfx::texture>(asset_manager& am, const fs::path& key) -> std::shared_ptr<asset_importer_meta>
{
    return read_or_create_importer(am, key);
}

namespace
{
/// Whether @p key names a Render Texture: a source key or path, or its .meta, as the asset watcher passes it.
auto is_render_texture_source(const fs::path& key) -> bool
{
    return is_render_texture_key(resolve_input_file(key).generic_string());
}

/// Compiles the Render Texture at @p key: its description, read from the text the user writes, saved as the compiled
/// file the loader makes the texture from.
auto compile_render_texture(const fs::path& key, const fs::path& output) -> bool
{
    APP_SCOPE_PERF("Compile Render Texture");
    const auto input = resolve_input_file(key);
    // Before the description is read, so a change made while it compiles compiles again.
    auto manifest = make_manifest<gfx::texture>(input);
    render_texture_desc desc;
    if(!load_from_file(input.string(), desc))
    {
        APPLOG_ERROR("The render texture {0} did not load from {1}.", key.generic_string(), input.string());
        return false;
    }
    fs::error_code err;
    asset_writer::atomic_write_file(output,
                                    [&](const fs::path& temp) -> void
                                    {
                                        save_to_file_bin(temp.string(), desc);
                                    },
                                    err);
    if(err)
    {
        APPLOG_ERROR("Failed compilation of {0} -> {1} with error: {2}", input.string(), output.filename().string(),
                     err.message());
        return false;
    }
    return write_manifest(output, manifest);
}
} // namespace

template<>
auto compile<gfx::texture>(asset_manager& am, const fs::path& key, const fs::path& output, uint32_t flags) -> bool
{
    if(is_render_texture_source(key))
    {
        return compile_render_texture(key, output);
    }
    APP_SCOPE_PERF("Compile Texture");
    // Before the importer settings are read (compile_texture_with_importer).
    auto manifest = make_manifest<gfx::texture>(resolve_input_file(key));
    const auto importer = safe_pointer_cast<texture_importer_meta>(read_importer<gfx::texture>(am, key));
    if(!importer)
    {
        return true;
    }
    return compile_texture_with_importer(key, output, *importer, get_editor_texture_target_for(key), std::move(manifest));
}

auto compile_texture_for_target(const fs::path& key, const fs::path& output, const texture_target& target) -> bool
{
    APP_SCOPE_PERF("Compile Texture For Target");
    // Before the importer settings are read (compile_texture_with_importer).
    auto manifest = make_manifest<gfx::texture>(resolve_input_file(key));
    const auto importer = read_texture_importer(key);
    fs::error_code err;
    fs::create_directories(output.parent_path(), err);
    return compile_texture_with_importer(key, output, importer, target, std::move(manifest));
}

auto get_texture_parameters(const fs::path& key, const texture_target& target) -> texture_compile_parameters
{
    return resolve_texture_parameters(read_texture_importer(key), target);
}

auto get_editor_texture_compile_parameters(const fs::path& key) -> std::string
{
    // A Render Texture compiles from its description alone.
    if(is_render_texture_source(key))
    {
        return {};
    }
    return to_string(get_texture_parameters(key, get_editor_texture_target_for(key)));
}

auto read_texture_importer(const fs::path& key) -> texture_importer_meta
{
    return read_texture_importer_settings(resolve_input_file(key));
}

auto read_audio_importer(const fs::path& key) -> audio_importer_meta
{
    asset_meta meta;
    if(load_from_file(resolve_input_file(key).string() + ".meta", meta) && meta.importer)
    {
        if(auto importer = safe_pointer_cast<audio_importer_meta>(meta.importer))
        {
            return *importer;
        }
    }
    return {};
}

auto is_texture_compiled_for_target(const fs::path& key, const fs::path& output, const texture_target& target) -> bool
{
    return is_texture_compiled_with(key, output, get_texture_parameters(key, target));
}

auto is_texture_compiled_with(const fs::path& key, const fs::path& output, const texture_compile_parameters& parameters) -> bool
{
    return is_compiled_with<gfx::texture>(key, output, to_string(parameters));
}

template<>
auto compile<material>(asset_manager& am, const fs::path& key, const fs::path& output, uint32_t flags) -> bool
{
    APP_SCOPE_PERF("Compile Material");
    auto absolute_path = resolve_input_file(key);

    std::string str_input = absolute_path.string();

    fs::error_code err;

    std::shared_ptr<material> material;
    {
        load_from_file(str_input, material);
        if(auto graph = safe_pointer_cast<graph_material>(material))
        {
            // The compiled material keeps the functions its graph calls: a game has none of their files.
            if(!graph->copy_functions())
            {
                APPLOG_WARNING("{} calls a material function that has no file; it reads 0 there.", str_input);
            }
            // A shader that does not compile leaves the material drawing as a default one; the material still compiles.
            compile_graph_material_shaders(absolute_path, output, *graph);
        }

        asset_writer::atomic_write_file(output, [&](const fs::path& temp) -> void
        {
            save_to_file_bin(temp.string(), material);
        }, err);
    }

    if(err)
    {
        APPLOG_ERROR("Failed compilation of {0} -> {1} with error: {2}", 
            str_input, output.filename().string(), err.message());
        return false;
    }

    if(!write_manifest_file<unravel::material>(absolute_path, output))
    {
        APPLOG_ERROR("Failed to write manifest for compiled material: {0}", output.string());
        return false;
    }

    return true;
}

template<>
auto read_importer<mesh>(asset_manager& am, const fs::path& key) -> std::shared_ptr<asset_importer_meta>
{
    APP_SCOPE_PERF("Read Mesh Importer");
    return read_or_create_importer(am, key);
}

template<>
auto compile<mesh>(asset_manager& am, const fs::path& key, const fs::path& output, uint32_t flags) -> bool
{
    APP_SCOPE_PERF("Compile Mesh");
    // Try to import first.
    auto importer = safe_pointer_cast<mesh_importer_meta>(read_importer<mesh>(am, key));
    if(!importer)
    {
        return true;
    }

    auto absolute_path = resolve_input_file(key);

    std::string str_input = absolute_path.string();

    fs::path file = absolute_path.stem();
    fs::path dir = absolute_path.parent_path();

    mesh::load_data data;
    std::vector<animation_clip> animations;
    std::vector<importer::imported_material> materials;
    std::vector<importer::imported_texture> textures;
    std::vector<std::string> missing_textures;
    // load_mesh_data_from_file waits for multi-file companions (.gltf/.bin, .obj/.mtl)
    // before Assimp runs, so incomplete copies cannot produce empty mesh buffers.
    if(!importer::load_mesh_data_from_file(am, absolute_path, *importer, data, animations, materials, textures, &missing_textures))
    {
        APPLOG_ERROR("Failed compilation of {0}", str_input);
        return false;
    }
    // A source without meshes to import (an animation-only file, or Import Meshes off) compiles to
    // its clips, its materials and a model without geometry.
    const bool has_geometry = !data.submeshes.empty();
    if(!has_geometry)
    {
        APPLOG_INFO("{0} has no meshes to import. Its animation clips and materials are compiled alone.", str_input);
    }
    // Never write a manifest / "successful" compile for meshes without vertices. That happens when a
    // multi-file source (.gltf + .bin) was observed before companions finished copying.
    else if(data.vertex_data.empty())
    {
        APPLOG_ERROR("Failed compilation of {0}: imported mesh has no vertex data "
                     "(source companions may still be incomplete)",
                     str_input);
        return false;
    }
    // IMPORTANT:
    // For skinned meshes, the skin binding step can duplicate vertices and rewrite triangle indices
    // to ensure a consistent bone palette per submesh. LODs must be generated AFTER this rewrite,
    // otherwise the stored LOD index buffers will reference the wrong vertices at runtime.
    if(data.skin_data.has_bones())
    {
        APP_SCOPE_PERF("Apply Skin to Load Data");
        if(!mesh::apply_skin_to_load_data(data))
        {
            APPLOG_ERROR("Failed to apply skinning data before generating LODs for {0}", str_input);
            return false;
        }
    }
    // The leaf cards, read from the full-detail triangles (the levels leave them as they are), where the canopy or the
    // GI reads them. The canopy is baked before the levels, so they and the pieces Preserve Area grows carry its bent
    // normals.
    const bool preserves_area = importer->model.generate_lods && importer->model.lod_preserve_area;
    const bool has_canopy = has_geometry && mesh::can_bake_canopy(data);
    const auto card_submeshes =
        has_canopy || (has_geometry && preserves_area) ? mesh::find_card_submeshes(data) : std::vector<bool>{};
    if(has_canopy)
    {
        APP_SCOPE_PERF("Bake Canopy");
        mesh::bake_canopy(data, card_submeshes, importer->model.canopy_normals);
    }
    // Generate LODs offline during compilation (no GPU buffers created)
    if(importer->model.generate_lods && has_geometry)
    {
        // Use custom LOD configs if provided, otherwise use defaults
        auto lod_configs = mesh::generate_default_lod_configs(data, importer->model.lod_target_error);
        if(!lod_configs.empty())
        {
            APP_SCOPE_PERF("Generate LODs for Load Data");
            lod_options options;
            options.preserve_area = importer->model.lod_preserve_area;
            mesh::generate_lods_for_load_data(data, lod_configs, options);
        }
    }
    // Preserve Area grows the leaf cards of every generated level, so the GI reads those submeshes at full detail: their
    // distance fields and surface cards follow the plant as it is drawn near, not its far stand-in.
    const auto full_detail_submeshes = preserves_area ? card_submeshes : std::vector<bool>{};
    const auto get_gi_lod = [&full_detail_submeshes](size_t submesh, uint32_t lod) -> uint32_t
    {
        return submesh < full_detail_submeshes.size() && full_detail_submeshes[submesh] ? 0u : lod;
    };
    // Bake the GI distance field from the final LOD0 topology. This runs after skinning and
    // LOD generation because both can rewrite the vertex and index buffers; baking earlier
    // would produce a field that no longer matches the geometry that ships.
    if(importer->sdf.generate_sdf && has_geometry)
    {
        APPLOG_INFO("Baking SDF for {0}", str_input);
        APP_SCOPE_PERF("Bake Mesh SDF");
        mesh_sdf_bake_settings sdf_settings;
        sdf_settings.target_voxel_size = importer->sdf.target_voxel_size;
        sdf_settings.resolution = importer->sdf.resolution;
        sdf_settings.min_voxel_size = importer->sdf.min_voxel_size;
        sdf_settings.max_voxel_size = importer->sdf.max_voxel_size;
        sdf_settings.max_total_voxels = importer->sdf.max_total_voxels;
        sdf_settings.two_sided = importer->sdf.two_sided;
        sdf_settings.two_sided_thickness = importer->sdf.two_sided_thickness;
        sdf_settings.max_component_spread = importer->sdf.max_component_spread;
        // One field PER SUBMESH, in submesh order. Submeshes are drawn at their own node
        // transforms, so a single field covering the whole mesh could only be placed correctly
        // for one of them; the GI registration relies on this indexing to match.
        data.submesh_sdfs.assign(data.submeshes.size(), mesh_sdf{});
        data.submesh_sdf_coarse_mips.assign(data.submeshes.size(), std::vector<mesh_sdf>{});

        // data.lods holds the GENERATED levels only -- LOD 0 is the base topology in
        // triangle_data -- so the valid request range is [0, lods.size()] and a mesh that
        // generated fewer levels than asked for takes the coarsest one it has. Clamping rather
        // than rejecting matters because the request means "cheaper": answering an unavailable
        // level with full detail would be the most expensive possible reading of it.
        const uint32_t lod_index = math::min<uint32_t>(importer->sdf.lod_index, uint32_t(data.lods.size()));
        // The parallelism goes either outside this loop or inside each bake, never both: a
        // nested poolstl range would wait on work queued behind its own pool thread and
        // deadlock (see sdf_bake_threading).
        //
        // Which one wins depends on the model. With submeshes enough to fill the pool, running
        // them in parallel and each bake serially is much better, because one small bake cannot
        // fill the pool by itself and pays dispatch overhead per submesh. With fewer, that
        // leaves threads idle, so the split reverses and each bake gets the whole pool -- a
        // single-submesh prop is the common case and must not lose its parallelism.
        const size_t worker_count = math::max<size_t>(std::thread::hardware_concurrency(), 1u);
        const bool parallel_submeshes = data.submeshes.size() >= worker_count;
        const auto threading =
            parallel_submeshes ? sdf_bake_threading::serial : sdf_bake_threading::parallel;

        /// What a submesh's material says about the field that represents it.
        struct sdf_material_traits
        {
            ///< Translucent. The surface transmits light, so a field that occludes it is a lie:
            ///< glass, water and blended decal cards would each block GI outright.
            bool is_translucent = false;
            ///< Rendered with culling off, which is how cards and sheets are authored. Such a
            ///< surface has no interior for the sign to describe, so it wants the unsigned shell
            ///< path even when its topology happens to close.
            bool is_two_sided = false;
        };
        // Resolved once per data group rather than per submesh: several submeshes share a material,
        // and the lookups below run inside a parallel range where a shared_ptr cast per submesh
        // would be pure repeat work.
        //
        // Alpha CUTOUT is deliberately absent from this table. A masked surface is opaque wherever
        // it is not discarded -- foliage, fences, grates -- so it occludes and belongs in the field;
        // only true blending transmits.
        std::vector<sdf_material_traits> material_traits(materials.size());
        for(size_t m = 0; m < materials.size(); ++m)
        {
            const auto& mat = materials[m].mat;
            if(!mat)
            {
                continue;
            }
            material_traits[m].is_two_sided = mat->get_cull_type() == cull_type::none;
            const auto* graph = mat->safe_cast<graph_material>();
            material_traits[m].is_translucent = graph != nullptr && graph->is_translucent();
        }
        // A data group with no entry in the table (a mesh whose materials failed to import) falls
        // through to the asset-level settings.
        const auto get_material_traits = [&](size_t submesh_index) -> sdf_material_traits
        {
            const uint32_t data_group = data.submeshes[submesh_index].data_group_id;
            return data_group < material_traits.size() ? material_traits[data_group] : sdf_material_traits{};
        };
        // Counted for the summary: a submesh that vanishes from GI has to say why, or the only
        // symptom is light behaving oddly somewhere else in the level.
        std::atomic<uint64_t> translucent_submesh_count{0};
        std::atomic<uint64_t> two_sided_by_material_count{0};

        // Junk geometry is worth a number rather than silence: a submesh made ENTIRELY of slivers
        // renders nothing and now bakes nothing, so without this it would simply be absent from GI
        // with no trace of why.
        std::atomic<uint64_t> discarded_triangles{0};
        // Counted up front rather than inside the loop: the flag is static data, and the summary
        // below needs the number whether or not anything else baked.
        const size_t skinned_submesh_count = size_t(std::count_if(data.submeshes.begin(),
                                                                  data.submeshes.end(),
                                                                  [](const mesh::submesh& sub)
                                                                  {
                                                                      return sub.skinned;
                                                                  }));
        // One slot per submesh, each written by exactly one task, so this needs no synchronisation.
        std::vector<sdf_component_summary> component_summaries(data.submeshes.size());
        // Whether each submesh ASKED for a two-sided field (asset setting or material), so a shell the
        // bake chose on its own can be told apart from one that was requested. One slot per task.
        std::vector<uint8_t> requested_two_sided(data.submeshes.size(), 0u);
        // A bake takes from milliseconds to tens of seconds, so the bakes start costliest first and,
        // across submeshes, each pool worker pulls the next. The baker estimates the cost from the grid
        // the submesh's bounds get under its sidedness and from its triangles at the baked LOD.
        std::vector<double> bake_costs(data.submeshes.size());
        for(size_t i = 0; i < bake_costs.size(); ++i)
        {
            mesh_sdf_bake_settings submesh_settings = sdf_settings;
            submesh_settings.two_sided = submesh_settings.two_sided || get_material_traits(i).is_two_sided;
            bake_costs[i] = estimate_mesh_sdf_bake_cost(data.submeshes[i].bbox,
                                                        get_submesh_face_count(data, get_gi_lod(i, lod_index), i),
                                                        submesh_settings);
        }
        poolstl::for_each_costliest_first_par_if(
            parallel_submeshes,
            bake_costs,
            [&](size_t i)
            {
                // Skinned submeshes are refused a field. The bake reads bind-pose
                // vertices and skinning rewrites the surface every frame, so the field
                // could only ever occlude as a rigid bind-pose statue pinned to the
                // entity's root transform -- wrong shape, wrong place. Deforming
                // geometry still receives GI through the screen-space resolve; it just
                // does not contribute occlusion or bounce, the same contract every
                // SDF/voxel GI ships with. Mirrored at runtime in
                // surface_cache_system::update_world for assets compiled before this.
                if(data.submeshes[i].skinned)
                {
                    return;
                }
                // The material this submesh is drawn with decides two things about its field, and
                // both are properties of the SURFACE rather than of the mesh, so neither is
                // recoverable from the triangles.
                const sdf_material_traits traits = get_material_traits(i);
                if(traits.is_translucent)
                {
                    // No field at all. A blended surface that occludes is worse than one that is
                    // absent: absent costs the bounce it would have contributed, present blocks
                    // every bounce that should have passed through it.
                    ++translucent_submesh_count;
                    return;
                }
                sdf_source_geometry sdf_geometry;
                const bool extracted = extract_sdf_source_geometry(data, get_gi_lod(i, lod_index), i, sdf_geometry);
                discarded_triangles += sdf_geometry.discarded_triangles;
                if(!extracted)
                {
                    return;
                }
                component_summaries[i] = summarize_connected_components(sdf_geometry);
                // Per submesh, so a kitbash keeps the signed path on its solid sections while only
                // its card sections take the shell. The asset-level flag still forces every
                // submesh, and the baker's own topology fallback still fires underneath both.
                mesh_sdf_bake_settings submesh_settings = sdf_settings;
                if(traits.is_two_sided && !submesh_settings.two_sided)
                {
                    submesh_settings.two_sided = true;
                    ++two_sided_by_material_count;
                }
                requested_two_sided[i] = submesh_settings.two_sided ? 1u : 0u;
                // The whole chain, not just the finest level. The coarser ones exist so the
                // runtime atlas can fall back to a level that FITS rather than dropping the
                // submesh out of GI, and they cost about a third extra to bake because each
                // holds roughly a quarter of the bricks of the one above.
                std::vector<mesh_sdf> chain;
                if(!bake_mesh_sdf_mips(sdf_geometry, submesh_settings, chain, mesh_sdf::mip_count, threading))
                {
                    return;
                }
                data.submesh_sdfs[i] = std::move(chain.front());
                data.submesh_sdf_coarse_mips[i].assign(std::make_move_iterator(chain.begin() + 1),
                                                       std::make_move_iterator(chain.end()));
            });
        // Totalled after the loop rather than inside it, so the reported numbers do not depend
        // on thread interleaving and the loop needs no atomics. A bake only succeeds when it
        // produced at least one surface brick, so that is the test for "this submesh baked".
        size_t baked_count = 0;
        size_t surface_bricks = 0;
        size_t memory_bytes = 0;
        bool any_two_sided_fallback = false;
        // An unsigned shell cannot be thinner than the voxel that stores it, so the bake floors it
        // at one voxel. On a large submesh that floor lands far above the authored thickness and
        // the shell stops being a surface skin, which is the failure worth naming: see the warning
        // below.
        struct dilated_shell_report
        {
            size_t submesh_index = 0;
            float extent = 0.0f;
            float field_extent = 0.0f;
            float voxel_size = 0.0f;
            float thickness = 0.0f;
            bool is_oversized = false;
            uint32_t component_count = 0;
            float largest_component_extent = 0.0f;
            float sparsity = 0.0f;
        };
        size_t scattered_submesh_count = 0;
        size_t scattered_bricks = 0;
        std::vector<dilated_shell_report> dilated_shells;
        // A field is padded outward from its submesh by a few voxels on every side, so it is always
        // somewhat larger than the geometry. Several TIMES larger means the field is not sized to the
        // submesh at all, which is a different failure from a coarse voxel and has to be told apart
        // from it -- a compact submesh cannot legitimately produce a field spanning its whole model.
        constexpr float oversized_field_ratio = 4.0f;
        // A submesh spread over more than this many times its largest connected piece cannot get a
        // voxel fine enough to resolve that piece, since the voxel is the SPREAD divided by a fixed
        // count. Four is deliberately permissive: a couple of parts side by side is normal authoring,
        // while the cases that break tracing measure in the hundreds or thousands.
        constexpr float sparse_submesh_ratio = 4.0f;
        // Submeshes the bake REFUSED for being unresolvable. They have no field, so the loop below
        // skips them, and without their own list a refusal would look exactly like a submesh that
        // simply has no geometry -- silence being the one outcome worse than the phantom it replaced.
        std::vector<dilated_shell_report> refused_sparse;
        for(size_t i = 0; i < data.submesh_sdfs.size(); ++i)
        {
            const auto& field = data.submesh_sdfs[i];
            const uint32_t bricks = field.get_surface_brick_count();
            if(bricks == 0)
            {
                const auto& refused = component_summaries[i];
                if(refused.get_sparsity() > sdf_settings.max_component_spread &&
                   sdf_settings.max_component_spread > 0.0f)
                {
                    refused_sparse.push_back({i,
                                              refused.bounds_extent,
                                              0.0f,
                                              0.0f,
                                              0.0f,
                                              false,
                                              refused.component_count,
                                              refused.largest_component_extent,
                                              refused.get_sparsity()});
                }
                continue;
            }
            surface_bricks += bricks;
            memory_bytes += field.get_memory_usage();
            any_two_sided_fallback = any_two_sided_fallback || (field.is_two_sided && requested_two_sided[i] == 0u);
            const math::vec3 field_dimensions = field.bounds.get_dimensions();
            const float field_extent =
                math::max(field_dimensions.x, math::max(field_dimensions.y, field_dimensions.z));
            const math::vec3 submesh_dimensions = (i < data.submeshes.size() && data.submeshes[i].bbox.is_populated())
                                                      ? data.submeshes[i].bbox.get_dimensions()
                                                      : field_dimensions;
            const float submesh_extent =
                math::max(submesh_dimensions.x, math::max(submesh_dimensions.y, submesh_dimensions.z));
            const bool is_oversized =
                submesh_extent > 0.0f && field_extent > submesh_extent * oversized_field_ratio;
            const bool is_dilated =
                field.is_two_sided && field.two_sided_thickness > sdf_settings.two_sided_thickness;
            // Sparsity is tested independently of the other two because it produces an unusable
            // field WITHOUT tripping either: the field is sized correctly to its submesh, so the
            // oversized check sees nothing wrong, and a closed submesh has no shell to dilate. A
            // scatter of small closed parts is exactly that case, and it is a common way for an
            // artist to group geometry.
            const auto& summary = component_summaries[i];
            const bool is_sparse = summary.get_sparsity() > sparse_submesh_ratio;
            if(is_sparse)
            {
                // What the scattered submeshes actually COST, not just how many there are. This is
                // the number that decides whether tightening Max Scatter is enough on its own or
                // whether the atlas is genuinely short: a scene whose scattered submeshes hold most
                // of its bricks is one bad export away from fitting, not one short of memory.
                ++scattered_submesh_count;
                scattered_bricks += bricks;
            }
            if(is_dilated || is_oversized || is_sparse)
            {
                // The submesh's own extent, the field's extent and the voxel are reported together
                // because they separate three failures that look identical in the viewport and have
                // completely different fixes: a field far larger than its submesh is not sized to it
                // at all; a submesh far larger than the geometry it draws groups scattered parts and
                // must be split; and a submesh whose extents all agree is merely under-resolved.
                dilated_shells.push_back({i,
                                          submesh_extent,
                                          field_extent,
                                          field.voxel_size,
                                          field.two_sided_thickness,
                                          is_oversized,
                                          summary.component_count,
                                          summary.largest_component_extent,
                                          summary.get_sparsity()});
            }
            ++baked_count;
        }
        std::sort(dilated_shells.begin(),
                  dilated_shells.end(),
                  [](const dilated_shell_report& lhs, const dilated_shell_report& rhs)
                  {
                      // Oversized fields first regardless of shell: a field not sized to its submesh
                      // is a defect, while a thick shell is usually just a coarse setting.
                      if(lhs.is_oversized != rhs.is_oversized)
                      {
                          return lhs.is_oversized;
                      }
                      // Then by sparsity, which is very nearly how many times too coarse the voxel
                      // is, and therefore ranks by how unusable the field is rather than by size.
                      if(lhs.sparsity != rhs.sparsity)
                      {
                          return lhs.sparsity > rhs.sparsity;
                      }
                      return lhs.thickness > rhs.thickness;
                  });
        if(!refused_sparse.empty())
        {
            std::sort(refused_sparse.begin(),
                      refused_sparse.end(),
                      [](const dilated_shell_report& lhs, const dilated_shell_report& rhs)
                      {
                          return lhs.sparsity > rhs.sparsity;
                      });
            APPLOG_WARNING("  {0}: {1} submeshes were NOT given a distance field. Their geometry "
                           "is scattered so widely that the voxel -- which comes from the bounds, "
                           "not from the parts -- cannot resolve the parts at all, and the field "
                           "would have traced as a solid block the size of the spread. They do not "
                           "occlude or bounce light. Split them by location rather than by "
                           "material to get them back.",
                           str_input,
                           refused_sparse.size());
            constexpr size_t max_reported_refusals = 5;
            const size_t reported = math::min(refused_sparse.size(), max_reported_refusals);
            for(size_t i = 0; i < reported; ++i)
            {
                const auto& entry = refused_sparse[i];
                APPLOG_WARNING("    submesh {0}: {1} piece(s), largest {2:.2f}, spread over {3:.2f} "
                               "({4:.0f}x)",
                               entry.submesh_index,
                               entry.component_count,
                               entry.largest_component_extent,
                               entry.extent,
                               entry.sparsity);
            }
        }
        // Logged outside the baked_count gate: a character whose submeshes are ALL skinned bakes
        // nothing at all, and that asset is exactly the one whose absence from GI needs a reason
        // on record -- it renders perfectly normally, so nothing else will ever say why.
        if(skinned_submesh_count > 0)
        {
            APPLOG_INFO("  {0}: {1} skinned submeshes were not given a distance field. A field "
                        "bakes the bind pose and animation rewrites the surface every frame, so "
                        "it could only occlude as a rigid bind-pose statue. Skinned geometry "
                        "still receives GI; it does not occlude or bounce it.",
                        str_input,
                        skinned_submesh_count);
        }
        // Same reasoning as the skinned note, and the same failure without it: a translucent
        // submesh renders exactly as authored while being silently absent from GI.
        if(translucent_submesh_count > 0)
        {
            APPLOG_INFO("  {0}: {1} alpha-blended submeshes were not given a distance field. A "
                        "blended surface transmits light, so a field there would occlude bounces "
                        "that should pass through it. Alpha-cutout submeshes are unaffected.",
                        str_input,
                        translucent_submesh_count.load());
        }
        if(two_sided_by_material_count > 0)
        {
            APPLOG_INFO("  {0}: {1} submeshes were baked as unsigned shells because their material "
                        "disables culling.",
                        str_input,
                        two_sided_by_material_count.load());
        }
        if(baked_count > 0)
        {
            APPLOG_INFO("Baked SDF for {0}: {1}/{2} submeshes, {3} surface bricks, {4} KB",
                        str_input,
                        baked_count,
                        data.submeshes.size(),
                        surface_bricks,
                        memory_bytes / 1024);
            // An explicit Voxel Size that the limits had to refuse must SAY so. The setting can
            // only ever be coarsened, so a silent refusal reads as the field simply ignoring what
            // the author typed -- and the next thing they try is typing a smaller number, which
            // the same limit refuses again.
            if(sdf_settings.target_voxel_size > 0.0f)
            {
                // A hair of slack: the sizing rounds the grid up to whole bricks, so an honoured
                // request lands a fraction above what was typed rather than exactly on it.
                const float honoured_ceiling = sdf_settings.target_voxel_size * 1.05f;
                std::vector<float> refused_sizes;
                for(const auto& field : data.submesh_sdfs)
                {
                    if(field.voxel_size > honoured_ceiling)
                    {
                        refused_sizes.push_back(field.voxel_size);
                    }
                }
                if(!refused_sizes.empty())
                {
                    // How MANY and how TYPICAL, not just the worst. On a model of hundreds of
                    // submeshes the single coarsest field is an outlier -- usually one submesh
                    // whose parts are scattered across the whole model -- and reporting it alone
                    // reads as though the request failed everywhere, which sends the reader to
                    // raise a budget when the real fix is to split that one submesh.
                    std::sort(refused_sizes.begin(), refused_sizes.end());
                    const float median = refused_sizes[refused_sizes.size() / 2];
                    APPLOG_INFO("  {0}: Voxel Size {1:.4f} was met on {2} of {3} submeshes. The "
                                "other {4} were coarsened by the limits, typically to {5:.4f} and "
                                "at worst to {6:.4f}. A submesh far coarser than the rest is "
                                "usually one whose parts are scattered rather than one that needs "
                                "a bigger budget -- check the scatter report above before raising "
                                "Max Total Voxels.",
                                str_input,
                                sdf_settings.target_voxel_size,
                                baked_count - refused_sizes.size(),
                                baked_count,
                                refused_sizes.size(),
                                median,
                                refused_sizes.back());
                }
            }
            // Bricks, not megabytes, are what the runtime is actually short of: they are slots in
            // a fixed atlas shared by the whole scene. Reporting the per-submesh average alongside
            // the total makes an over-budget model diagnosable at import time rather than at the
            // point the atlas silently starts dropping fields, and says which way to move
            // Max Total Voxels -- bake time moves with it in the same proportion.
            if(scattered_submesh_count > 0)
            {
                APPLOG_WARNING("  {0}: {1} scattered submeshes hold {2} of the {3} bricks ({4}%). "
                               "Their voxel cannot resolve their own parts, so those bricks buy "
                               "phantom occluders rather than detail -- lowering Max Scatter below "
                               "the spreads listed above reclaims them AND removes the phantoms.",
                               str_input,
                               scattered_submesh_count,
                               scattered_bricks,
                               surface_bricks,
                               surface_bricks > 0 ? (scattered_bricks * 100) / surface_bricks : 0);
            }
            APPLOG_INFO("  {0} bricks average per submesh, baked from LOD {1}. Lower the mesh's Max "
                        "Total Voxels if the scene overruns the SDF atlas; both the atlas footprint "
                        "and the bake time scale with it. Raising Bake From LOD cuts the bake time "
                        "alone.",
                        surface_bricks / math::max<size_t>(baked_count, 1u),
                        lod_index);
            if(any_two_sided_fallback)
            {
                // Reported rather than silent: an unsigned shell has no solid interior, so the
                // mesh occludes but does not fill.
                APPLOG_INFO("  {0} has doubled-sheet submeshes (every face paired with a coincident, "
                            "oppositely wound twin), so their SDFs were baked as unsigned shells: such "
                            "geometry renders from both sides and has no inside.",
                            str_input);
            }
            if(discarded_triangles.load() > 0)
            {
                APPLOG_INFO("  {0} triangles carried no surface (zero-area slivers or non-finite "
                            "positions) and were excluded. They draw nothing, so including them only "
                            "widened the field bounds -- which is what sets the voxel size.",
                            discarded_triangles.load());
            }
            if(!dilated_shells.empty())
            {
                // The phantom-geometry case, and the reason it needs its own line: everything
                // within the shell of ANY triangle reads solid, so once the shell is thicker than
                // the gaps in a submesh (window mullions, railings, foliage cards) those gaps fill
                // in and the submesh traces as one solid block the size of its bounds.
                //
                // Naming Resolution specifically matters. The voxel is Resolution divisions of the
                // submesh's OWN longest axis, so a large submesh gets a coarse voxel however small
                // its detail is -- and the two caps below it only ever make the voxel COARSER, so
                // raising Max Total Voxels on its own can never reach a finer field. It has to go
                // up together with Resolution, or the submesh has to be split.
                APPLOG_WARNING("  {0}: {1} unsigned submeshes have a shell floored at their voxel "
                               "size rather than the authored {2:.3f}, so detail finer than twice "
                               "that fills in and traces as one solid block. Raise Resolution AND "
                               "Max Total Voxels together -- Max Total Voxels alone only coarsens. "
                               "If a submesh's extent is far larger than the geometry it draws, it "
                               "groups scattered parts and has to be split instead.",
                               str_input,
                               dilated_shells.size(),
                               sdf_settings.two_sided_thickness);
                // Capped: a model can dilate hundreds of submeshes, and the tail is all the same
                // story. The worst few are what identify the block a viewer is actually looking at.
                constexpr size_t max_reported_shells = 5;
                const size_t reported = math::min(dilated_shells.size(), max_reported_shells);
                for(size_t i = 0; i < reported; ++i)
                {
                    const auto& entry = dilated_shells[i];
                    APPLOG_WARNING("    submesh {0}: extent {1:.2f}, field {2:.2f}, voxel {3:.3f}, "
                                   "shell {4:.3f} | {5} piece(s), largest {6:.2f}, spread {7:.0f}x{8}",
                                   entry.submesh_index,
                                   entry.extent,
                                   entry.field_extent,
                                   entry.voxel_size,
                                   entry.thickness,
                                   entry.component_count,
                                   entry.largest_component_extent,
                                   entry.sparsity,
                                   entry.is_oversized ? "  <-- FIELD IS NOT SIZED TO THIS SUBMESH"
                                                      : (entry.sparsity > sparse_submesh_ratio
                                                             ? "  <-- SCATTERED PARTS, VOXEL CANNOT RESOLVE THEM"
                                                             : ""));
                }
            }
        }
        else if(!refused_sparse.empty())
        {
            // Every submesh was refused for the same specific reason, so say THAT rather than the
            // generic advice below, which would send the reader to settings that cannot help.
            data.submesh_sdfs.clear();
            APPLOG_WARNING("No SDF for {0}: all {1} submeshes are too scattered to resolve. See the "
                           "detail above; the fix is splitting them by location, not a bake setting.",
                           str_input,
                           refused_sparse.size());
        }
        else
        {
            // A failed bake is not a failed compile: the mesh still renders, it just does not
            // participate in GI.
            data.submesh_sdfs.clear();
            APPLOG_WARNING("Could not bake an SDF for {0}. The mesh will not contribute to "
                           "global illumination. Sub-voxel or non-closed geometry usually needs "
                           "a higher SDF resolution or the Two Sided flag.",
                           str_input);
        }
    }
    // The cards go with the fields: a submesh without one takes no part in the GI.
    if(!importer->cards.generate_cards)
    {
        data.are_cards_disabled = true;
    }
    else if(!data.submesh_sdfs.empty())
    {
        // The cards are captured from one level of the whole mesh: full detail when it has leaf cards that grow.
        const bool has_full_detail_cards = std::find(full_detail_submeshes.begin(), full_detail_submeshes.end(), true) !=
                                           full_detail_submeshes.end();
        const uint32_t cards_lod = has_full_detail_cards ? 0u : importer->cards.lod_index;
        build_submesh_gi_cards(data, materials, importer->cards.max_cards, cards_lod, str_input);
    }
    // Every write is checked on its own: atomic_write_file clears the error it is given, so one
    // error_code shared by all writes only remembered the last of them.
    bool has_write_error = false;
    const auto write_output = [&](const fs::path& path, const std::function<void(const fs::path&)>& write)
    {
        fs::error_code write_err;
        asset_writer::atomic_write_file(path, write, write_err);
        if(write_err)
        {
            APPLOG_ERROR("Failed to write {0} for {1}: {2}", path.string(), str_input, write_err.message());
            has_write_error = true;
        }
    };

    // Save materials and register their UIDs before writing the mesh binary
    data.default_material_uids.reserve(materials.size());
    APPLOG_INFO("Adding default material UIDs for {0}", str_input);
    const auto source_uid = get_source_uid(am, key, absolute_path);
    std::vector<std::string> kept_material_names;
    std::vector<std::string> replaced_material_names;
    const auto is_older_import = [](const fs::path& existing)
    {
        return is_legacy_material_file(existing.string());
    };
    for(const auto& material : materials)
    {
        const auto mat_output = get_default_material_path(dir, file, material.name);
        const fs::path former_output = dir / (material.name + ".mat");
        if(!material.name.empty() && generated_asset::adopt_former_file(am, former_output, mat_output))
        {
            // Loaded handles move to the new key now. The watcher reports the move later, and may report it
            // as a delete of the old file, which would unload them from every model that uses them.
            am.rename_asset<unravel::material>(fs::convert_to_protocol(former_output).generic_string(),
                                               fs::convert_to_protocol(mat_output).generic_string());
        }
        auto uid = am.add_asset_for_path(mat_output, false);
        data.default_material_uids.push_back(uid);
        const auto result = generated_asset::write_file(am,
                                                        mat_output,
                                                        uid,
                                                        source_uid,
                                                        [&](const fs::path& temp)
                                                        {
                                                            save_to_file(temp.string(), material.mat);
                                                        },
                                                        is_older_import);
        if(result == generated_asset::write_result::failed)
        {
            has_write_error = true;
        }
        else if(result == generated_asset::write_result::kept_edited)
        {
            kept_material_names.push_back(mat_output.filename().string());
        }
        else if(result == generated_asset::write_result::replaced_untracked)
        {
            replaced_material_names.push_back(mat_output.filename().string());
        }
    }
    if(!replaced_material_names.empty())
    {
        APPLOG_INFO("{0}: replaced {1} default material(s) an older engine imported, before edits to them were "
                    "tracked: {2}.",
                    str_input,
                    replaced_material_names.size(),
                    fmt::join(replaced_material_names, ", "));
    }
    remove_former_texture_outputs(am, dir, file, textures, str_input);
    if(!kept_material_names.empty())
    {
        APPLOG_INFO("{0}: kept {1} edited default material(s) as they are: {2}. Reset to Imported in a "
                    "material's inspector takes the import again.",
                    str_input,
                    kept_material_names.size(),
                    fmt::join(kept_material_names, ", "));
    }
    // Written before the compiled model, whose arrival makes the editor read the list again.
    const fs::path missing_textures_file = get_missing_textures_file(output.string());
    if(missing_textures.empty())
    {
        fs::error_code remove_err;
        fs::remove(missing_textures_file, remove_err);
    }
    else
    {
        write_output(missing_textures_file, [&](const fs::path& temp) -> void
        {
            std::ofstream(temp) << fmt::format("{}\n", fmt::join(missing_textures, "\n"));
        });
    }
    // Hand-set humanoid roles hold for the model and for every clip of the file.
    data.humanoid_overrides = importer->rig.humanoid_overrides;
    for(auto& animation : animations)
    {
        animation.humanoid_overrides = importer->rig.humanoid_overrides;
    }
    write_output(output, [&](const fs::path& temp) -> void
    {
        save_to_file_bin(temp.string(), data);
    });

    {
        APP_SCOPE_PERF("Write Animations");
        for(const auto& animation : animations)
        {
           fs::path anim_output;
           if(animation.name.empty())
           {
               anim_output = (dir / file).string() + ".anim";
           }
           else
           {
               anim_output = dir / (animation.name + ".anim");
           }

           write_output(anim_output, [&](const fs::path& temp) -> void
           {
                save_to_file(temp.string(), animation);
           });
        }
    }

    if(has_write_error)
    {
        APPLOG_ERROR("Failed compilation of {0} -> {1}", str_input, output.filename().string());
        return false;
    }

    if(!write_manifest_file<mesh>(absolute_path, output))
    {
        APPLOG_ERROR("Failed to write manifest for compiled mesh: {0}", output.string());
        return false;
    }

    return true;
}

template<>
auto read_importer<animation_clip>(asset_manager& am, const fs::path& key) -> std::shared_ptr<asset_importer_meta>
{
    APP_SCOPE_PERF("Read Animation Clip Importer");
    return read_or_create_importer(am, key);
}

template<>
auto compile<animation_clip>(asset_manager& am, const fs::path& key, const fs::path& output, uint32_t flags) -> bool
{
    APP_SCOPE_PERF("Compile Animation Clip");
    // Try to import first.
    auto importer = safe_pointer_cast<animation_importer_meta>(read_importer<animation_clip>(am, key));
    if(!importer)
    {
        return true;
    }

    auto absolute_path = resolve_input_file(key);

    std::string str_input = absolute_path.string();

    fs::error_code err;

    animation_clip anim;
    {
        load_from_file(str_input, anim);

        anim.root_motion.keep_position_y = importer->root_motion.keep_position_y;
        anim.root_motion.keep_position_xz = importer->root_motion.keep_position_xz;
        anim.root_motion.keep_rotation = importer->root_motion.keep_rotation;
        anim.root_motion.keep_in_place = importer->root_motion.keep_in_place;

        anim.events = importer->events;
        sanitize_animation_events(anim.events);
        // The file's own curves (its morph targets') stay; a curve authored in the import settings replaces the
        // file's curve of the same name.
        for(const auto& authored : importer->curves)
        {
            auto same_name = std::find_if(anim.curves.begin(),
                                          anim.curves.end(),
                                          [&authored](const animation_curve& curve)
                                          {
                                              return curve.name == authored.name;
                                          });
            if(same_name != anim.curves.end())
            {
                *same_name = authored;
            }
            else
            {
                anim.curves.push_back(authored);
            }
        }
        sanitize_animation_curves(anim.curves);

        fs::error_code err;
        asset_writer::atomic_write_file(output, [&](const fs::path& temp) -> void
        {
            save_to_file_bin(temp.string(), anim);
        }, err);
    }

    if(err)
    {
        APPLOG_ERROR("Failed compilation of {0} -> {1} with error: {2}", 
            str_input, output.filename().string(), err.message());
        return false;
    }

    if(!write_manifest_file<animation_clip>(absolute_path, output))
    {
        APPLOG_ERROR("Failed to write manifest for compiled animation: {0}", output.string());
        return false;
    }

    return true;
}

template<>
auto compile<font>(asset_manager& am, const fs::path& key, const fs::path& output, uint32_t flags) -> bool
{
    APP_SCOPE_PERF("Compile Font");
    auto absolute_path = resolve_input_file(key);

    copy_compiled_file(absolute_path, output);

    if(!write_manifest_file<font>(absolute_path, output))
    {
        APPLOG_ERROR("Failed to write manifest for compiled font: {0}", output.string());
        return false;
    }

    return true;
}

template<>
auto compile<prefab>(asset_manager& am, const fs::path& key, const fs::path& output, uint32_t flags) -> bool
{
    APP_SCOPE_PERF("Compile Prefab");
    return compile_document<prefab>(key, output, "prefab");
}

template<>
auto compile<scene_prefab>(asset_manager& am, const fs::path& key, const fs::path& output, uint32_t flags) -> bool
{
    APP_SCOPE_PERF("Compile Scene Prefab");
    return compile_document<scene_prefab>(key, output, "scene");
}

template<>
auto compile<animation_controller>(asset_manager& am, const fs::path& key, const fs::path& output, uint32_t flags)
    -> bool
{
    APP_SCOPE_PERF("Compile Animation Controller");
    auto absolute_path = resolve_input_file(key);

    std::string str_input = absolute_path.string();

    fs::error_code err;

    auto controller = std::make_shared<animation_controller>();
    {
        load_from_file(str_input, controller);

        asset_writer::atomic_write_file(output, [&](const fs::path& temp) -> void
        {
            save_to_file_bin(temp.string(), controller);
        }, err);
    }

    if(err)
    {
        APPLOG_ERROR("Failed compilation of {0} -> {1} with error: {2}",
            str_input, output.filename().string(), err.message());
        return false;
    }

    if(!write_manifest_file<animation_controller>(absolute_path, output))
    {
        APPLOG_ERROR("Failed to write manifest for compiled animation_controller: {0}", output.string());
        return false;
    }

    return true;
}

template<>
auto compile<physics_material>(asset_manager& am, const fs::path& key, const fs::path& output, uint32_t flags) -> bool
{
    APP_SCOPE_PERF("Compile Physics Material");
    auto absolute_path = resolve_input_file(key);

    std::string str_input = absolute_path.string();

    fs::error_code err;

    auto material = std::make_shared<physics_material>();
    {
        load_from_file(str_input, material);

        asset_writer::atomic_write_file(output, [&](const fs::path& temp) -> void
        {
            save_to_file_bin(temp.string(), material);
        }, err);
    }

    if(err)
    {
        APPLOG_ERROR("Failed compilation of {0} -> {1} with error: {2}", 
            str_input, output.filename().string(), err.message());
        return false;
    }

    if(!write_manifest_file<physics_material>(absolute_path, output))
    {
        APPLOG_ERROR("Failed to write manifest for compiled physics_material: {0}", output.string());
        return false;
    }

    return true;
}

template<>
auto compile<foliage_type>(asset_manager& am, const fs::path& key, const fs::path& output, uint32_t flags) -> bool
{
    APP_SCOPE_PERF("Compile Foliage Type");
    auto absolute_path = resolve_input_file(key);
    std::string str_input = absolute_path.string();
    fs::error_code err;
    auto type = std::make_shared<foliage_type>();
    load_from_file(str_input, type);
    asset_writer::atomic_write_file(output, [&](const fs::path& temp) -> void
    {
        save_to_file_bin(temp.string(), type);
    }, err);
    if(err)
    {
        APPLOG_ERROR("Failed compilation of {0} -> {1} with error: {2}", str_input, output.filename().string(), err.message());
        return false;
    }
    if(!write_manifest_file<foliage_type>(absolute_path, output))
    {
        APPLOG_ERROR("Failed to write manifest for compiled foliage_type: {0}", output.string());
        return false;
    }
    return true;
}

namespace
{
/// What a compile of a destructible records in its manifest: nothing when it keeps every piece its recipe cuts, as the
/// editor's compiles do, else the most pieces it cuts.
auto get_destructible_compile_parameters(std::uint32_t max_pieces) -> std::string
{
    return max_pieces > 0 ? fmt::format("max_pieces={}", max_pieces) : std::string{};
}
} // namespace

auto compile_destructible(const fs::path& key, const fs::path& output, std::uint32_t max_pieces) -> bool
{
    APP_SCOPE_PERF("Compile Destructible");
    const auto absolute_path = resolve_input_file(key);
    const std::string str_input = absolute_path.string();
    // Before the source and the model are read: an edit during the compile leaves a manifest they no longer match.
    const auto manifest = make_manifest<destructible>(absolute_path, get_destructible_compile_parameters(max_pieces));
    auto asset = std::make_shared<destructible>();
    if(!load_from_file(str_input, asset))
    {
        APPLOG_ERROR("The destructible {0} could not be read.", str_input);
        return false;
    }

    // The model's compiled file is cut, not its source: the compile of the model is the one that reads the source.
    const auto model_key = asset->recipe.source.id();
    const auto model_path = model_key.empty() ? fs::path{} : asset_reader::resolve_compiled_path(model_key);
    fs::error_code exists_error;
    if(model_key.empty())
    {
        asset->report.warnings.push_back("No model is set, so there is nothing to cut.");
    }
    else if(!fs::exists(model_path, exists_error))
    {
        // Written without pieces, so the recipe can be edited meanwhile: the dependency on the model's compiled file
        // compiles this again once the model is compiled.
        APPLOG_INFO("The destructible {0} is cut once its model {1} has compiled.", str_input, model_key);
        asset->report.warnings.push_back("The model has not compiled yet. Its pieces are cut once it has.");
    }
    else
    {
        mesh::load_data model;
        load_from_file_bin(model_path.string(), model);
        std::string error;
        if(!fracture::cut_destructible(std::move(model), *asset, error, max_pieces))
        {
            APPLOG_WARNING("The destructible {0} has no pieces: {1}", str_input, error);
            asset->report.warnings.push_back(error);
        }
        else
        {
            APPLOG_INFO("The destructible {0} was cut into {1} pieces with {2} bonds.",
                        absolute_path.filename().string(),
                        asset->pieces.size(),
                        asset->bonds.size());
        }
    }

    fs::error_code err;
    fs::create_directories(output.parent_path(), err);
    asset_writer::atomic_write_file(output, [&](const fs::path& temp) -> void
    {
        save_to_file_bin(temp.string(), asset);
    }, err);
    if(err)
    {
        APPLOG_ERROR("Failed compilation of {0} -> {1} with error: {2}", str_input, output.filename().string(), err.message());
        return false;
    }
    if(!write_manifest(output, manifest))
    {
        APPLOG_ERROR("Failed to write manifest for compiled destructible: {0}", output.string());
        return false;
    }
    return true;
}

auto is_destructible_compiled(const fs::path& key, const fs::path& output, std::uint32_t max_pieces) -> bool
{
    return is_compiled_with<destructible>(key, output, get_destructible_compile_parameters(max_pieces));
}

template<>
auto compile<destructible>(asset_manager& am, const fs::path& key, const fs::path& output, uint32_t flags) -> bool
{
    return compile_destructible(key, output);
}

namespace
{
/// What a compile of foliage instances records in its manifest: nothing when it keeps every plant, as the editor's
/// compiles do, else the density it keeps.
auto get_foliage_compile_parameters(float density) -> std::string
{
    density = foliage_resolve_density(density);
    return density < 1.0f ? fmt::format("density={}", density) : std::string{};
}
} // namespace

auto compile_foliage_instances(const fs::path& key, const fs::path& output, float density) -> bool
{
    APP_SCOPE_PERF("Compile Foliage Instances");
    const auto absolute_path = resolve_input_file(key);
    const std::string str_input = absolute_path.string();
    // Before the source is read: an edit during the compile leaves a manifest the source no longer matches.
    const auto manifest = make_manifest<foliage_store>(absolute_path, get_foliage_compile_parameters(density));
    // The source is the binary document the foliage tools write; the compile reads it whole and writes it at this
    // build's format version.
    auto store = std::make_shared<foliage_store>();
    if(!load_from_file(str_input, store))
    {
        APPLOG_ERROR("Failed compilation of {0}: the foliage instances do not load.", str_input);
        return false;
    }
    store->remove_thinned_out(density);
    fs::error_code err;
    fs::create_directories(output.parent_path(), err);
    asset_writer::atomic_write_file(output, [&](const fs::path& temp) -> void
    {
        save_to_file_bin(temp.string(), store);
    }, err);
    if(err)
    {
        APPLOG_ERROR("Failed compilation of {0} -> {1} with error: {2}", str_input, output.filename().string(), err.message());
        return false;
    }
    if(!write_manifest(output, manifest))
    {
        APPLOG_ERROR("Failed to write manifest for compiled foliage_store: {0}", output.string());
        return false;
    }
    return true;
}

auto is_foliage_instances_compiled(const fs::path& key, const fs::path& output, float density) -> bool
{
    return is_compiled_with<foliage_store>(key, output, get_foliage_compile_parameters(density));
}

template<>
auto compile<foliage_store>(asset_manager& am, const fs::path& key, const fs::path& output, uint32_t flags) -> bool
{
    return compile_foliage_instances(key, output);
}

namespace
{
/// Reads a UI document or a style sheet, which compile to their own text. False, with the reason logged, when the file
/// cannot be read: the compiled file in place then stays, instead of an empty one taking its place.
auto read_ui_source(const fs::path& source, std::string& content) -> bool
{
    fs::error_code err;
    const auto size = fs::file_size(source, err);
    std::ifstream file(source, std::ios::binary);
    content.assign(err ? 0 : size_t(size), '\0');
    // By its size: a read that breaks off part way looks like the end of the file otherwise.
    if(err || !file.is_open() || !file.read(content.data(), std::streamsize(content.size())))
    {
        APPLOG_ERROR("The source {0} could not be read.", source.string());
        return false;
    }
    // The compiled file is written as text, which puts the platform's line ends back.
    content.erase(std::remove(content.begin(), content.end(), '\r'), content.end());
    // The compiled file is the text itself, and an empty compiled file reads as a failed write.
    if(content.empty())
    {
        content = "\n";
    }
    return true;
}
} // namespace

template<>
auto compile<ui_tree>(asset_manager& am, const fs::path& key, const fs::path& output, uint32_t flags) -> bool
{
    APP_SCOPE_PERF("Compile UI Tree");
    auto absolute_path = resolve_input_file(key);
    std::string str_input = absolute_path.string();
    fs::error_code err;

    auto tree = std::make_shared<ui_tree>();
    {
        if(!read_ui_source(absolute_path, tree->content))
        {
            return false;
        }

        asset_writer::atomic_write_file(output, [&](const fs::path& temp) -> void
        {
            save_to_file(temp.string(), tree);
        }, err);
    }

    if(err)
    {
        APPLOG_ERROR("Failed compilation of {0} -> {1} with error: {2}", 
            str_input, output.filename().string(), err.message());
        return false;
    }

    if(!write_manifest_file<ui_tree>(absolute_path, output))
    {
        APPLOG_ERROR("Failed to write manifest for compiled ui_tree: {0}", output.string());
        return false;
    }

    return true;
}

template<>
auto compile<style_sheet>(asset_manager& am, const fs::path& key, const fs::path& output, uint32_t flags) -> bool
{
    APP_SCOPE_PERF("Compile Style Sheet");
    auto absolute_path = resolve_input_file(key);
    std::string str_input = absolute_path.string();
    fs::error_code err;

    auto sheet = std::make_shared<style_sheet>();
    {
        if(!read_ui_source(absolute_path, sheet->content))
        {
            return false;
        }

        asset_writer::atomic_write_file(output, [&](const fs::path& temp) -> void
        {
            save_to_file(temp.string(), sheet);
        }, err);
    }

    if(err)
    {
        APPLOG_ERROR("Failed compilation of {0} -> {1} with error: {2}", 
            str_input, output.filename().string(), err.message());
        return false;
    }

    if(!write_manifest_file<style_sheet>(absolute_path, output))
    {
        APPLOG_ERROR("Failed to write manifest for compiled style_sheet: {0}", output.string());
        return false;
    }

    return true;
}

template<>
auto read_importer<audio_clip>(asset_manager& am, const fs::path& key) -> std::shared_ptr<asset_importer_meta>
{
    APP_SCOPE_PERF("Read Audio Clip Importer");
    return read_or_create_importer(am, key);
}

namespace
{
/// The clip's source as its own codec's bytes, and decoded with its import settings; false with the reason when the
/// file does not read or decode.
auto read_audio_source(const fs::path& absolute_path,
                       const audio_importer_meta& importer,
                       encoded_sound& clip,
                       audio::sound_data& decoded,
                       std::string& error) -> bool
{
    std::ifstream input(absolute_path, std::ios::binary);
    clip.bytes = fs::read_stream(input);
    clip.codec = get_audio_codec(absolute_path);
    clip.force_to_mono = importer.force_to_mono;
    if(clip.bytes.empty())
    {
        error = "the file could not be read";
        return false;
    }
    return decode_sound(clip, decoded, error);
}
} // namespace

auto compile_audio_clip(const fs::path& key,
                        const fs::path& output,
                        const audio_importer_meta& importer,
                        audio_importer_meta::compression_quality compression) -> bool
{
    // The source's own bytes are the compiled clip, or for a lossless source its Vorbis encoding; it is decoded when it
    // loads. Decoding it once here reports a file that will not play at import, where the rest of the import errors are.
    const auto absolute_path = resolve_input_file(key);
    const std::string str_input = absolute_path.string();
    // Before the source is read: an edit during the encode leaves a manifest the source no longer matches.
    const auto manifest = make_manifest<audio_clip>(absolute_path, get_audio_compile_parameters(compression, get_audio_codec(absolute_path)));
    encoded_sound clip;
    audio::sound_data decoded;
    std::string error;
    if(!read_audio_source(absolute_path, importer, clip, decoded, error))
    {
        APPLOG_ERROR("Failed compilation of {0} with error: {1}", str_input, error);
        return false;
    }
    // A sound libvorbis has no encoding for, or one its stream would not play back whole, still plays from its source.
    if(is_compressed_to_vorbis(compression, clip.codec) && !compress_clip_to_vorbis(decoded, compression, clip, error))
    {
        APPLOG_WARNING("{0} could not be compressed to Vorbis ({1}): it keeps its own bytes.", str_input, error);
    }
    fs::error_code folder_error;
    fs::create_directories(output.parent_path(), folder_error);
    fs::error_code err;
    asset_writer::atomic_write_file(output, [&](const fs::path& temp) -> void
    {
        if(!save_to_file_bin(temp.string(), clip))
        {
            throw std::runtime_error("could not write " + temp.string());
        }
    }, err);
    if(err)
    {
        APPLOG_ERROR("Failed compilation of {0} -> {1} with error: {2}", str_input, output.filename().string(), err.message());
        return false;
    }
    if(!write_manifest(output, manifest))
    {
        APPLOG_ERROR("Failed to write manifest for compiled audio_clip: {0}", output.string());
        return false;
    }
    return true;
}

auto is_audio_compiled_with(const fs::path& key, const fs::path& output, audio_importer_meta::compression_quality compression)
    -> bool
{
    return is_compiled_with<audio_clip>(key, output, get_audio_compile_parameters(compression, get_audio_codec(resolve_input_file(key))));
}

auto get_editor_audio_compile_parameters(const fs::path& key) -> std::string
{
    const auto source = resolve_input_file(key);
    return get_audio_compile_parameters(resolve_editor_audio_compression(key, read_audio_importer(source)), get_audio_codec(source));
}

namespace
{
/**
 * @brief The Video Clip of @p source for a game on @p platform: its video track, with the pictures' bytes in
 * @p pictures, or in a browser its description alone, the source file being its data. False with the reason when the
 * file does not read.
 */
auto read_video_source(const fs::mapped_file& source,
                       target_platform platform,
                       video_clip& clip,
                       std::vector<std::uint8_t>& pictures,
                       std::string& error) -> bool
{
    if(!keeps_video_source_file(platform))
    {
        return importer::read_mp4_video(source.data(), std::size_t(source.size()), clip, pictures, error);
    }
    if(!importer::read_mp4_video_description(source.data(), std::size_t(source.size()), clip, error))
    {
        return false;
    }
    clip.parameter_sets.clear();
    clip.holds_source_file = true;
    return true;
}

/// The bytes of @p clip's data file: a browser's clip has the source file whole, any other its pictures.
auto get_video_data_bytes(const video_clip& clip,
                          const fs::mapped_file& source,
                          const std::vector<std::uint8_t>& pictures) -> hpp::string_view
{
    if(clip.holds_source_file)
    {
        return {reinterpret_cast<const char*>(source.data()), std::size_t(source.size())};
    }
    return {reinterpret_cast<const char*>(pictures.data()), pictures.size()};
}

/// What a clip's manifest records of how it compiled: a browser's holds the source file, every other its pictures.
auto get_video_compile_parameters(target_platform platform) -> std::string
{
    return keeps_video_source_file(platform) ? "browser" : "";
}
} // namespace

auto keeps_video_source_file(target_platform platform) -> bool
{
    return platform == target_platform::web;
}

auto is_video_clip_compiled_for(const fs::path& key, const fs::path& output, target_platform platform) -> bool
{
    fs::error_code ec;
    return is_compiled_with<video_clip>(key, output, get_video_compile_parameters(platform)) &&
           fs::exists(get_video_data_file(output.string()), ec);
}

template<>
auto compile<video_clip>(asset_manager& am, const fs::path& key, const fs::path& output, uint32_t flags) -> bool
{
    return compile_video_clip(key, output, target_platform::desktop);
}

auto compile_video_clip(const fs::path& key, const fs::path& output, target_platform platform) -> bool
{
    APP_SCOPE_PERF("Compile Video Clip");
    const auto absolute_path = resolve_input_file(key);
    const std::string str_input = absolute_path.string();
    // Before the source is read: an edit during the compile leaves a manifest the source no longer matches.
    const auto manifest = make_manifest<video_clip>(absolute_path, get_video_compile_parameters(platform));
    fs::mapped_file source;
    video_clip clip;
    std::vector<std::uint8_t> pictures;
    std::string error;
    if(!source.open(absolute_path, error) || !read_video_source(source, platform, clip, pictures, error))
    {
        APPLOG_ERROR("Failed compilation of {0} with error: {1}.", str_input, error);
        return false;
    }
    fs::error_code folder_error;
    fs::create_directories(output.parent_path(), folder_error);
    // The data first: once the clip's file is there, the data file it names is its own.
    fs::error_code err;
    const fs::path data_file = get_video_data_file(output.string());
    // Renamed over the old file as a playing stream allows (fs::rename_over): the stream goes on reading the old one.
    fs::write_file_atomically(data_file, get_video_data_bytes(clip, source, pictures), err);
    if(err)
    {
        APPLOG_ERROR("Failed compilation of {0} -> {1} with error: {2}.", str_input, data_file.filename().string(), err.message());
        return false;
    }
    asset_writer::atomic_write_file(output, [&](const fs::path& temp) -> void
    {
        if(!save_to_file_bin(temp.string(), clip))
        {
            throw std::runtime_error("could not write " + temp.string());
        }
    }, err);
    if(err)
    {
        APPLOG_ERROR("Failed compilation of {0} -> {1} with error: {2}.", str_input, output.filename().string(), err.message());
        return false;
    }
    if(!write_manifest(output, manifest))
    {
        APPLOG_ERROR("Failed to write the manifest of the compiled Video Clip {0}.", output.string());
        return false;
    }
    return true;
}

template<>
auto compile<audio_clip>(asset_manager& am, const fs::path& key, const fs::path& output, uint32_t flags) -> bool
{
    APP_SCOPE_PERF("Compile Audio Clip");
    // Try to import first.
    const auto importer = safe_pointer_cast<audio_importer_meta>(read_importer<audio_clip>(am, key));
    if(!importer)
    {
        return true;
    }
    return compile_audio_clip(key, output, *importer, resolve_editor_audio_compression(key, *importer));
}
namespace
{
/// Last build result per script library protocol; builds run on worker threads.
auto script_compilation_store() -> std::pair<std::mutex&, std::map<std::string, script_compilation_result>&>
{
    static std::mutex mutex;
    static std::map<std::string, script_compilation_result> results;
    return {mutex, results};
}

void record_script_compilation(const std::string& library, script_compilation_result result)
{
    auto [mutex, results] = script_compilation_store();
    std::lock_guard<std::mutex> lock(mutex);
    result.has_run = true;
    results[library] = std::move(result);
}

} // namespace

auto get_last_script_compilation(const std::string& library) -> script_compilation_result
{
    auto [mutex, results] = script_compilation_store();
    std::lock_guard<std::mutex> lock(mutex);
    const auto found = results.find(library);
    return found == results.end() ? script_compilation_result{} : found->second;
}

/**
 * Parse csc/dotnet diagnostics line-by-line.
 * Avoid greedy .* over the full compiler log: that pattern triggers
 * std::regex_error(error_complexity) on large outputs (MSVC STL).
 * Expected line form: path(line,col): error|warning CS....: message
 */
auto parse_compilation_entries(const std::string& log, hpp::string_view severity)
    -> std::vector<script_compilation_entry>
{
    // Path cannot contain '(' or newlines; keeps matching linear.
    const std::string pattern =
        std::string(R"(^([^\n(]+)\((\d+),\d+\):\s*)") + std::string(severity) + R"(\b.*)";
    const std::regex entry_regex(pattern, std::regex::ECMAScript | std::regex::optimize);

    std::vector<script_compilation_entry> entries;
    std::istringstream stream(log);
    std::string line;
    while(std::getline(stream, line))
    {
        if(!line.empty() && line.back() == '\r')
        {
            line.pop_back();
        }
        std::smatch match;
        if(!std::regex_match(line, match, entry_regex) || match.size() < 3)
        {
            continue;
        }
        script_compilation_entry entry;
        entry.file = match[1].str();
        entry.line = std::stoi(match[2].str());
        entry.msg = match[0].str();
        entries.emplace_back(std::move(entry));
    }
    return entries;
}

auto parse_compilation_errors(const std::string& log) -> std::vector<script_compilation_entry>
{
    return parse_compilation_entries(log, "error");
}

auto parse_compilation_warnings(const std::string& log) -> std::vector<script_compilation_entry>
{
    return parse_compilation_entries(log, "warning");
}

auto check_script_files(const std::vector<fs::path>& files, std::vector<script_compilation_entry>& errors) -> bool
{
    errors.clear();
    if(files.empty())
    {
        return true;
    }
    dotnet::compiler_params params;
    const auto engine_library = fs::resolve_protocol(script_system::get_lib_compiled_key("engine"));
    params.references.emplace_back(engine_library.filename().string());
    params.references_locations.emplace_back(engine_library.parent_path().string());
    for(const auto& file : files)
    {
        params.files.emplace_back(file.string());
    }
    fs::error_code err;
    // One folder per check: checks may run side by side.
    const auto folder = fs::temp_directory_path(err) / ("unravel-script-check-" + hpp::to_string(generate_uuid()));
    fs::create_directories(folder, err);
    params.output_name = (folder / "check.dll").string();
    params.output_doc_name = (folder / "check.xml").string();
    params.suppress_doc_warnings = true;
    params.suppress_unassigned_field_warnings = true;
    std::string output;
    const auto cmd = dotnet::create_compile_command_detailed_rsp(params, (folder / "check.rsp").string());
    const bool builds = run_script_compiler(cmd, output);
    if(!builds)
    {
        errors = parse_compilation_errors(output);
        if(errors.empty())
        {
            errors.push_back({.msg = output});
        }
    }
    fs::remove_all(folder, err);
    return builds;
}

void register_editor_script_libraries()
{
    script_system::register_library({.name = EDITOR_SCRIPT_LIBRARY, .protocol = "editor", .references = {"engine"}});
    script_system::register_library({.name = PROJECT_EDITOR_SCRIPT_LIBRARY,
                                     .protocol = "app",
                                     .folder = EDITOR_SCRIPT_FOLDER,
                                     .references = {"engine", "app", EDITOR_SCRIPT_LIBRARY}});
}

namespace
{
/// The names a failed build's compiler could not find (CS0246, CS0234, CS0103), each as its error quotes it first:
/// what a game script that names an editor script's type gets.
auto get_unknown_names(const std::vector<script_compilation_entry>& errors) -> std::set<std::string>
{
    static const std::regex quoted_name("'([A-Za-z_][A-Za-z0-9_]*)'");
    std::set<std::string> names;
    for(const auto& entry : errors)
    {
        for(const char* code : {"CS0246", "CS0234", "CS0103"})
        {
            const auto at = entry.msg.find(code);
            std::smatch match;
            const auto message = at == std::string::npos ? std::string{} : entry.msg.substr(at);
            if(std::regex_search(message, match, quoted_name))
            {
                names.insert(match[1].str());
            }
        }
    }
    return names;
}

/// Whether a script of the library @p library declares a type, or a namespace part, named @p name (an identifier).
auto declares_script_name(asset_manager& am, const std::string& library, const std::string& name) -> bool
{
    const std::regex declaration("\\b(class|struct|enum|interface|record)\\s+" + name + "\\b|\\bnamespace\\s+[\\w.]*\\b" +
                                 name + "\\b");
    for(const auto& key : script_system::get_library_scripts(am, library))
    {
        std::ifstream file(fs::resolve_protocol(key));
        std::stringstream text;
        text << file.rdbuf();
        if(std::regex_search(text.str(), declaration))
        {
            return true;
        }
    }
    return false;
}

/// The line a failed build of the project's own library adds when the compiler missed a name that an editor script or
/// the editor's API declares: the game's scripts cannot use them.
auto make_editor_scripts_hint(asset_manager& am,
                              const std::string& library,
                              const std::vector<script_compilation_entry>& errors) -> std::string
{
    if(library != "app")
    {
        return {};
    }
    for(const auto& name : get_unknown_names(errors))
    {
        if(declares_script_name(am, PROJECT_EDITOR_SCRIPT_LIBRARY, name) ||
           declares_script_name(am, EDITOR_SCRIPT_LIBRARY, name))
        {
            return fmt::format("The game's scripts cannot use {0}: it belongs to the editor scripts (the scripts in a "
                               "folder named {1}) or to the editor's API. Move a type the game needs out of the {1} "
                               "folder, or the code that uses it into one.",
                               name,
                               EDITOR_SCRIPT_FOLDER);
        }
    }
    return {};
}

/// Builds the script library `library` into `build_folder`, then moves it to `output`.
auto build_script_library_in(asset_manager& am,
                             const std::string& library,
                             const fs::path& output,
                             uint32_t flags,
                             const fs::path& build_folder) -> bool
{
    bool result = true;
    fs::error_code err;
    fs::path temp = build_folder;

    dotnet::compiler_params params;

    const auto& protocol = library;

    // Each reference as it is installed: a library with no scripts has no file to reference.
    for(const auto& reference : script_system::get_library_references(library))
    {
        const auto reference_file = fs::resolve_protocol(script_system::get_lib_compiled_key(reference));
        if(!fs::exists(reference_file, err))
        {
            continue;
        }
        params.references.emplace_back(reference_file.filename().string());
        params.references_locations.emplace_back(reference_file.parent_path().string());
    }

    for(const auto& key : script_system::get_library_scripts(am, library))
    {
        params.files.emplace_back(fs::resolve_protocol(key).string());
    }

    temp /= script_system::get_lib_name(protocol);

    auto temp_xml = temp;
    temp_xml.replace_extension(".xml");

    std::string str_output = temp.string();

    params.output_name = str_output;
    params.output_doc_name = temp_xml.string();
    // Project/app scripts: keep /doc for IntelliSense, skip doc/comment noise and
    // CS0649 for fields assigned from the inspector/native rather than C#.
    const bool is_app_scripts = (protocol != "engine");
    params.suppress_doc_warnings = is_app_scripts;
    params.suppress_unassigned_field_warnings = is_app_scripts;
    if(params.files.empty())
    {
        script_system::remove_compiled_lib(output);
        record_script_compilation(protocol, {.succeeded = protocol != "engine"});

        if(protocol == "engine")
        {
            APPLOG_ERROR("No scripts to compile for engine");
            return false;
        }

        return result;
    }

    params.debug = flags & script_library::compilation_flags::debug;
    // The editor finds each script type's source file through the symbols, in release builds too;
    // deploy leaves them out unless the settings ask for them.
    params.debug_symbols = true;

    std::string error;
    // auto cmd = dotnet::create_compile_command_detailed(params);
    auto cmd = dotnet::create_compile_command_detailed_rsp(params, temp.string() + ".rsp");

    // APPLOG_TRACE("Script Compile : \n {0} {1}", cmd.cmd, cmd.args);

    if(!run_script_compiler(cmd, error))
    {
        auto parsed_errors = parse_compilation_errors(error);
        if(!parsed_errors.empty())
        {
            for(const auto& error : parsed_errors)
            {
                APPLOG_ERROR_LOC(error.file.c_str(), error.line, "", error.msg);
            }
        }
        else
        {
            APPLOG_ERROR("Failed compilation of {0} with error: {1}", output.string(), error);
        }
        auto hint = make_editor_scripts_hint(am, library, parsed_errors);
        if(!hint.empty())
        {
            APPLOG_ERROR("{}", hint);
            parsed_errors.push_back({.msg = std::move(hint)});
        }
        record_script_compilation(protocol, {.succeeded = false, .errors = parsed_errors, .files = params.files});
        result = false;
    }
    else
    {
        fs::create_directories(output.parent_path(), err);

        if(protocol != "engine")
        {
            auto parsed_warnings = parse_compilation_warnings(error);
            record_script_compilation(protocol, {.succeeded = true, .warnings = parsed_warnings, .files = params.files});

            for(const auto& warning : parsed_warnings)
            {
                APPLOG_WARNING_LOC(warning.file.c_str(), warning.line, "", warning.msg);
            }
        }

        // dotnet::compile_cmd aot_cmd;
        // aot_cmd.cmd = "mono";
        // aot_cmd.args.emplace_back("--aot=full");
        // aot_cmd.args.emplace_back(temp.string());
        // error = {};
        // bool ok = run_process(aot_cmd.cmd, aot_cmd.args, true, error);

        //APPLOG_INFO("Successful compilation of {0}", fs::replace(output, "temp-", "").string());

        // Part of script compilation: rewrite mono-style [InternalCall]
        // externs with real bodies (coreclr backend; no-op on mono).
        if(!dotnet::weave_assembly(str_output, params.references_locations))
        {
            APPLOG_ERROR("Failed internal call weaving of {0}", output.string());
            return false;
        }

        if(!script_system::copy_compiled_lib(temp, output))
        {
            APPLOG_ERROR("Could not move the built {0} into place.", output.string());
            return false;
        }
    }

    return result;
}
} // namespace

auto build_script_library(asset_manager& am, const std::string& library, const fs::path& output, uint32_t flags)
    -> bool
{
    fs::error_code err;
    // One folder per build: every editor on the computer builds its libraries under the same temp folder, and two
    // building the same library name at once would load each other's assembly.
    const auto build_folder =
        fs::temp_directory_path(err) / ("unravel-script-build-" + hpp::to_string(generate_uuid()));
    fs::create_directories(build_folder, err);
    const bool result = build_script_library_in(am, library, output, flags, build_folder);
    fs::remove_all(build_folder, err);
    return result;
}

template<>
auto compile<script_library>(asset_manager& am, const fs::path& key, const fs::path& output, uint32_t flags) -> bool
{
    return build_script_library(am, fs::extract_protocol(fs::convert_to_protocol(key)).generic_string(), output, flags);
}

template<>
auto compile<script>(asset_manager& am, const fs::path& key, const fs::path& output, uint32_t flags) -> bool
{
    APP_SCOPE_PERF("Compile Script");
    auto absolute_path = resolve_input_file(key);

    fs::error_code er;
    asset_writer::atomic_copy_file(absolute_path, output, er);

    if(er)
    {
        APPLOG_ERROR("Failed compilation of {0} -> {1} with error: {2}", 
            absolute_path.string(), output.filename().string(), er.message());
        return false;
    }

    if(!write_manifest_file<script>(absolute_path, output))
    {
        APPLOG_ERROR("Failed to write manifest for compiled script: {0}", output.string());
        return false;
    }


    return true;
}

} // namespace unravel::asset_compiler

