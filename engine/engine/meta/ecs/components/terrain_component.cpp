#include "terrain_component.hpp"

#include <engine/meta/assets/asset_handle.hpp>
#include <engine/meta/core/common/basetypes.hpp>
#include <engine/meta/core/math/vector.hpp>
#include <engine/meta/terrain/terrain_data.hpp>

#include <serialization/associative_archive.h>
#include <serialization/binary_archive.h>

#include <cinttypes>
#include <cstdio>
#include <string>

namespace unravel
{

namespace
{
/// @p key as 16 hex digits: a JSON number would round a 64-bit key.
auto format_bake_key(uint64_t key) -> std::string
{
    char text[17] = {};
    std::snprintf(text, sizeof(text), "%016" PRIx64, key);
    return text;
}

/// The key 16 hex digits hold; 0 for anything else.
auto parse_bake_key(const std::string& text) -> uint64_t
{
    if(text.empty() || text.size() > 16)
    {
        return 0;
    }
    uint64_t key = 0;
    for(const char c : text)
    {
        uint64_t digit = 0;
        if(c >= '0' && c <= '9')
        {
            digit = uint64_t(c - '0');
        }
        else if(c >= 'a' && c <= 'f')
        {
            digit = uint64_t(c - 'a' + 10);
        }
        else if(c >= 'A' && c <= 'F')
        {
            digit = uint64_t(c - 'A' + 10);
        }
        else
        {
            return 0;
        }
        key = key * 16 + digit;
    }
    return key;
}
} // namespace

REFLECT(terrain_modifier_settings)
{
    entt::meta_factory<terrain_modifier_settings>{}
        .type("terrain_modifier_settings"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "terrain_modifier_settings"},
            entt::attribute{"pretty_name", "Terrain Modifier"},
        })
        .data<&terrain_modifier_settings::enabled>("enabled"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "enabled"},
            entt::attribute{"pretty_name", "Enabled"},
            entt::attribute{"tooltip", "The modifier shapes the terrain under it. Off, the terrain is baked as if it were not there."},
        })
        .data<&terrain_modifier_settings::order>("order"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "order"},
            entt::attribute{"pretty_name", "Order"},
            entt::attribute{"step", 1.0f},
            entt::attribute{"tooltip", "Where the modifier applies among the terrain's modifiers: lower first. A later modifier works on what the earlier ones left, so a sculpt layer goes after the heightmap it refines."},
        });
}

SAVE(terrain_modifier_settings)
{
    try_save(ar, ser20::make_nvp("enabled", obj.enabled));
    try_save(ar, ser20::make_nvp("order", obj.order));
}
SAVE_INSTANTIATE(terrain_modifier_settings, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(terrain_modifier_settings, ser20::oarchive_binary_t);

LOAD(terrain_modifier_settings)
{
    try_load(ar, ser20::make_nvp("enabled", obj.enabled));
    try_load(ar, ser20::make_nvp("order", obj.order));
}
LOAD_INSTANTIATE(terrain_modifier_settings, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(terrain_modifier_settings, ser20::iarchive_binary_t);

REFLECT(terrain_height_blend)
{
    entt::meta_factory<terrain_height_blend>{}
        .type("terrain_height_blend"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "terrain_height_blend"},
            entt::attribute{"pretty_name", "Blend"},
        })
        .data<terrain_height_blend::replace>("replace"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "replace"},
            entt::attribute{"pretty_name", "Replace"},
        })
        .data<terrain_height_blend::add>("add"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "add"},
            entt::attribute{"pretty_name", "Add"},
        })
        .data<terrain_height_blend::max>("max"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "max"},
            entt::attribute{"pretty_name", "Raise Only"},
        })
        .data<terrain_height_blend::min>("min"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "min"},
            entt::attribute{"pretty_name", "Lower Only"},
        });
}

REFLECT(terrain_flatten_mode)
{
    entt::meta_factory<terrain_flatten_mode>{}
        .type("terrain_flatten_mode"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "terrain_flatten_mode"},
            entt::attribute{"pretty_name", "Mode"},
        })
        .data<terrain_flatten_mode::flatten>("flatten"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "flatten"},
            entt::attribute{"pretty_name", "Flatten"},
        })
        .data<terrain_flatten_mode::raise>("raise"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "raise"},
            entt::attribute{"pretty_name", "Raise Only"},
        })
        .data<terrain_flatten_mode::lower>("lower"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "lower"},
            entt::attribute{"pretty_name", "Lower Only"},
        });
}

REFLECT(terrain_noise_settings)
{
    entt::meta_factory<terrain_noise_settings>{}
        .type("terrain_noise_settings"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "terrain_noise_settings"},
            entt::attribute{"pretty_name", "Noise"},
        })
        .data<&terrain_noise_settings::amplitude>("amplitude"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "amplitude"},
            entt::attribute{"pretty_name", "Amplitude"},
            entt::attribute{"step", 0.1f},
            entt::attribute{"tooltip", "The most the noise raises or lowers the ground, in metres."},
        })
        .data<&terrain_noise_settings::wavelength>("wavelength"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "wavelength"},
            entt::attribute{"pretty_name", "Wavelength"},
            entt::attribute{"min", 0.01f},
            entt::attribute{"step", 0.5f},
            entt::attribute{"tooltip", "The size of the noise's largest bumps, in metres."},
        })
        .data<&terrain_noise_settings::octaves>("octaves"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "octaves"},
            entt::attribute{"pretty_name", "Octaves"},
            entt::attribute{"min", 1u},
            entt::attribute{"max", 8u},
            entt::attribute{"tooltip", "Layers of finer noise over the largest, each half the size and height of the one before."},
        })
        .data<&terrain_noise_settings::seed>("seed"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "seed"},
            entt::attribute{"pretty_name", "Seed"},
            entt::attribute{"tooltip", "Picks another noise of the same kind."},
        })
        .data<&terrain_noise_settings::falloff>("falloff"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "falloff"},
            entt::attribute{"pretty_name", "Falloff"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 0.1f},
            entt::attribute{"tooltip", "The metres inside the rectangle's edge over which the noise fades in."},
        });
}

SAVE(terrain_noise_settings)
{
    try_save(ar, ser20::make_nvp("amplitude", obj.amplitude));
    try_save(ar, ser20::make_nvp("wavelength", obj.wavelength));
    try_save(ar, ser20::make_nvp("octaves", obj.octaves));
    try_save(ar, ser20::make_nvp("seed", obj.seed));
    try_save(ar, ser20::make_nvp("falloff", obj.falloff));
}
SAVE_INSTANTIATE(terrain_noise_settings, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(terrain_noise_settings, ser20::oarchive_binary_t);

LOAD(terrain_noise_settings)
{
    try_load(ar, ser20::make_nvp("amplitude", obj.amplitude));
    try_load(ar, ser20::make_nvp("wavelength", obj.wavelength));
    try_load(ar, ser20::make_nvp("octaves", obj.octaves));
    try_load(ar, ser20::make_nvp("seed", obj.seed));
    try_load(ar, ser20::make_nvp("falloff", obj.falloff));
}
LOAD_INSTANTIATE(terrain_noise_settings, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(terrain_noise_settings, ser20::iarchive_binary_t);

REFLECT(terrain_layer)
{
    entt::meta_factory<terrain_layer>{}
        .type("terrain_layer"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "terrain_layer"},
            entt::attribute{"pretty_name", "Terrain Layer"},
        })
        .data<&terrain_layer::name>("name"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "name"},
            entt::attribute{"pretty_name", "Name"},
            entt::attribute{"tooltip", "What the layer is called where paint modifiers and layer lists show it."},
        })
        .data<&terrain_layer::albedo>("albedo"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "albedo"},
            entt::attribute{"pretty_name", "Albedo"},
            entt::attribute{"tooltip", "The layer's color. Its alpha is the layer's height: where two layers meet, the higher one shows. Every layer's color texture takes the size and format of the first layer's."},
        })
        .data<&terrain_layer::normal>("normal"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "normal"},
            entt::attribute{"pretty_name", "Normal"},
            entt::attribute{"tooltip", "The layer's normal map. Empty, the layer is flat. Every layer's normal map takes the size and format of the first layer's."},
        })
        .data<&terrain_layer::size>("size"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "size"},
            entt::attribute{"pretty_name", "Size"},
            entt::attribute{"min", 0.01f},
            entt::attribute{"step", 0.1f},
            entt::attribute{"tooltip", "The metres one repeat of the layer's textures covers."},
        })
        .data<&terrain_layer::roughness>("roughness"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "roughness"},
            entt::attribute{"pretty_name", "Roughness"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 1.0f},
            entt::attribute{"tooltip", "How rough the layer's surface is: 0 a mirror, 1 fully matte."},
        })
        .data<&terrain_layer::normal_strength>("normal_strength"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "normal_strength"},
            entt::attribute{"pretty_name", "Normal Strength"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 0.05f},
            entt::attribute{"tooltip", "How strongly the normal map bends the light: 0 flat, 1 as the map is."},
        })
        .data<&terrain_layer::rotation>("rotation"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "rotation"},
            entt::attribute{"pretty_name", "Rotation"},
            entt::attribute{"min", -180.0f},
            entt::attribute{"max", 180.0f},
            entt::attribute{"step", 1.0f},
            entt::attribute{"tooltip", "The degrees the layer's textures are turned on the ground. Turning layers by different amounts keeps their repeats from lining up."},
        })
        .data<&terrain_layer::break_up_tiling>("break_up_tiling"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "break_up_tiling"},
            entt::attribute{"pretty_name", "Break Up Tiling"},
            entt::attribute{"tooltip", "Hides the repeat of the layer's textures by reading them twice, at offsets that change across the ground, and blending the two. The layer costs twice the texture reads where it is painted."},
        })
        .data<&terrain_layer::far_size>("far_size"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "far_size"},
            entt::attribute{"pretty_name", "Far Size"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 0.5f},
            entt::attribute{"tooltip", "The metres one repeat covers far from the camera, so a small repeat does not show as a pattern from afar. At 0 the layer keeps its Size at every distance. Where both sizes blend, the layer reads its textures twice."},
        })
        .data<&terrain_layer::far_distance>("far_distance"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "far_distance"},
            entt::attribute{"pretty_name", "Far Distance"},
            entt::attribute{"min", 1.0f},
            entt::attribute{"step", 1.0f},
            entt::attribute{"tooltip", "How many metres from the camera Far Size has fully taken over. It starts blending in at half that distance."},
        })
        .data<&terrain_layer::physics>("physics"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "physics"},
            entt::attribute{"pretty_name", "Physics Material"},
            entt::attribute{"tooltip",
                            "The grip and bounce the ground has where this layer is painted most. Empty, the terrain's "
                            "own Physics Material applies."},
        });
}

SAVE(terrain_layer)
{
    try_save(ar, ser20::make_nvp("name", obj.name));
    try_save(ar, ser20::make_nvp("albedo", obj.albedo));
    try_save(ar, ser20::make_nvp("normal", obj.normal));
    try_save(ar, ser20::make_nvp("size", obj.size));
    try_save(ar, ser20::make_nvp("roughness", obj.roughness));
    try_save(ar, ser20::make_nvp("normal_strength", obj.normal_strength));
    try_save(ar, ser20::make_nvp("physics", obj.physics));
    try_save(ar, ser20::make_nvp("rotation", obj.rotation));
    try_save(ar, ser20::make_nvp("break_up_tiling", obj.break_up_tiling));
    try_save(ar, ser20::make_nvp("far_size", obj.far_size));
    try_save(ar, ser20::make_nvp("far_distance", obj.far_distance));
}
SAVE_INSTANTIATE(terrain_layer, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(terrain_layer, ser20::oarchive_binary_t);

LOAD(terrain_layer)
{
    try_load(ar, ser20::make_nvp("name", obj.name));
    try_load(ar, ser20::make_nvp("albedo", obj.albedo));
    try_load(ar, ser20::make_nvp("normal", obj.normal));
    try_load(ar, ser20::make_nvp("size", obj.size));
    try_load(ar, ser20::make_nvp("roughness", obj.roughness));
    try_load(ar, ser20::make_nvp("normal_strength", obj.normal_strength));
    try_load(ar, ser20::make_nvp("physics", obj.physics));
    try_load(ar, ser20::make_nvp("rotation", obj.rotation));
    try_load(ar, ser20::make_nvp("break_up_tiling", obj.break_up_tiling));
    try_load(ar, ser20::make_nvp("far_size", obj.far_size));
    try_load(ar, ser20::make_nvp("far_distance", obj.far_distance));
}
LOAD_INSTANTIATE(terrain_layer, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(terrain_layer, ser20::iarchive_binary_t);

REFLECT(terrain_component)
{
    entt::meta_factory<terrain_component>{}
        .type("terrain_component"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "terrain_component"},
            entt::attribute{"category", "Terrain"},
            entt::attribute{"pretty_name", "Terrain"},
        })
        .func<&component_meta<terrain_component>::exists>("component_exists"_hs)
        .func<&component_meta<terrain_component>::add>("component_add"_hs)
        .func<&component_meta<terrain_component>::remove>("component_remove"_hs)
        .func<&component_meta<terrain_component>::save>("component_save"_hs)
        .func<&component_meta<terrain_component>::load>("component_load"_hs)
        .data<&terrain_component::set_layout, &terrain_component::get_layout>("layout"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "layout"},
            entt::attribute{"pretty_name", "Layout"},
            // The grid's settings are the component's own rows.
            entt::attribute{"flattable", true},
        })
        .data<&terrain_component::set_material, &terrain_component::get_material>("material"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "material"},
            entt::attribute{"pretty_name", "Material"},
            entt::attribute{"tooltip", "The surface material: a Surface graph, whose Texture Coordinate runs in metres within each tile. A graph with its own vertex stage (World Position Offset, Vertex Interpolators, Vertex Color, a second UV set) draws the default surface on a terrain."},
        })
        .data<&terrain_component::set_patch_quads, &terrain_component::get_patch_quads>("patch_quads"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "patch_quads"},
            entt::attribute{"pretty_name", "Patch Resolution"},
            entt::attribute{"min", 16u},
            entt::attribute{"max", 64u},
            entt::attribute{"tooltip", "Quads along the edge of each patch the terrain is drawn in: 16, 32 or 64. More draws finer detail at every distance and costs more vertices."},
        })
        .data<&terrain_component::set_detail_distance, &terrain_component::get_detail_distance>("detail_distance"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "detail_distance"},
            entt::attribute{"pretty_name", "Detail Distance"},
            entt::attribute{"min", 1.0f},
            entt::attribute{"step", 1.0f},
            entt::attribute{"tooltip", "How far from the camera, in metres, the terrain keeps every sample. Past it each part of the terrain draws as coarse as its shape allows within Project Settings > Graphics > Terrain > Pixel Error, and the levels blend into each other where they meet."},
        })
        .data<&terrain_component::set_layers, &terrain_component::get_layers>("layers"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "layers"},
            entt::attribute{"pretty_name", "Layers"},
            entt::attribute{"element_label", "Layer"},
            entt::attribute{"tooltip", "The surfaces the terrain can be painted with, at most 32. A material with a Terrain Layers node draws them where the Terrain Paint modifiers put them; the first covers what nothing paints."},
        })
        .data<&terrain_component::casts_shadows>("casts_shadows"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "casts_shadows"},
            entt::attribute{"pretty_name", "Cast Shadows"},
            entt::attribute{"tooltip", "The terrain casts shadows from the lights that cast them."},
        })
        .data<&terrain_component::collision>("collision"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "collision"},
            entt::attribute{"pretty_name", "Collision"},
            entt::attribute{"tooltip",
                            "The terrain collides while playing, as a static height field per tile. Holes let bodies "
                            "through."},
        })
        .data<&terrain_component::set_physics_material, &terrain_component::get_physics_material>("physics_material"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "physics_material"},
            entt::attribute{"pretty_name", "Physics Material"},
            entt::attribute{"tooltip", "The friction and bounce of the terrain's collision. Empty, it takes the default physics material."},
        });
}

REFLECT(terrain_heightmap_component)
{
    entt::meta_factory<terrain_heightmap_component>{}
        .type("terrain_heightmap_component"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "terrain_heightmap_component"},
            entt::attribute{"category", "Terrain"},
            entt::attribute{"pretty_name", "Terrain Heightmap"},
        })
        .func<&component_meta<terrain_heightmap_component>::exists>("component_exists"_hs)
        .func<&component_meta<terrain_heightmap_component>::add>("component_add"_hs)
        .func<&component_meta<terrain_heightmap_component>::remove>("component_remove"_hs)
        .func<&component_meta<terrain_heightmap_component>::save>("component_save"_hs)
        .func<&component_meta<terrain_heightmap_component>::load>("component_load"_hs)
        .data<&terrain_heightmap_component::modifier>("modifier"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "modifier"},
            entt::attribute{"pretty_name", "Modifier"},
            entt::attribute{"flattable", true},
        })
        .data<&terrain_heightmap_component::heightmap>("heightmap"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "heightmap"},
            entt::attribute{"pretty_name", "Heightmap"},
            entt::attribute{"tooltip", "A grey image of heights: black at Height Offset, white at Height Offset plus Height Scale. A 16-bit PNG or an EXR keeps every step; an 8-bit image gives 256 steps."},
        })
        .data<&terrain_heightmap_component::size>("size"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "size"},
            entt::attribute{"pretty_name", "Size"},
            entt::attribute{"min", 1.0f},
            entt::attribute{"step", 1.0f},
            entt::attribute{"tooltip", "The rectangle the image covers, in metres across X and Z, centred on the entity. The image's top row lies at its far edge."},
        })
        .data<&terrain_heightmap_component::height_offset>("height_offset"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "height_offset"},
            entt::attribute{"pretty_name", "Height Offset"},
            entt::attribute{"step", 0.1f},
            entt::attribute{"tooltip", "The height of the image's black, in metres above the terrain's entity."},
        })
        .data<&terrain_heightmap_component::height_scale>("height_scale"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "height_scale"},
            entt::attribute{"pretty_name", "Height Scale"},
            entt::attribute{"step", 0.1f},
            entt::attribute{"tooltip", "The height of the image's white above its black, in metres."},
        })
        .data<&terrain_heightmap_component::blend>("blend"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "blend"},
            entt::attribute{"pretty_name", "Blend"},
            entt::attribute{"tooltip", "How the image's heights meet the ground the modifiers before it left. Replace sets them. Add raises the ground by them, as a sculpt layer does. Raise Only and Lower Only stamp a shape that only raises or only lowers."},
        })
        .data<&terrain_heightmap_component::falloff>("falloff"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "falloff"},
            entt::attribute{"pretty_name", "Falloff"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 0.1f},
            entt::attribute{"tooltip", "The metres inside the rectangle's edge over which the image fades in."},
        });
}

SAVE(terrain_component)
{
    try_save(ar, ser20::make_nvp("layout", obj.get_layout()));
    try_save(ar, ser20::make_nvp("material", obj.get_material()));
    try_save(ar, ser20::make_nvp("patch_quads", obj.get_patch_quads()));
    try_save(ar, ser20::make_nvp("detail_distance", obj.get_detail_distance()));
    try_save(ar, ser20::make_nvp("casts_shadows", obj.casts_shadows));
    try_save(ar, ser20::make_nvp("collision", obj.collision));
    try_save(ar, ser20::make_nvp("physics_material", obj.get_physics_material()));
    try_save(ar, ser20::make_nvp("bake_key", format_bake_key(obj.get_bake_key())));
    try_save(ar, ser20::make_nvp("layers", obj.get_layers()));
}
SAVE_INSTANTIATE(terrain_component, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(terrain_component, ser20::oarchive_binary_t);

LOAD(terrain_component)
{
    terrain_layout layout = obj.get_layout();
    if(try_load(ar, ser20::make_nvp("layout", layout)))
    {
        obj.set_layout(layout);
    }
    asset_handle<material> mat = obj.get_material();
    if(try_load(ar, ser20::make_nvp("material", mat)))
    {
        obj.set_material(mat);
    }
    uint32_t patch_quads = obj.get_patch_quads();
    if(try_load(ar, ser20::make_nvp("patch_quads", patch_quads)))
    {
        obj.set_patch_quads(patch_quads);
    }
    float detail_distance = obj.get_detail_distance();
    if(try_load(ar, ser20::make_nvp("detail_distance", detail_distance)))
    {
        obj.set_detail_distance(detail_distance);
    }
    try_load(ar, ser20::make_nvp("casts_shadows", obj.casts_shadows));
    try_load(ar, ser20::make_nvp("collision", obj.collision));
    asset_handle<physics_material> physics = obj.get_physics_material();
    if(try_load(ar, ser20::make_nvp("physics_material", physics)))
    {
        obj.set_physics_material(physics);
    }
    std::string bake_key;
    if(try_load(ar, ser20::make_nvp("bake_key", bake_key)))
    {
        obj.set_bake_key(parse_bake_key(bake_key));
    }
    // Starts from the live layers, so a layer field a prefab replay leaves out keeps its value.
    auto layers = obj.get_layers();
    if(try_load(ar, ser20::make_nvp("layers", layers)))
    {
        obj.set_layers(layers);
    }
}
LOAD_INSTANTIATE(terrain_component, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(terrain_component, ser20::iarchive_binary_t);

SAVE(terrain_heightmap_component)
{
    try_save(ar, ser20::make_nvp("modifier", obj.modifier));
    try_save(ar, ser20::make_nvp("heightmap", obj.heightmap));
    try_save(ar, ser20::make_nvp("size", obj.size));
    try_save(ar, ser20::make_nvp("height_offset", obj.height_offset));
    try_save(ar, ser20::make_nvp("height_scale", obj.height_scale));
    try_save(ar, ser20::make_nvp("blend", obj.blend));
    try_save(ar, ser20::make_nvp("falloff", obj.falloff));
}
SAVE_INSTANTIATE(terrain_heightmap_component, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(terrain_heightmap_component, ser20::oarchive_binary_t);

LOAD(terrain_heightmap_component)
{
    try_load(ar, ser20::make_nvp("modifier", obj.modifier));
    try_load(ar, ser20::make_nvp("heightmap", obj.heightmap));
    try_load(ar, ser20::make_nvp("size", obj.size));
    try_load(ar, ser20::make_nvp("height_offset", obj.height_offset));
    try_load(ar, ser20::make_nvp("height_scale", obj.height_scale));
    try_load(ar, ser20::make_nvp("blend", obj.blend));
    try_load(ar, ser20::make_nvp("falloff", obj.falloff));
}
LOAD_INSTANTIATE(terrain_heightmap_component, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(terrain_heightmap_component, ser20::iarchive_binary_t);

REFLECT(terrain_paint_component)
{
    entt::meta_factory<terrain_paint_component>{}
        .type("terrain_paint_component"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "terrain_paint_component"},
            entt::attribute{"category", "Terrain"},
            entt::attribute{"pretty_name", "Terrain Paint"},
        })
        .func<&component_meta<terrain_paint_component>::exists>("component_exists"_hs)
        .func<&component_meta<terrain_paint_component>::add>("component_add"_hs)
        .func<&component_meta<terrain_paint_component>::remove>("component_remove"_hs)
        .func<&component_meta<terrain_paint_component>::save>("component_save"_hs)
        .func<&component_meta<terrain_paint_component>::load>("component_load"_hs)
        .data<&terrain_paint_component::modifier>("modifier"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "modifier"},
            entt::attribute{"pretty_name", "Modifier"},
            entt::attribute{"flattable", true},
        })
        .data<&terrain_paint_component::layer>("layer"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "layer"},
            entt::attribute{"pretty_name", "Layer"},
            entt::attribute{"min", 0u},
            entt::attribute{"max", uint32_t(MAX_TERRAIN_LAYERS - 1)},
            entt::attribute{"tooltip", "The terrain layer it paints, counted from 0 in the terrain's Layers list."},
        })
        .data<&terrain_paint_component::weight_map>("weight_map"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "weight_map"},
            entt::attribute{"pretty_name", "Weight Map"},
            entt::attribute{"tooltip", "A grey image of where the layer goes: white paints it fully, black not at all. Empty, it paints the whole rectangle evenly."},
        })
        .data<&terrain_paint_component::size>("size"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "size"},
            entt::attribute{"pretty_name", "Size"},
            entt::attribute{"min", 1.0f},
            entt::attribute{"step", 1.0f},
            entt::attribute{"tooltip", "The rectangle it paints, in metres across X and Z, centred on the entity. The weight map's top row lies at its far edge."},
        })
        .data<&terrain_paint_component::strength>("strength"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "strength"},
            entt::attribute{"pretty_name", "Strength"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 1.0f},
            entt::attribute{"tooltip", "How much of the layer it paints at full weight: 1 covers what was there."},
        })
        .data<&terrain_paint_component::falloff>("falloff"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "falloff"},
            entt::attribute{"pretty_name", "Falloff"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 0.1f},
            entt::attribute{"tooltip", "The metres inside the rectangle's edge over which the paint fades in."},
        });
}

SAVE(terrain_paint_component)
{
    try_save(ar, ser20::make_nvp("modifier", obj.modifier));
    try_save(ar, ser20::make_nvp("layer", obj.layer));
    try_save(ar, ser20::make_nvp("weight_map", obj.weight_map));
    try_save(ar, ser20::make_nvp("size", obj.size));
    try_save(ar, ser20::make_nvp("strength", obj.strength));
    try_save(ar, ser20::make_nvp("falloff", obj.falloff));
}
SAVE_INSTANTIATE(terrain_paint_component, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(terrain_paint_component, ser20::oarchive_binary_t);

LOAD(terrain_paint_component)
{
    try_load(ar, ser20::make_nvp("modifier", obj.modifier));
    try_load(ar, ser20::make_nvp("layer", obj.layer));
    try_load(ar, ser20::make_nvp("weight_map", obj.weight_map));
    try_load(ar, ser20::make_nvp("size", obj.size));
    try_load(ar, ser20::make_nvp("strength", obj.strength));
    try_load(ar, ser20::make_nvp("falloff", obj.falloff));
}
LOAD_INSTANTIATE(terrain_paint_component, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(terrain_paint_component, ser20::iarchive_binary_t);

REFLECT(terrain_flatten_component)
{
    entt::meta_factory<terrain_flatten_component>{}
        .type("terrain_flatten_component"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "terrain_flatten_component"},
            entt::attribute{"category", "Terrain"},
            entt::attribute{"pretty_name", "Terrain Flatten"},
        })
        .func<&component_meta<terrain_flatten_component>::exists>("component_exists"_hs)
        .func<&component_meta<terrain_flatten_component>::add>("component_add"_hs)
        .func<&component_meta<terrain_flatten_component>::remove>("component_remove"_hs)
        .func<&component_meta<terrain_flatten_component>::save>("component_save"_hs)
        .func<&component_meta<terrain_flatten_component>::load>("component_load"_hs)
        .data<&terrain_flatten_component::modifier>("modifier"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "modifier"},
            entt::attribute{"pretty_name", "Modifier"},
            entt::attribute{"flattable", true},
        })
        .data<&terrain_flatten_component::size>("size"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "size"},
            entt::attribute{"pretty_name", "Size"},
            entt::attribute{"min", 1.0f},
            entt::attribute{"step", 1.0f},
            entt::attribute{"tooltip", "The rectangle it flattens, in metres across X and Z, centred on the entity."},
        })
        .data<&terrain_flatten_component::mode>("mode"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "mode"},
            entt::attribute{"pretty_name", "Mode"},
            entt::attribute{"tooltip", "Flatten sets the ground to the entity's height. Raise Only lifts the ground below it, Lower Only cuts the ground above it."},
        })
        .data<&terrain_flatten_component::falloff>("falloff"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "falloff"},
            entt::attribute{"pretty_name", "Falloff"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 0.1f},
            entt::attribute{"tooltip", "The metres inside the rectangle's edge over which the ground slopes back to what it was."},
        });
}

SAVE(terrain_flatten_component)
{
    try_save(ar, ser20::make_nvp("modifier", obj.modifier));
    try_save(ar, ser20::make_nvp("size", obj.size));
    try_save(ar, ser20::make_nvp("mode", obj.mode));
    try_save(ar, ser20::make_nvp("falloff", obj.falloff));
}
SAVE_INSTANTIATE(terrain_flatten_component, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(terrain_flatten_component, ser20::oarchive_binary_t);

LOAD(terrain_flatten_component)
{
    try_load(ar, ser20::make_nvp("modifier", obj.modifier));
    try_load(ar, ser20::make_nvp("size", obj.size));
    try_load(ar, ser20::make_nvp("mode", obj.mode));
    try_load(ar, ser20::make_nvp("falloff", obj.falloff));
}
LOAD_INSTANTIATE(terrain_flatten_component, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(terrain_flatten_component, ser20::iarchive_binary_t);

REFLECT(terrain_noise_component)
{
    entt::meta_factory<terrain_noise_component>{}
        .type("terrain_noise_component"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "terrain_noise_component"},
            entt::attribute{"category", "Terrain"},
            entt::attribute{"pretty_name", "Terrain Noise"},
        })
        .func<&component_meta<terrain_noise_component>::exists>("component_exists"_hs)
        .func<&component_meta<terrain_noise_component>::add>("component_add"_hs)
        .func<&component_meta<terrain_noise_component>::remove>("component_remove"_hs)
        .func<&component_meta<terrain_noise_component>::save>("component_save"_hs)
        .func<&component_meta<terrain_noise_component>::load>("component_load"_hs)
        .data<&terrain_noise_component::modifier>("modifier"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "modifier"},
            entt::attribute{"pretty_name", "Modifier"},
            entt::attribute{"flattable", true},
        })
        .data<&terrain_noise_component::size>("size"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "size"},
            entt::attribute{"pretty_name", "Size"},
            entt::attribute{"min", 1.0f},
            entt::attribute{"step", 1.0f},
            entt::attribute{"tooltip", "The rectangle it roughens, in metres across X and Z, centred on the entity."},
        })
        .data<&terrain_noise_component::noise>("noise"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "noise"},
            entt::attribute{"pretty_name", "Noise"},
            entt::attribute{"flattable", true},
        });
}

SAVE(terrain_noise_component)
{
    try_save(ar, ser20::make_nvp("modifier", obj.modifier));
    try_save(ar, ser20::make_nvp("size", obj.size));
    try_save(ar, ser20::make_nvp("noise", obj.noise));
}
SAVE_INSTANTIATE(terrain_noise_component, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(terrain_noise_component, ser20::oarchive_binary_t);

LOAD(terrain_noise_component)
{
    try_load(ar, ser20::make_nvp("modifier", obj.modifier));
    try_load(ar, ser20::make_nvp("size", obj.size));
    try_load(ar, ser20::make_nvp("noise", obj.noise));
}
LOAD_INSTANTIATE(terrain_noise_component, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(terrain_noise_component, ser20::iarchive_binary_t);

REFLECT(terrain_hole_component)
{
    entt::meta_factory<terrain_hole_component>{}
        .type("terrain_hole_component"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "terrain_hole_component"},
            entt::attribute{"category", "Terrain"},
            entt::attribute{"pretty_name", "Terrain Hole"},
        })
        .func<&component_meta<terrain_hole_component>::exists>("component_exists"_hs)
        .func<&component_meta<terrain_hole_component>::add>("component_add"_hs)
        .func<&component_meta<terrain_hole_component>::remove>("component_remove"_hs)
        .func<&component_meta<terrain_hole_component>::save>("component_save"_hs)
        .func<&component_meta<terrain_hole_component>::load>("component_load"_hs)
        .data<&terrain_hole_component::modifier>("modifier"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "modifier"},
            entt::attribute{"pretty_name", "Modifier"},
            entt::attribute{"flattable", true},
        })
        .data<&terrain_hole_component::size>("size"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "size"},
            entt::attribute{"pretty_name", "Size"},
            entt::attribute{"min", 1.0f},
            entt::attribute{"step", 1.0f},
            entt::attribute{"tooltip", "The rectangle it cuts, in metres across X and Z, centred on the entity."},
        })
        .data<&terrain_hole_component::mask>("mask"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "mask"},
            entt::attribute{"pretty_name", "Mask"},
            entt::attribute{"tooltip", "A grey image of the hole: it cuts where the image is at least half white. Empty, it cuts the whole rectangle."},
        });
}

SAVE(terrain_hole_component)
{
    try_save(ar, ser20::make_nvp("modifier", obj.modifier));
    try_save(ar, ser20::make_nvp("size", obj.size));
    try_save(ar, ser20::make_nvp("mask", obj.mask));
}
SAVE_INSTANTIATE(terrain_hole_component, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(terrain_hole_component, ser20::oarchive_binary_t);

LOAD(terrain_hole_component)
{
    try_load(ar, ser20::make_nvp("modifier", obj.modifier));
    try_load(ar, ser20::make_nvp("size", obj.size));
    try_load(ar, ser20::make_nvp("mask", obj.mask));
}
LOAD_INSTANTIATE(terrain_hole_component, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(terrain_hole_component, ser20::iarchive_binary_t);

} // namespace unravel
