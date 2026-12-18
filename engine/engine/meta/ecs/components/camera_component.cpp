#include "camera_component.hpp"

#include <engine/meta/rendering/camera.hpp>
#include <engine/meta/layers/layer_mask.hpp>
#include <engine/meta/assets/asset_handle.hpp>
#include <engine/meta/core/math/vector.hpp>
#include <engine/meta/rendering/feature_limits.hpp>

#include <serialization/associative_archive.h>
#include <serialization/binary_archive.h>

namespace unravel
{
REFLECT(camera_component)
{
    entt::meta_factory<camera_background>{}
        .type("camera_background"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "camera_background"},
            entt::attribute{"pretty_name", "Camera Background"},
        })
        .data<camera_background::sky>("sky"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "sky"},
            entt::attribute{"pretty_name", "Sky"},
        })
        .data<camera_background::color>("color"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "color"},
            entt::attribute{"pretty_name", "Color"},
        })
        .data<camera_background::transparent>("transparent"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "transparent"},
            entt::attribute{"pretty_name", "Transparent"},
        });

    const auto share_row = [](const char* name, const char* pretty_name, const char* tooltip)
    {
        return entt::attributes{
            entt::attribute{"name", name},
            entt::attribute{"pretty_name", pretty_name},
            entt::attribute{"tooltip", tooltip},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 1.0f},
            entt::attribute{"step", 0.01f},
        };
    };
    entt::meta_factory<viewport_rect>{}
        .type("viewport_rect"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "viewport_rect"},
            entt::attribute{"pretty_name", "Viewport Rect"},
        })
        .data<&viewport_rect::x>("x"_hs)
        .custom<entt::attributes>(share_row("x", "X", "The rect's left edge, as a share of the screen's width."))
        .data<&viewport_rect::y>("y"_hs)
        .custom<entt::attributes>(share_row("y", "Y", "The rect's top edge, as a share of the screen's height."))
        .data<&viewport_rect::width>("width"_hs)
        .custom<entt::attributes>(share_row("width", "Width", "The rect's width, as a share of the screen's width."))
        .data<&viewport_rect::height>("height"_hs)
        .custom<entt::attributes>(share_row("height", "Height", "The rect's height, as a share of the screen's height."));

    const auto has_target = entt::property_predicate<bool>(
        [](const entt::meta_any& obj)
        {
            const auto* camera = obj.try_cast<camera_component>();
            return camera != nullptr && camera->has_target();
        });
    const auto renders_to_screen = entt::property_predicate<bool>(
        [](const entt::meta_any& obj)
        {
            const auto* camera = obj.try_cast<camera_component>();
            return camera != nullptr && !camera->has_target();
        });
    const auto shows_background_color = entt::property_predicate<bool>(
        [](const entt::meta_any& obj)
        {
            const auto* camera = obj.try_cast<camera_component>();
            return camera != nullptr && camera->get_background() == camera_background::color;
        });
    const auto limits_features = entt::property_predicate<bool>(
        [](const entt::meta_any& obj)
        {
            const auto* camera = obj.try_cast<camera_component>();
            return camera != nullptr && camera->get_limits_features();
        });

    entt::meta_factory<camera_component>{}
        .type("camera_component"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "camera_component"},
            entt::attribute{"category", "Rendering"},
            entt::attribute{"pretty_name", "Camera"},
        })
        .func<&component_meta<camera_component>::exists>("component_exists"_hs)
        .func<&component_meta<camera_component>::add>("component_add"_hs)
        .func<&component_meta<camera_component>::save>("component_save"_hs)
        .func<&component_meta<camera_component>::load>("component_load"_hs)
        .func<&component_meta<camera_component>::remove>("component_remove"_hs)
        .data<&camera_component::set_camera,
              static_cast<const camera& (camera_component::*)() const>(&camera_component::get_camera)>("camera"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "camera"},
            entt::attribute{"pretty_name", "Camera"},
            // The projection settings are the component's own rows, not a "Camera" fold inside the Camera component.
            entt::attribute{"flattable", true},
        })
        .data<&camera_component::set_render_include_mask, &camera_component::get_render_include_mask>("include_layers"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "include_layers"},
            entt::attribute{"pretty_name", "Include Layers"},
            entt::attribute{"tooltip", "Layers to include when rendering."},
        })
        .data<&camera_component::set_render_exclude_mask, &camera_component::get_render_exclude_mask>("exclude_layers"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "exclude_layers"},
            entt::attribute{"pretty_name", "Exclude Layers"},
            entt::attribute{"tooltip", "Layers to exclude when rendering."},
        })
        .data<nullptr, &camera_component::get_render_mask>("render_layers"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "render_layers"},
            entt::attribute{"pretty_name", "Render Layers"},
            entt::attribute{"tooltip", "Layers (Include - Exclude) used when rendering."},
        })
        .data<&camera_component::set_target, &camera_component::get_target>("target"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "target"},
            entt::attribute{"pretty_name", "Target"},
            entt::attribute{"tooltip",
                            "The Render Texture the camera renders into, at the texture's size. A material, a UI image or "
                            "a script then shows what it sees: a minimap, a monitor, a character in a menu. Empty, the "
                            "camera renders to the screen."},
        })
        .data<&camera_component::set_viewport_rect, &camera_component::get_viewport_rect>("viewport_rect"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "viewport_rect"},
            entt::attribute{"pretty_name", "Viewport Rect"},
            entt::attribute{"tooltip",
                            "The part of the screen the camera draws, in shares of the screen from its top left: "
                            "0, 0, 0.5, 1 is the left half, for split screen or a picture in picture. The camera sees "
                            "at the rect's size. A camera with a higher Order draws over it."},
            entt::attribute{"predicate", renders_to_screen},
        })
        .data<&camera_component::set_order, &camera_component::get_order>("order"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "order"},
            entt::attribute{"pretty_name", "Order"},
            entt::attribute{"tooltip",
                            "Cameras render from the lowest order. Cameras with a Target render before the screen's, "
                            "so the screen shows their images of this frame. On the screen a higher order draws over a "
                            "lower one. Equal orders keep the Hierarchy's order."},
        })
        .data<&camera_component::set_background, &camera_component::get_background>("background"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "background"},
            entt::attribute{"pretty_name", "Background"},
            entt::attribute{"tooltip",
                            "What the camera shows where nothing was drawn. Sky: the scene's sky. Color: the Background "
                            "Color, as light that the camera's exposure and tone mapping change as they change the "
                            "rest of the image. Transparent: nothing, so a UI image shows what lies behind the scene, "
                            "a camera drawn over another on the screen shows that camera around it, and a material "
                            "shows it where its graph blends by the texture's alpha. Glow, bloom, particles, "
                            "see-through surfaces and world-space UI over the empty background add their light to "
                            "what lies behind and do not cover it. The scene is lit by its sky either way."},
        })
        .data<&camera_component::set_background_color, &camera_component::get_background_color>("background_color"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "background_color"},
            entt::attribute{"pretty_name", "Background Color"},
            entt::attribute{"tooltip", "The color the camera shows where nothing was drawn."},
            entt::attribute{"predicate", shows_background_color},
        })
        .data<&camera_component::set_render_every, &camera_component::get_render_every>("render_every"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "render_every"},
            entt::attribute{"pretty_name", "Render Every"},
            entt::attribute{"tooltip",
                            "How many frames apart the camera renders into its Target: 1 every frame, 4 every fourth "
                            "frame for a quarter of the cost. 0 renders only when a script calls Render(), and once "
                            "when the texture is new. A camera that renders to the screen renders every frame."},
            entt::attribute{"min", 0},
            entt::attribute{"max", camera_component::MAX_RENDER_EVERY},
            entt::attribute{"predicate", has_target},
        })
        .data<&camera_component::set_limits_features, &camera_component::get_limits_features>("limits_features"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "limits_features"},
            entt::attribute{"pretty_name", "Limit Features"},
            entt::attribute{"tooltip",
                            "Lowers the features the camera may use below the project's, for this camera alone: a "
                            "minimap needs no global illumination or reflections. Its Allowed Features only turn off "
                            "and cap: what the project or the device does not allow stays off."},
        })
        .data<&camera_component::set_feature_limits, &camera_component::get_feature_limits>("feature_limits"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "feature_limits"},
            entt::attribute{"pretty_name", "Allowed Features"},
            entt::attribute{"tooltip", "The features the camera may use, within the project's and the device's."},
            entt::attribute{"predicate", limits_features},
        });
}

SERIALIZE_INLINE(viewport_rect)
{
    try_serialize(ar, ser20::make_nvp("x", obj.x));
    try_serialize(ar, ser20::make_nvp("y", obj.y));
    try_serialize(ar, ser20::make_nvp("width", obj.width));
    try_serialize(ar, ser20::make_nvp("height", obj.height));
}

// The camera saves its own settings in its node; the component saves the layers, which are its own.
SAVE(camera_component)
{
    try_save(ar, ser20::make_nvp("camera", obj.get_camera()));
    try_save(ar, ser20::make_nvp("include_layers", obj.get_render_include_mask()));
    try_save(ar, ser20::make_nvp("exclude_layers", obj.get_render_exclude_mask()));
    try_save(ar, ser20::make_nvp("target", obj.get_target()));
    try_save(ar, ser20::make_nvp("viewport_rect", obj.get_viewport_rect()));
    try_save(ar, ser20::make_nvp("order", obj.get_order()));
    try_save(ar, ser20::make_nvp("background", obj.get_background()));
    try_save(ar, ser20::make_nvp("background_color", obj.get_background_color()));
    try_save(ar, ser20::make_nvp("render_every", obj.get_render_every()));
    try_save(ar, ser20::make_nvp("limits_features", obj.get_limits_features()));
    try_save(ar, ser20::make_nvp("feature_limits", obj.get_feature_limits()));
}
SAVE_INSTANTIATE(camera_component, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(camera_component, ser20::oarchive_binary_t);

namespace
{
/// Loads one layer row of the camera: the mask a document holds as @p key is read over the component's own, as the
/// row @p name, and set when the document has it.
template<typename Archive>
void load_camera_layer_row(Archive& ar,
                           camera_component& obj,
                           const char* name,
                           const char* key,
                           layer_mask (camera_component::*get)() const,
                           void (camera_component::*set)(layer_mask))
{
    layer_mask mask = (obj.*get)();
    if(try_load_former(ar, name, ser20::make_nvp(key, mask)))
    {
        (obj.*set)(mask);
    }
}

/// Loads the layer rows, from the keys they had before and then from the ones they are saved under.
template<typename Archive>
void load_camera_layer_rows(Archive& ar, camera_component& obj)
{
    using component = camera_component;
    const auto get_include = &component::get_render_include_mask;
    const auto set_include = &component::set_render_include_mask;
    const auto get_exclude = &component::get_render_exclude_mask;
    const auto set_exclude = &component::set_render_exclude_mask;
    load_camera_layer_row(ar, obj, "include_layers", "render_include_layers", get_include, set_include);
    load_camera_layer_row(ar, obj, "exclude_layers", "render_exclude_layers", get_exclude, set_exclude);
    load_camera_layer_row(ar, obj, "include_layers", "include_layers", get_include, set_include);
    load_camera_layer_row(ar, obj, "exclude_layers", "exclude_layers", get_exclude, set_exclude);
}

/// Loads one row a camera saves beside its projection and layers: the value under @p key, set when the document has it.
template<typename Archive, typename Get, typename Set>
void load_camera_row(Archive& ar, camera_component& obj, const char* key, Get get, Set set)
{
    auto value = (obj.*get)();
    if(try_load(ar, ser20::make_nvp(key, value)))
    {
        (obj.*set)(value);
    }
}

/// Loads the rows a camera saves beside its projection and layers; a document without one keeps the component's.
template<typename Archive>
void load_camera_output_rows(Archive& ar, camera_component& obj)
{
    using component = camera_component;
    load_camera_row(ar, obj, "target", &component::get_target, &component::set_target);
    load_camera_row(ar, obj, "viewport_rect", &component::get_viewport_rect, &component::set_viewport_rect);
    load_camera_row(ar, obj, "order", &component::get_order, &component::set_order);
    load_camera_row(ar, obj, "background", &component::get_background, &component::set_background);
    load_camera_row(ar, obj, "background_color", &component::get_background_color, &component::set_background_color);
    load_camera_row(ar, obj, "render_every", &component::get_render_every, &component::set_render_every);
    load_camera_row(ar, obj, "limits_features", &component::get_limits_features, &component::set_limits_features);
    load_camera_row(ar, obj, "feature_limits", &component::get_feature_limits, &component::set_feature_limits);
}
} // namespace

LOAD(camera_component)
{
    try_load(ar, ser20::make_nvp("camera", obj.get_camera()));
    load_camera_layer_rows(ar, obj);
    load_camera_output_rows(ar, obj);
}
LOAD_INSTANTIATE(camera_component, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(camera_component, ser20::iarchive_binary_t);
} // namespace unravel
