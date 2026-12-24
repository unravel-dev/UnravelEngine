#pragma once

#include <filesystem/filesystem.h>
#include <hpp/optional.hpp>

#include <string>
#include <unordered_map>
#include <vector>

namespace unravel
{
namespace importer
{
namespace mesh_import
{

/**
 * @brief Finds the textures a model names at paths that hold no file (the artist's own folders, a texture folder the
 *        project keeps elsewhere) by their file names.
 *
 * It looks in the model's own folder with everything under it, then in the texture folders ("textures", "maps", ...)
 * beside each folder above, nearest first, up to the protocol's data folder; never in the whole project. A model that
 * lies directly in the data folder looks in the texture folders there alone. Letter case never matters. Of several
 * files in one place the one with the authored extension wins, then the one whose folders match the end of the authored
 * path furthest, then the one fewest folders down, then the first by name.
 *
 * A name that only says which map it is ("diffuse", "texture_0") is one many models have. A file of such a name counts
 * only when every folder it lies in below the place is a texture folder, one the authored path names, or named as the
 * model or its folder is, so a model never takes another one's map.
 *
 * Each place is listed once, when a texture is not found in the nearer ones.
 */
class texture_search
{
public:
    /// @p model_file is the model's file name.
    texture_search(const fs::path& model_dir, const fs::path& model_file);

    /// The file for the texture @p authored names, relative to the model's folder; nullopt when there is none.
    auto find(const fs::path& authored) -> hpp::optional<fs::path>;

private:
    struct image_file
    {
        fs::path file;
        /// Lower-case file name and its stem.
        std::string name;
        std::string stem;
        /// Which place it was found in: 0 for the model's own folder, then the folders above, nearest first.
        size_t place{};
        /// How many folders it lies under that place's folder, or under the texture folder there.
        size_t depth{};
    };

    auto find_uncached(const fs::path& authored) -> hpp::optional<fs::path>;
    auto find_listed(const fs::path& authored) const -> const image_file*;
    /// Whether the folders of @p image say it may be the model's texture @p authored, whatever its name.
    auto lies_in_folders_of_model(const image_file& image, const fs::path& authored) const -> bool;
    /// Adds the images of the nearest place not listed yet; false when every place is listed.
    auto list_next_place() -> bool;
    void list_texture_folders(const fs::path& folder, size_t place);
    void list_images(const fs::path& folder, size_t place);

    fs::path model_dir_;
    fs::path model_name_;
    /// The images of the places listed so far, nearest place first.
    std::vector<image_file> images_;
    /// The folder of the next place to list, on disk and as a protocol path; empty when every place is listed.
    fs::path next_folder_;
    fs::path next_key_;
    size_t place_count_{};
    /// What each authored path found, so a texture several slots name is looked for, and logged, once.
    std::unordered_map<std::string, hpp::optional<fs::path>> found_;
};

} // namespace mesh_import
} // namespace importer
} // namespace unravel
