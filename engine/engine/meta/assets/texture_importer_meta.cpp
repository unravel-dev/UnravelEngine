#include "asset_importer_meta.hpp"

#include <engine/meta/core/common/basetypes.hpp>

#include <serialization/associative_archive.h>
#include <serialization/binary_archive.h>
#include <serialization/types/map.hpp>

namespace unravel
{

REFLECT(texture_importer_meta)
{
    entt::meta_factory<texture_importer_meta>{}
        .type("texture_importer_meta"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "texture_importer_meta"},
            entt::attribute{"pretty_name", "Texture Importer Meta"},
        })
        .func<&texture_importer_meta::get_meta_type>("get_meta_type"_hs)
        .func<&texture_importer_meta::get_static_meta_type>("get_static_meta_type"_hs)
        .func<&texture_importer_meta::as_derived>("as_derived"_hs);
    // Register texture_importer_meta::texture_size enum with entt
    entt::meta_factory<texture_importer_meta::texture_size>{}
        .type("texture_size"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "texture_size"},
            entt::attribute{"pretty_name", "Texture Size"},
        })
        .data<texture_importer_meta::texture_size::project_default>("project_default"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "project_default"},
            entt::attribute{"pretty_name", "Project Default"},
        })
        .data<texture_importer_meta::texture_size::size_32>("size_32"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "size_32"},
            entt::attribute{"pretty_name", "32"},
        })
        .data<texture_importer_meta::texture_size::size_64>("size_64"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "size_64"},
            entt::attribute{"pretty_name", "64"},
        })
        .data<texture_importer_meta::texture_size::size_128>("size_128"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "size_128"},
            entt::attribute{"pretty_name", "128"},
        })
        .data<texture_importer_meta::texture_size::size_256>("size_256"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "size_256"},
            entt::attribute{"pretty_name", "256"},
        })
        .data<texture_importer_meta::texture_size::size_512>("size_512"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "size_512"},
            entt::attribute{"pretty_name", "512"},
        })
        .data<texture_importer_meta::texture_size::size_1024>("size_1024"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "size_1024"},
            entt::attribute{"pretty_name", "1024"},
        })
        .data<texture_importer_meta::texture_size::size_2048>("size_2048"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "size_2048"},
            entt::attribute{"pretty_name", "2048"},
        })
        .data<texture_importer_meta::texture_size::size_4096>("size_4096"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "size_4096"},
            entt::attribute{"pretty_name", "4096"},
        })
        .data<texture_importer_meta::texture_size::size_8192>("size_8192"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "size_8192"},
            entt::attribute{"pretty_name", "8192"},
        })
        .data<texture_importer_meta::texture_size::size_16384>("size_16384"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "size_16384"},
            entt::attribute{"pretty_name", "16384"},
        });

    // Register texture_importer_meta::texture_type enum with entt
    entt::meta_factory<texture_importer_meta::texture_type>{}
        .type("texture_type"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "texture_type"},
            entt::attribute{"pretty_name", "Texture Type"},
        })
        .data<texture_importer_meta::texture_type::automatic>("automatic"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "automatic"},
            entt::attribute{"pretty_name", "Auto"},
        })
        .data<texture_importer_meta::texture_type::normal_map>("normal_map"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "normal_map"},
            entt::attribute{"pretty_name", "Normal Map"},
        })
        .data<texture_importer_meta::texture_type::equirect>("equirect"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "equirect"},
            entt::attribute{"pretty_name", "Equirect. Proj."},
        });

    // Register texture_importer_meta::color_space enum with entt
    entt::meta_factory<texture_importer_meta::color_space>{}
        .type("color_space"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "color_space"},
            entt::attribute{"pretty_name", "Color Space"},
        })
        .data<texture_importer_meta::color_space::automatic>("automatic"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "automatic"},
            entt::attribute{"pretty_name", "Auto (Raw)"},
        })
        .data<texture_importer_meta::color_space::srgb>("srgb"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "srgb"},
            entt::attribute{"pretty_name", "sRGB (Color)"},
        })
        .data<texture_importer_meta::color_space::linear>("linear"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "linear"},
            entt::attribute{"pretty_name", "Linear (Data)"},
        });

    entt::meta_factory<texture_importer_meta::normal_direction>{}
        .type("normal_direction"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "normal_direction"},
            entt::attribute{"pretty_name", "Normal Direction"},
        })
        .data<texture_importer_meta::normal_direction::automatic>("automatic"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "automatic"},
            entt::attribute{"pretty_name", "Auto"},
        })
        .data<texture_importer_meta::normal_direction::up>("up"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "up"},
            entt::attribute{"pretty_name", "Up"},
        })
        .data<texture_importer_meta::normal_direction::down>("down"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "down"},
            entt::attribute{"pretty_name", "Down"},
        });

    // Register texture_importer_meta::compression_quality enum with entt
    entt::meta_factory<texture_importer_meta::compression_quality>{}
        .type("compression_quality"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "compression_quality"},
            entt::attribute{"pretty_name", "Compression Quality"},
        })
        .data<texture_importer_meta::compression_quality::project_default>("project_default"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "project_default"},
            entt::attribute{"pretty_name", "Project Default"},
        })
        .data<texture_importer_meta::compression_quality::none>("none"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "none"},
            entt::attribute{"pretty_name", "None"},
        })
        .data<texture_importer_meta::compression_quality::low_quality>("low_quality"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "low_quality"},
            entt::attribute{"pretty_name", "Low Quality"},
        })
        .data<texture_importer_meta::compression_quality::normal_quality>("normal_quality"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "normal_quality"},
            entt::attribute{"pretty_name", "Normal Quality"},
        })
        .data<texture_importer_meta::compression_quality::high_quality>("high_quality"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "high_quality"},
            entt::attribute{"pretty_name", "High Quality"},
        });

    // Register texture_importer_meta::quality_meta with entt
    entt::meta_factory<texture_importer_meta::quality_meta>{}
        .type("quality_meta"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "quality_meta"},
            entt::attribute{"pretty_name", "Quality Meta"},
        })
        .data<&texture_importer_meta::quality_meta::max_size>("max_size"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "max_size"},
            entt::attribute{"pretty_name", "Max Size"},
        })
        .data<&texture_importer_meta::quality_meta::compression>("compression"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "compression"},
            entt::attribute{"pretty_name", "Compression"},
        });

    entt::meta_factory<texture_importer_meta::platform_quality_meta>{}
        .type("platform_quality_meta"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "platform_quality_meta"},
            entt::attribute{"pretty_name", "Platform Quality"},
        })
        .data<&texture_importer_meta::platform_quality_meta::is_overridden>("is_overridden"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "is_overridden"},
            entt::attribute{"pretty_name", "Override"},
            entt::attribute{"tooltip", "Compile with the quality below on this platform instead of the Default tab's."},
        })
        .data<&texture_importer_meta::platform_quality_meta::quality>("quality"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "quality"},
            entt::attribute{"pretty_name", "Quality"},
            entt::attribute{"tooltip", "Project Default here means the default of the profile being deployed."},
        });

    entt::meta_factory<texture_importer_meta::platforms_meta>{}
        .type("texture_platforms_meta"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "texture_platforms_meta"},
            entt::attribute{"pretty_name", "Platforms"},
        })
        .data<&texture_importer_meta::platforms_meta::desktop>("desktop"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "desktop"},
            entt::attribute{"pretty_name", "Desktop"},
        })
        .data<&texture_importer_meta::platforms_meta::android>("android"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "android"},
            entt::attribute{"pretty_name", "Android"},
        });

    // The alpha coverage rows only matter while mips are made, and the cutoff only while the coverage is kept.
    const auto makes_mips = entt::property_predicate<bool>(
        [](const entt::meta_any& object)
        {
            const auto* importer = object.try_cast<texture_importer_meta>();
            return importer != nullptr && importer->generate_mipmaps;
        });
    const auto keeps_coverage = entt::property_predicate<bool>(
        [](const entt::meta_any& object)
        {
            const auto* importer = object.try_cast<texture_importer_meta>();
            return importer != nullptr && importer->generate_mipmaps && importer->keep_alpha_coverage;
        });

    // Register texture_importer_meta with entt
    entt::meta_factory<texture_importer_meta>{}
        .type("texture_importer_meta"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "texture_importer_meta"},
            entt::attribute{"pretty_name", "Texture Importer Meta"},
        })
        .data<&texture_importer_meta::type>("type"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "type"},
            entt::attribute{"pretty_name", "Type"},
        })
        .data<&texture_importer_meta::colorspace>("colorspace"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "colorspace"},
            entt::attribute{"pretty_name", "Color Space"},
        })
        .data<&texture_importer_meta::generate_mipmaps>("generate_mipmaps"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "generate_mipmaps"},
            entt::attribute{"pretty_name", "Generate Mipmaps"},
        })
        .data<&texture_importer_meta::normal_y>("normal_y"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "normal_y"},
            entt::attribute{"pretty_name", "Normal Y"},
            entt::attribute{"tooltip",
                            "For a normal map: which way its green channel points. The engine reads normal maps with "
                            "green pointing up, and a map whose green points down is compiled turned over. Auto reads "
                            "the direction from the file's name or its texels."},
        })
        .data<&texture_importer_meta::keep_alpha_coverage>("keep_alpha_coverage"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "keep_alpha_coverage"},
            entt::attribute{"pretty_name", "Keep Alpha Coverage"},
            entt::attribute{"tooltip",
                            "Each mip keeps the share of texels that pass the alpha test that the full-size texture "
                            "has, so leaves, grass and fences that clip by this texture's alpha keep their coverage at "
                            "a distance instead of thinning out. A Foliage Type turns it on for the textures its "
                            "materials clip by."},
            entt::attribute{"predicate", makes_mips},
        })
        .data<&texture_importer_meta::alpha_cutoff>("alpha_cutoff"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "alpha_cutoff"},
            entt::attribute{"pretty_name", "Alpha Cutoff"},
            entt::attribute{"tooltip",
                            "The alpha the materials that read this texture clip at (their Opacity Mask Clip). The "
                            "coverage each mip keeps is the share of texels above it."},
            entt::attribute{"min", 0.01f},
            entt::attribute{"max", 0.99f},
            entt::attribute{"step", 0.01f},
            entt::attribute{"predicate", keeps_coverage},
        })
        .data<&texture_importer_meta::quality>("quality"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "quality"},
            entt::attribute{"pretty_name", "Quality"},
        })
        .data<&texture_importer_meta::platforms>("platforms"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "platforms"},
            entt::attribute{"pretty_name", "Platforms"},
            entt::attribute{"tooltip", "A platform's own quality, used instead of the quality above while it is overridden. Desktop is also what the editor compiles with."},
        });
}

SAVE(texture_importer_meta::quality_meta)
{
    try_save(ar, ser20::make_nvp("max_size", obj.max_size));
    try_save(ar, ser20::make_nvp("compression", obj.compression));
}
SAVE_INSTANTIATE(texture_importer_meta::quality_meta, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(texture_importer_meta::quality_meta, ser20::oarchive_binary_t);

LOAD(texture_importer_meta::quality_meta)
{
    try_load(ar, ser20::make_nvp("max_size", obj.max_size));
    try_load(ar, ser20::make_nvp("compression", obj.compression));
}
LOAD_INSTANTIATE(texture_importer_meta::quality_meta, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(texture_importer_meta::quality_meta, ser20::iarchive_binary_t);

SAVE(texture_importer_meta::platform_quality_meta)
{
    try_save(ar, ser20::make_nvp("is_overridden", obj.is_overridden));
    try_save(ar, ser20::make_nvp("quality", obj.quality));
}
SAVE_INSTANTIATE(texture_importer_meta::platform_quality_meta, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(texture_importer_meta::platform_quality_meta, ser20::oarchive_binary_t);

LOAD(texture_importer_meta::platform_quality_meta)
{
    try_load(ar, ser20::make_nvp("is_overridden", obj.is_overridden));
    try_load(ar, ser20::make_nvp("quality", obj.quality));
}
LOAD_INSTANTIATE(texture_importer_meta::platform_quality_meta, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(texture_importer_meta::platform_quality_meta, ser20::iarchive_binary_t);

SAVE(texture_importer_meta::platforms_meta)
{
    try_save(ar, ser20::make_nvp("desktop", obj.desktop));
    try_save(ar, ser20::make_nvp("android", obj.android));
}
SAVE_INSTANTIATE(texture_importer_meta::platforms_meta, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(texture_importer_meta::platforms_meta, ser20::oarchive_binary_t);

LOAD(texture_importer_meta::platforms_meta)
{
    try_load(ar, ser20::make_nvp("desktop", obj.desktop));
    try_load(ar, ser20::make_nvp("android", obj.android));
}
LOAD_INSTANTIATE(texture_importer_meta::platforms_meta, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(texture_importer_meta::platforms_meta, ser20::iarchive_binary_t);

SAVE(texture_importer_meta)
{
    try_save(ar, ser20::make_nvp("base_type", ser20::base_class<asset_importer_meta>(&obj)));
    try_save(ar, ser20::make_nvp("type", obj.type));
    try_save(ar, ser20::make_nvp("colorspace", obj.colorspace));
    try_save(ar, ser20::make_nvp("generate_mipmaps", obj.generate_mipmaps));
    try_save(ar, ser20::make_nvp("normal_y", obj.normal_y));
    try_save(ar, ser20::make_nvp("quality", obj.quality));
    try_save(ar, ser20::make_nvp("platforms", obj.platforms));
    try_save(ar, ser20::make_nvp("keep_alpha_coverage", obj.keep_alpha_coverage));
    try_save(ar, ser20::make_nvp("alpha_cutoff", obj.alpha_cutoff));
}
SAVE_INSTANTIATE(texture_importer_meta, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(texture_importer_meta, ser20::oarchive_binary_t);

LOAD(texture_importer_meta)
{
    try_load(ar, ser20::make_nvp("base_type", ser20::base_class<asset_importer_meta>(&obj)));
    try_load(ar, ser20::make_nvp("type", obj.type));
    try_load(ar, ser20::make_nvp("colorspace", obj.colorspace));
    try_load(ar, ser20::make_nvp("generate_mipmaps", obj.generate_mipmaps));
    // Settings saved with the Invert Normal Y checkbox: checked was a green-down map, unchecked said nothing.
    bool is_inverted = false;
    if(try_load(ar, ser20::make_nvp("invert_normal_y", is_inverted)) && is_inverted)
    {
        obj.normal_y = texture_importer_meta::normal_direction::down;
    }
    try_load(ar, ser20::make_nvp("normal_y", obj.normal_y));
    try_load(ar, ser20::make_nvp("quality", obj.quality));
    try_load(ar, ser20::make_nvp("platforms", obj.platforms));
    try_load(ar, ser20::make_nvp("keep_alpha_coverage", obj.keep_alpha_coverage));
    try_load(ar, ser20::make_nvp("alpha_cutoff", obj.alpha_cutoff));
}
LOAD_INSTANTIATE(texture_importer_meta, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(texture_importer_meta, ser20::iarchive_binary_t);

} // namespace unravel
