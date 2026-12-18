#include "render_texture.hpp"

#include <engine/meta/core/compiled_file.hpp>
#include <filesystem/file_istream.h>
#include <serialization/associative_archive.h>
#include <serialization/binary_archive.h>

#include <fstream>

namespace unravel
{

REFLECT(render_texture_desc)
{
    entt::meta_factory<render_texture_image>{}
        .type("render_texture_image"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "render_texture_image"},
            entt::attribute{"pretty_name", "Render Texture Image"},
        })
        .data<render_texture_image::final_image>("final_image"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "final_image"},
            entt::attribute{"pretty_name", "Final"},
        })
        .data<render_texture_image::scene_light>("scene_light"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "scene_light"},
            entt::attribute{"pretty_name", "Scene Light"},
        });

    entt::meta_factory<render_texture_filter>{}
        .type("render_texture_filter"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "render_texture_filter"},
            entt::attribute{"pretty_name", "Render Texture Filter"},
        })
        .data<render_texture_filter::linear>("linear"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "linear"},
            entt::attribute{"pretty_name", "Linear"},
        })
        .data<render_texture_filter::point>("point"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "point"},
            entt::attribute{"pretty_name", "Point"},
        });

    entt::meta_factory<render_texture_desc>{}
        .type("render_texture_desc"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "render_texture_desc"},
            entt::attribute{"pretty_name", "Render Texture"},
        })
        .data<&render_texture_desc::width>("width"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "width"},
            entt::attribute{"pretty_name", "Width"},
            entt::attribute{"tooltip",
                            "The texture's width in pixels. A camera that renders into it renders at its size, whatever "
                            "the screen's. A device makes it no larger than its largest texture."},
            entt::attribute{"min", render_texture_desc::MIN_SIZE},
            entt::attribute{"max", 16384u},
        })
        .data<&render_texture_desc::height>("height"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "height"},
            entt::attribute{"pretty_name", "Height"},
            entt::attribute{"tooltip",
                            "The texture's height in pixels. A camera that renders into it renders at its size, whatever "
                            "the screen's. A device makes it no larger than its largest texture."},
            entt::attribute{"min", render_texture_desc::MIN_SIZE},
            entt::attribute{"max", 16384u},
        })
        .data<&render_texture_desc::image>("image"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "image"},
            entt::attribute{"pretty_name", "Image"},
            entt::attribute{"tooltip",
                            "What a camera writes into the texture. Final is its finished picture, as the screen would "
                            "show it: a UI image shows it as it is, and a material reads it as light. Scene Light is the "
                            "light the camera sees, before exposure, bloom, tone mapping and post-process materials: put "
                            "it in a material's Emissive for a monitor or a mirror, and the camera looking at it exposes "
                            "and tone maps it once, with the rest of its scene. It holds no world-space UI or 3D text, "
                            "which draw as display values. A UI image shows Scene Light unexposed, light above 1 "
                            "clipped."},
        })
        .data<&render_texture_desc::filter>("filter"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "filter"},
            entt::attribute{"pretty_name", "Filter"},
            entt::attribute{"tooltip",
                            "How a reader blends the texture's pixels. Linear: smooth. Point: the nearest pixel, with "
                            "hard edges, for pixel art."},
        });
}

SAVE(render_texture_desc)
{
    try_save(ar, ser20::make_nvp("width", obj.width));
    try_save(ar, ser20::make_nvp("height", obj.height));
    try_save(ar, ser20::make_nvp("image", obj.image));
    try_save(ar, ser20::make_nvp("filter", obj.filter));
}
SAVE_INSTANTIATE(render_texture_desc, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(render_texture_desc, ser20::oarchive_binary_t);

LOAD(render_texture_desc)
{
    try_load(ar, ser20::make_nvp("width", obj.width));
    try_load(ar, ser20::make_nvp("height", obj.height));
    try_load(ar, ser20::make_nvp("image", obj.image));
    try_load(ar, ser20::make_nvp("filter", obj.filter));
}
LOAD_INSTANTIATE(render_texture_desc, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(render_texture_desc, ser20::iarchive_binary_t);

void save_to_file(const std::string& absolute_path, const render_texture_desc& desc)
{
    std::ofstream stream(absolute_path);
    if(stream.good())
    {
        auto ar = ser20::create_oarchive_associative(stream);
        try_save(ar, ser20::make_nvp("render_texture", desc));
    }
}

void save_to_file_bin(const std::string& absolute_path, const render_texture_desc& desc)
{
    write_compiled_file(absolute_path, "render_texture", desc);
}

auto load_from_file(const std::string& absolute_path, render_texture_desc& desc) -> bool
{
    fs::file_istream input(absolute_path);
    if(!input.is_open())
    {
        return false;
    }
    auto ar = ser20::create_iarchive_associative(input);
    return try_load(ar, ser20::make_nvp("render_texture", desc));
}

auto load_from_file_bin(const std::string& absolute_path, render_texture_desc& desc) -> bool
{
    return load_compiled_file(absolute_path, "render_texture", desc);
}
} // namespace unravel
