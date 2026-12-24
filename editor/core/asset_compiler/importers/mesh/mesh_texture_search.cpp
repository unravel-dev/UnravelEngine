#include "mesh_texture_search.h"

#include "mesh_import_paths.h"

#include <engine/assets/impl/asset_extensions.h>
#include <logging/logging.h>
#include <string_utils/utils.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <tuple>

namespace unravel
{
namespace importer
{
namespace mesh_import
{
namespace
{
/// The folder names textures are kept under beside models.
constexpr std::array TEXTURE_FOLDER_NAMES{"textures", "texture", "tex", "maps", "images", "materials"};

auto is_texture_folder(const fs::path& folder) -> bool
{
    const auto name = string_utils::to_lower(folder.filename().string());
    return std::any_of(TEXTURE_FOLDER_NAMES.begin(),
                       TEXTURE_FOLDER_NAMES.end(),
                       [&](const char* texture_folder)
                       {
                           return name == texture_folder;
                       });
}

/// The words exporters and artists name a map with by what it holds, which say nothing of whose map it is.
constexpr std::array MAP_NAME_WORDS{"albedo",      "alpha",        "ambient",   "ambientocclusion",  "ao",
                                    "arm",         "base",         "basecolor", "basecolour",        "bump",
                                    "color",       "colour",       "default",   "defaultmaterial",   "diffuse",
                                    "displacement", "emission",    "emissive",  "gloss",             "glossiness",
                                    "height",      "image",        "map",       "mask",              "material",
                                    "metallic",    "metallicroughness", "metalness", "normal",       "normals",
                                    "nrm",         "occlusion",    "opacity",   "orm",               "roughness",
                                    "specular",    "tex",          "texture",   "transparency"};

/// Whether @p stem, in lower case, names only a map's kind and a number ("diffuse", "base_color", "texture_0").
auto is_map_kind_name(const std::string& stem) -> bool
{
    const auto is_letter = [](char c)
    {
        const auto byte = static_cast<unsigned char>(c);
        return byte >= 128 || std::isalpha(byte) != 0;
    };
    for(auto begin = std::find_if(stem.begin(), stem.end(), is_letter); begin != stem.end();)
    {
        const auto end = std::find_if_not(begin, stem.end(), is_letter);
        const std::string word(begin, end);
        const bool is_map_word = std::any_of(MAP_NAME_WORDS.begin(),
                                             MAP_NAME_WORDS.end(),
                                             [&](const char* map_word)
                                             {
                                                 return word == map_word;
                                             });
        if(!is_map_word)
        {
            return false;
        }
        begin = std::find_if(end, stem.end(), is_letter);
    }
    return true;
}

/// Whether one of the folders of @p authored is named @p folder.
auto names_folder(const fs::path& authored, const fs::path& folder) -> bool
{
    const auto folders = authored.parent_path();
    return std::any_of(folders.begin(),
                       folders.end(),
                       [&](const fs::path& part)
                       {
                           return material_texture_paths_equal(part, folder);
                       });
}

/// Whether @p key, a folder as a protocol path, is its protocol's data folder ("app:/data").
auto is_data_folder(const fs::path& key) -> bool
{
    const auto data_folder = ex::get_data_directory(fs::extract_protocol(key).string());
    return fs::make_path_key(key.generic_string()) == fs::make_path_key(fs::path(data_folder).generic_string());
}

/// How many folders, from the file up, @p file and @p authored share by name.
auto count_shared_folders(const fs::path& file, const fs::path& authored) -> int
{
    auto lhs = file.parent_path();
    auto rhs = authored.parent_path();
    int count = 0;
    while(lhs.has_filename() && rhs.has_filename() && material_texture_paths_equal(lhs.filename(), rhs.filename()))
    {
        lhs = lhs.parent_path();
        rhs = rhs.parent_path();
        ++count;
    }
    return count;
}

} // namespace

texture_search::texture_search(const fs::path& model_dir, const fs::path& model_file)
    : model_dir_(model_dir)
    , model_name_(model_file.stem())
    , next_folder_(model_dir)
{
}

auto texture_search::find(const fs::path& authored) -> hpp::optional<fs::path>
{
    const auto key = normalize_material_texture_path(authored);
    const auto known = found_.find(key);
    if(known != found_.end())
    {
        return known->second;
    }
    auto found = find_uncached(authored);
    if(found)
    {
        APPLOG_INFO("Mesh Importer: Texture '{}' is not at its authored path. The file of that name at '{}' is used.",
                    authored.generic_string(),
                    found->generic_string());
    }
    found_.emplace(key, found);
    return found;
}

auto texture_search::find_uncached(const fs::path& authored) -> hpp::optional<fs::path>
{
    do
    {
        if(const auto* found = find_listed(authored))
        {
            return found->file.lexically_relative(model_dir_);
        }
    }
    while(list_next_place());
    return hpp::nullopt;
}

auto texture_search::list_next_place() -> bool
{
    if(next_folder_.empty())
    {
        return false;
    }
    const size_t place = place_count_++;
    if(place == 0)
    {
        next_key_ = fs::convert_to_protocol(model_dir_);
    }
    const auto folder = next_folder_;
    const bool is_in_protocol = fs::has_known_protocol(next_key_);
    const bool is_data = is_in_protocol && is_data_folder(next_key_);
    if(place == 0 && !is_data)
    {
        list_images(folder, place);
    }
    else
    {
        list_texture_folders(folder, place);
    }
    const bool has_next = is_in_protocol && !is_data && next_key_.has_parent_path();
    next_folder_ = has_next ? folder.parent_path() : fs::path{};
    next_key_ = next_key_.parent_path();
    return true;
}

void texture_search::list_texture_folders(const fs::path& folder, size_t place)
{
    fs::error_code ec;
    for(fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
    {
        fs::error_code type_ec;
        if(it->is_directory(type_ec) && is_texture_folder(it->path()))
        {
            list_images(it->path(), place);
        }
    }
}

void texture_search::list_images(const fs::path& folder, size_t place)
{
    fs::error_code ec;
    fs::recursive_directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec);
    for(const fs::recursive_directory_iterator end; !ec && it != end; it.increment(ec))
    {
        const auto& file = it->path();
        fs::error_code type_ec;
        if(!ex::is_image_texture_format(string_utils::to_lower(file.extension().string())) || !it->is_regular_file(type_ec))
        {
            continue;
        }
        images_.push_back({file,
                           string_utils::to_lower(file.filename().string()),
                           string_utils::to_lower(file.stem().string()),
                           place,
                           static_cast<size_t>(it.depth())});
    }
}

auto texture_search::lies_in_folders_of_model(const image_file& image, const fs::path& authored) const -> bool
{
    auto folder = image.file.parent_path();
    for(size_t level = 0; level < image.depth; ++level, folder = folder.parent_path())
    {
        const auto name = folder.filename();
        const bool is_models = is_texture_folder(folder) || names_folder(authored, name) ||
                               material_texture_paths_equal(name, model_dir_.filename()) ||
                               material_texture_paths_equal(name, model_name_);
        if(!is_models)
        {
            return false;
        }
    }
    return true;
}

auto texture_search::find_listed(const fs::path& authored) const -> const image_file*
{
    const auto name = string_utils::to_lower(authored.filename().string());
    const auto stem = string_utils::to_lower(authored.stem().string());
    const bool is_many_models_name = is_map_kind_name(stem);
    // Smaller is better.
    using image_rank = std::tuple<size_t, bool, int, size_t, std::string>;
    const image_file* best = nullptr;
    image_rank best_rank;
    for(const auto& image : images_)
    {
        if(image.stem != stem || (is_many_models_name && !lies_in_folders_of_model(image, authored)))
        {
            continue;
        }
        image_rank rank{image.place, image.name != name, -count_shared_folders(image.file, authored), image.depth, image.file.generic_string()};
        if(best == nullptr || rank < best_rank)
        {
            best = &image;
            best_rank = std::move(rank);
        }
    }
    return best;
}

} // namespace mesh_import
} // namespace importer
} // namespace unravel
