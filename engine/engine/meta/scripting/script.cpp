#include "script.hpp"

#include <fstream>
#include <filesystem/file_istream.h>
#include <filesystem/pack.h>
#include <serialization/associative_archive.h>
#include <serialization/binary_archive.h>

namespace unravel
{

REFLECT(script)
{
    entt::meta_factory<script>{}
        .type("script"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "script"},
            entt::attribute{"pretty_name", "Script"},
        });
}

REFLECT(plugin_library)
{
    entt::meta_factory<plugin_library>{}
        .type("plugin_library"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "plugin_library"},
            entt::attribute{"pretty_name", "Library"},
        });
}

SAVE(script)
{

}
SAVE_INSTANTIATE(script, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(script, ser20::oarchive_binary_t);

LOAD(script)
{

}
LOAD_INSTANTIATE(script, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(script, ser20::iarchive_binary_t);

void save_to_file(const std::string& absolute_path, const script::sptr& obj)
{
    std::ofstream stream(absolute_path);
    if(stream.good())
    {
        auto ar = ser20::create_oarchive_associative(stream);
        try_save(ar, ser20::make_nvp("script", *obj));
    }
}

void load_from_file(const std::string& absolute_path, script::sptr& obj)
{
    fs::file_istream input(absolute_path);
    if(!input.is_open())
    {
        return;
    }
    auto ar = ser20::create_iarchive_associative(input);
    try_load(ar, ser20::make_nvp("script", *obj));
}

} // namespace unravel
