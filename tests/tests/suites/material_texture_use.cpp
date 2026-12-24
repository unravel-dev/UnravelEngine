/*
 * Which textures a material graph shows as colors (find_material_graph_color_textures): what decides whether a texture
 * put into a material gets the sRGB color space.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "material texture use"
 *
 *   - the Standard graph's color maps: Color Map and Emissive Map in the metallic workflow, Color Map and Specular Map in
 *     the specular one, Color Map alone unlit; never the normal, roughness, metallic and occlusion maps;
 *   - a texture's RGB counts through a tint, a blend, reroutes, named reroutes and both sides of a switch; one channel, the
 *     alpha, a converted color, a cubemap and a scalar input do not;
 *   - a Texture Object counts when a sample that shows a color reads it.
 */

#include "../tests.h"

#include <engine/meta/rendering/material_graph.hpp>
#include <engine/rendering/material_graph/material_graph.h>
#include <engine/rendering/material_graph/material_graph_texture_use.h>
#include <engine/rendering/material_graph/standard_material.h>

#include <algorithm>
#include <string>
#include <vector>

using namespace unravel::test;

using namespace unravel;

namespace
{

/// The names of the textures @p graph shows as colors, in name order, with ", " between them.
auto list_color_textures(const material_graph& graph) -> std::string
{
    std::vector<std::string> names;
    for(const auto& id : find_material_graph_color_textures(graph))
    {
        const auto& node = graph.nodes[size_t(find_material_graph_node(graph, id))];
        const auto* name = find_material_graph_setting(node, "name");
        names.push_back(name != nullptr && !name->empty() ? *name : node.id);
    }
    std::sort(names.begin(), names.end());
    std::string list;
    for(const auto& name : names)
    {
        list += (list.empty() ? "" : ", ") + name;
    }
    return list;
}

/// A texture handle found by a key, as a graph file naming it gives it: the Standard graph links only maps it has.
auto make_map() -> asset_handle<gfx::texture>
{
    material_graph graph;
    load_from_string(R"({"material_graph": {"nodes": [{"id": "map", "type": "texture_sample",
                         "texture_key": "engine:/data/textures/default_color.dds"}]}})",
                     graph);
    require(!graph.nodes.empty(), "a graph with one texture node loads");
    return graph.nodes.front().texture;
}

/// A surface with every map of its workflow, roughness and metallic in maps of their own.
auto make_mapped_surface(standard_workflow workflow) -> standard_surface
{
    standard_surface surface;
    surface.workflow = workflow;
    surface.color_map = make_map();
    surface.normal_map = make_map();
    surface.roughness_map = make_map();
    surface.metallic_map = make_map();
    surface.emissive_map = make_map();
    surface.ao_map = make_map();
    if(workflow == standard_workflow::specular)
    {
        surface.specular_map = make_map();
    }
    return surface;
}

void test_standard_maps()
{
    check_eq(list_color_textures(make_standard_material_graph(make_mapped_surface(standard_workflow::metallic))),
             std::string("Color Map, Emissive Map"),
             "the metallic workflow's color maps");
    check_eq(list_color_textures(make_standard_material_graph(make_mapped_surface(standard_workflow::specular))),
             std::string("Color Map, Emissive Map, Specular Map"),
             "the specular workflow's color maps");
    auto unlit = make_mapped_surface(standard_workflow::metallic);
    unlit.unlit = true;
    const auto unlit_maps = list_color_textures(make_standard_material_graph(unlit));
    check(unlit_maps.find("Color Map") == 0 && unlit_maps.find("Normal") == std::string::npos,
          "an unlit surface shows its color map: " + unlit_maps);
}

/// Builds a graph node by node: a Surface Output, a texture sample "map", and what a case puts between them.
class graph_case
{
public:
    graph_case()
    {
        ensure_material_graph_output(graph_);
        add("map", "texture_sample");
    }

    auto add(const std::string& id, const std::string& type) -> graph_case&
    {
        auto& node = graph_.nodes.emplace_back();
        node.id = id;
        node.type = type;
        return *this;
    }

    auto link(const std::string& id, const std::string& pin, const std::string& source) -> graph_case&
    {
        get_or_add_material_graph_input(find(id), pin, {}).link = source;
        return *this;
    }

    auto set(const std::string& id, const std::string& setting, const std::string& value) -> graph_case&
    {
        set_material_graph_setting(find(id), setting, value);
        return *this;
    }

    /// Links @p source into input @p pin of the Surface Output, and lists the color textures.
    auto show(const std::string& pin, const std::string& source) -> std::string
    {
        const auto output = graph_.nodes[size_t(find_material_graph_output(graph_))].id;
        link(output, pin, source);
        return list_color_textures(graph_);
    }

private:
    auto find(const std::string& id) -> material_graph_node&
    {
        const int index = find_material_graph_node(graph_, id);
        require(index >= 0, "the case has a node " + id);
        return graph_.nodes[size_t(index)];
    }

    material_graph graph_;
};

void test_direct_links()
{
    check_eq(graph_case().show("base_color", "map.rgb"), std::string("map"), "RGB into Base Color is a color");
    check_eq(graph_case().show("base_color", "map"), std::string("map"), "the whole texel into Base Color is a color");
    check_eq(graph_case().show("emissive", "map.rgb"), std::string("map"), "RGB into Emissive is a color");
    check_eq(graph_case().show("base_color", "map.r"), std::string(), "one channel is a mask");
    check_eq(graph_case().show("base_color", "map.rgba.x"), std::string(), "one component of the texel is a mask");
    check_eq(graph_case().show("roughness", "map.r"), std::string(), "Roughness takes data");
    check_eq(graph_case().show("opacity", "map.a"), std::string(), "Opacity takes data");
    check_eq(graph_case().show("base_color", ""), std::string(), "a texture nothing reads is not shown");
}

void test_colors_passed_on()
{
    check_eq(graph_case().add("tint", "multiply").link("tint", "a", "map.rgb").show("base_color", "tint"),
             std::string("map"),
             "a tinted texture is a color");
    check_eq(graph_case().add("tint", "multiply").link("tint", "b", "map.r").show("base_color", "tint"),
             std::string(),
             "a mask multiplied over a color is data");
    check_eq(graph_case()
                 .add("moss", "texture_sample")
                 .add("mask", "texture_sample")
                 .add("blend", "lerp")
                 .link("blend", "a", "map.rgb")
                 .link("blend", "b", "moss.rgb")
                 .link("blend", "t", "mask.rgb")
                 .show("base_color", "blend"),
             std::string("map, moss"),
             "a blend shows both its colors, not what blends them");
    check_eq(graph_case().add("bend", "reroute").link("bend", "in", "map.rgb").show("base_color", "bend"),
             std::string("map"),
             "a reroute passes a color on");
    check_eq(graph_case()
                 .add("wall", "named_reroute_declaration")
                 .set("wall", "name", "Wall")
                 .link("wall", "in", "map.rgb")
                 .add("use", "named_reroute")
                 .set("use", "name", "Wall")
                 .show("base_color", "use"),
             std::string("map"),
             "a named reroute passes a color on");
    check_eq(graph_case()
                 .add("moss", "texture_sample")
                 .add("pick", "static_switch")
                 .link("pick", "true", "map.rgb")
                 .link("pick", "false", "moss.rgb")
                 .show("base_color", "pick"),
             std::string("map, moss"),
             "both sides of a switch are colors");
    check_eq(graph_case().add("linear", "color_space").link("linear", "in", "map.rgb").show("base_color", "linear"),
             std::string(),
             "a texture the graph converts itself keeps the color space it has");
}

void test_other_texture_nodes()
{
    check_eq(graph_case().add("sky", "sample_cubemap").show("emissive", "sky.rgb"), std::string(), "a cubemap is left out");
    check_eq(graph_case().add("rock", "triplanar_sample").show("base_color", "rock.rgb"),
             std::string("rock"),
             "a triplanar sample shows its texture");
    check_eq(graph_case().add("bark", "texture_object").link("map", "texture", "bark").show("base_color", "map.rgb"),
             std::string("bark"),
             "the Texture Object a sample reads holds the color, not the sample");
    check_eq(graph_case()
                 .add("bark", "texture_object")
                 .add("hop", "reroute")
                 .link("hop", "in", "bark")
                 .link("map", "texture", "hop")
                 .show("base_color", "map.rgb"),
             std::string("bark"),
             "a reroute passes a Texture Object on");

    material_graph loop;
    ensure_material_graph_output(loop);
    check(find_material_graph_color_textures(loop).empty(), "a graph without textures shows none");
}

void test_loops_end()
{
    check_eq(graph_case()
                 .add("one", "add")
                 .add("two", "add")
                 .link("one", "a", "two")
                 .link("two", "a", "one")
                 .link("two", "b", "map.rgb")
                 .show("base_color", "one"),
             std::string("map"),
             "a graph with a loop is walked once");
}

void run_material_texture_use(rtti::context& /*ctx*/)
{
    RUN_CASE(test_standard_maps());
    RUN_CASE(test_direct_links());
    RUN_CASE(test_colors_passed_on());
    RUN_CASE(test_other_texture_nodes());
    RUN_CASE(test_loops_end());
}

} // namespace

REGISTER_TEST_SUITE("material texture use", run_material_texture_use)
