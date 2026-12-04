#include "ui_tree.hpp"
#include <filesystem/filesystem.h>
#include <filesystem/file_istream.h>
#include <filesystem/pack.h>
#include <fstream>
#include <serialization/associative_archive.h>
#include <serialization/binary_archive.h>
#include <engine/meta/core/compiled_file.hpp>

namespace unravel
{
REFLECT(ui_tree)
{
    // Register ui_tree with entt
    entt::meta_factory<ui_tree>{}
        .type("ui_tree"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "ui_tree"},
            entt::attribute{"pretty_name", "Visual Tree"},
            entt::attribute{"category", "UI"},
        })
        .data<&ui_tree::content>("content"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "content"},
            entt::attribute{"pretty_name", "Content"},
            entt::attribute{"tooltip", "The HTML/RML content of the visual tree"},
            entt::attribute{"multiline", true},
            entt::attribute{"type", "code"},
            entt::attribute{"wrap", true},
        });
}

SAVE(ui_tree)
{
    try_save(ar, ser20::make_nvp("content", obj.content));
}
SAVE_INSTANTIATE(ui_tree, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(ui_tree, ser20::oarchive_binary_t);

LOAD(ui_tree)
{
    try_load(ar, ser20::make_nvp("content", obj.content));
}
LOAD_INSTANTIATE(ui_tree, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(ui_tree, ser20::iarchive_binary_t);

void save_to_file(const std::string& absolute_path, const ui_tree::sptr& obj)
{
    std::ofstream stream(absolute_path);
    if(stream.good())
    {
        stream.write(obj->content.c_str(), obj->content.size());
    }
}

void save_to_file_bin(const std::string& absolute_path, const ui_tree::sptr& obj)
{
    write_compiled_file(absolute_path, "ui_tree", *obj);
}

auto load_from_file(const std::string& absolute_path, ui_tree::sptr& obj) -> bool
{
    auto input = fs::open_readable_stream(absolute_path);
    if(!input)
    {
        return false;
    }
    obj->content = fs::read_stream_str(*input);
    return true;
}

void load_from_file_bin(const std::string& absolute_path, ui_tree::sptr& obj)
{
    load_compiled_file(absolute_path, "ui_tree", *obj);
}

} // namespace unravel
