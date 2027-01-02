/*
 * Validation suite for material graphs: the node graph a material is authored as, and the G-buffer fragment shader
 * the compiler generates from it.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "material graphs"
 *
 * What it pins:
 *   - links, ids and the editing helpers: renaming a node renames the links that name it, removing one clears them,
 *     the surface output is never removed;
 *   - copy and paste: pasted nodes get free ids and keep their links among themselves, a pasted surface output wires
 *     the graph's own;
 *   - the node library: unique types and shortcuts, every template names only pins and settings its node has;
 *   - the JSON format: a round trip keeps the graph, a hand-written graph loads with its fields in any order and the
 *     ones it leaves out at their defaults;
 *   - dynamic types resolve to the widest linked value; Append and Swizzle keep each input's own width;
 *   - conversions where a value is read: a float is broadcast, a wider vector truncated, a narrower one padded with a
 *     warning, and a vector never goes into a float - not linked directly, nor through a node it widens;
 *   - components: a link reads some components of an output ("color.rgba.rg"), a "pin.c" entry feeds one component
 *     of a vector input, which is then built from its components; split pins follow the component links;
 *   - textures: a node's texture is an asset handle, saved by uid and key, and found by its key alone;
 *   - what is reported, and where: unknown types, missing nodes and pins, loops, links into value-only inputs,
 *     clashing parameter names, bad masks and choices, a graph without output; check_material_graph_link refuses the
 *     links the editor must not make;
 *   - only what feeds the output is in the shader; each node's lines are where the result says;
 *   - parameters pack vectors first, then scalars four to a register;
 *   - every example the editor ships compiles without errors, and its shader - and one using every node type - compiles
 *     with shaderc on every renderer of this platform and the web's (WGSL, GLSL ES); the path tracer's path hit
 *     shader of every node and of the Standard graph compiles with no vertex shader on this platform's renderers;
 *   - the binding a renderer relies on: samplers named by index on stages clear of the skinning palette's, at most
 *     MATERIAL_GRAPH_MAX_TEXTURES of them and MATERIAL_GRAPH_MAX_PARAMETER_REGISTERS registers;
 *   - a graph material packs its parameters' defaults as the shader reads them, draws two-sided as its graph says,
 *     and round-trips through a .mat;
 *   - a graph whose Opacity Mask clips has the four shadow caster variants, and knows whether the mask reads the time
 *     or the view (its shadow then changes every frame);
 *   - a Static Switch puts only the input it picks in the code; a Named Reroute Usage reads its declaration (a missing
 *     or doubled name is an error, its hidden input takes no link); a Custom node becomes a function of its inputs
 *     returning its Output type, and reading the time from it makes a mask animated; a Triplanar Sample reads a texture
 *     of the material through mg_triplanar;
 *   - World Position Offset moves the vertices in a vertex shader of its own: only what the offset reads is in it,
 *     Custom functions included, the fragment shader gets the shadow casters, and nothing of the offset; the offset
 *     animates when it reads the time; a Normal Map cannot feed it (an error, and no offset), a Screen Position reads
 *     the middle of the view (a warning); Max Offset is what bounds grow by, never below zero; a graph material keeps
 *     it all, draws its own shadow, counts among the materials growing bounds while it lives, copies too; its vertex
 *     shader compiles with shaderc on every tested renderer, every G-buffer and velocity variant, into the same file
 *     beside the compiled material;
 *   - a Material Function node puts its function's nodes in its place: its pins feed the function's inputs (a value
 *     becomes the default), its outputs give the function's; parameters of one name are one value across calls; a
 *     missing or recursive function is an error on the call, as is a problem inside one, named; Named Reroutes stay
 *     each call's own; functions call functions; a function compiled alone shows its first output; a graph material
 *     keeps copies of its functions in the compiled material and compiles with them where the files are gone;
 *   - parameters and textures take values by name over the graph's, kept across a new graph; the first four registers
 *     are what an instanced draw reads per instance, through the instance_material variant;
 *   - copying a graph material's values copies its graph, values and shader too (a material instance's resolved copy
 *     follows its shared material), and a value the source no longer sets goes back to the graph's default;
 *   - a material instance overrides graph parameters and textures by name: refused for names the graph lacks, applied
 *     on the resolved material over the shared one, shared draws only for parameters in the first registers of a graph
 *     whose mask does not clip, and kept through a JSON and a binary round trip;
 *   - a graph material's source holds its graph alone; compiling it writes nothing beside it and gives the compiled
 *     material the hash of its generated code, which a value edit keeps and a code edit changes; its shader compiles
 *     for every renderer of this platform into the files beside the compiled material, which a value edit leaves
 *     current and a code edit does not;
 *   - a parameter's default and a texture node's texture are set by node, refused for other nodes, and change no code;
 *     a scalar parameter's Slider Min and Max give its editing range only while the maximum is the greater; a Normal
 *     Map reads its texture's channel layout from u_mg_normal_channels, declared only where a normal map is read;
 *   - a PBR material converts to a graph that draws as it does: its maps read at its tiling, roughness and metallic
 *     from one map's green and blue or each map's red, the normal map at its bumpiness, its values as parameters named
 *     and ranged as the PBR inspector shows them, in linear color, its alpha cutout as the clipped Opacity Mask, no
 *     culling as Two Sided; what a graph cannot draw (blending, front-face culling, the distance fade) is noted;
 *   - a surface's pixels read exactly the varyings the mesh, terrain and graph vertex shaders write, by name and type,
 *     the LOD dither with the share of the light a plant's base gets.
 */

#include "../tests.h"

#include <asset_compiler/asset_compiler.h>
#include <engine/assets/asset_manager.h>
#include <engine/defaults/engine_asset_keys.h>
#include <engine/meta/assets/asset_database.hpp>
#include <engine/meta/rendering/graph_material.hpp>
#include <engine/meta/rendering/material.hpp>
#include <engine/meta/rendering/material_instance.hpp>
#include <engine/meta/rendering/material_graph.hpp>
#include <engine/meta/rendering/shader_variants.hpp>
#include <engine/meta/rendering/standard_material.hpp>
#include <engine/rendering/material_graph/dynamic_geometry_material.h>
#include <engine/rendering/material_graph/graph_material.h>
#include <engine/rendering/material_graph/graph_material_programs.h>
#include <engine/rendering/material_graph/material_graph.h>
#include <engine/rendering/material_graph/material_graph_compiler.h>
#include <engine/rendering/material_graph/material_graph_library.h>
#include <engine/rendering/material_graph/particle_material.h>
#include <engine/rendering/material_graph/standard_material.h>
#include <engine/rendering/material_instance.h>
#include <engine/rendering/particles/ps/particle_gpu_schema.h>
#include <engine/rendering/skinning_palette_buffer.h>
#include <uuid/generate_uuid.h>
#include <filesystem/filesystem.h>
#include <graphics/graphics.h>
#include <serialization/associative_archive.h>
#include <serialization/binary_archive.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

using namespace unravel::test;

using namespace unravel;

namespace
{
namespace ac = unravel::asset_compiler;

/// The folder under the tests' app protocol the generated shaders are written to.
constexpr const char* SHADER_FOLDER = "data/material_graph_tests";
constexpr const char* EXAMPLES_FOLDER = "data/material_graphs/examples";
constexpr const char* GRAPH_EXTENSION = ".mgraph";

auto contains(const std::string& text, const std::string& part) -> bool
{
    return text.find(part) != std::string::npos;
}

auto add_node(material_graph& graph, const std::string& id, const std::string& type) -> material_graph_node&
{
    auto& node = graph.nodes.emplace_back();
    node.id = id;
    node.type = type;
    return node;
}

void link(material_graph& graph, const std::string& node_id, const std::string& pin, const std::string& link_text)
{
    auto& node = graph.nodes[size_t(find_material_graph_node(graph, node_id))];
    get_or_add_material_graph_input(node, pin, {}).link = link_text;
}

void set_value(material_graph& graph, const std::string& node_id, const std::string& pin, const math::vec4& value)
{
    auto& node = graph.nodes[size_t(find_material_graph_node(graph, node_id))];
    get_or_add_material_graph_input(node, pin, {}).value = value;
}

auto make_graph_with_output() -> material_graph
{
    material_graph graph;
    ensure_material_graph_output(graph);
    return graph;
}

auto get_info(const material_graph& graph, const material_graph_compile_result& result, const std::string& id)
    -> const material_graph_node_info&
{
    return result.nodes[size_t(find_material_graph_node(graph, id))];
}

auto has_diagnostic(const material_graph_compile_result& result,
                    material_graph_severity severity,
                    const std::string& node_id,
                    const std::string& pin = {}) -> bool
{
    return std::any_of(result.diagnostics.begin(),
                       result.diagnostics.end(),
                       [&](const material_graph_diagnostic& diagnostic)
                       {
                           return diagnostic.severity == severity && diagnostic.node_id == node_id &&
                                  (pin.empty() || diagnostic.pin == pin);
                       });
}

auto has_warning(const material_graph_compile_result& result) -> bool
{
    return std::any_of(result.diagnostics.begin(),
                       result.diagnostics.end(),
                       [](const material_graph_diagnostic& diagnostic)
                       {
                           return diagnostic.severity == material_graph_severity::warning;
                       });
}

auto describe(const material_graph_compile_result& result) -> std::string
{
    std::string text;
    for(const auto& diagnostic : result.diagnostics)
    {
        text += "\n    [" + diagnostic.node_id + "." + diagnostic.pin + "] " + diagnostic.message;
    }
    return text;
}

void test_links_and_ids()
{
    std::printf("test_links_and_ids\n");
    const auto end = parse_material_graph_link("albedo.rgb");
    check(end.node == "albedo" && end.pin == "rgb", "a link splits into node and pin");
    check(parse_material_graph_link("albedo").pin.empty(), "a link without a pin names the first output");
    check(make_material_graph_link("albedo", "rgb") == "albedo.rgb" && make_material_graph_link("uv", "") == "uv",
          "links are made back the same way");
    const auto picked = parse_material_graph_link("color.rgba.rg");
    check(picked.node == "color" && picked.pin == "rgba" && picked.components == "rg", "a link can pick components");
    check(make_material_graph_link("color", "rgba", "r") == "color.rgba.r", "and is made back with them");
    const auto component = parse_material_graph_pin("base_color.g");
    check(component.pin == "base_color" && component.component == 1, "an entry can name one component of a pin");
    check(parse_material_graph_pin("base_color").component == -1, "an entry without one names the whole pin");
    check(make_material_graph_component_pin("normal", 2, "xyzw") == "normal.z", "component entries are made back");
    check(sanitize_material_graph_identifier("Base Color!") == "base_color", "an id loses what a shader name cannot hold");
    check(sanitize_material_graph_identifier("2nd") == "n2nd", "an id never starts with a digit");
    check(sanitize_material_graph_identifier("a__b") == "a_b", "an id never holds two underscores in a row (GLSL reserves them)");
    check(sanitize_material_graph_identifier("") == "node", "an empty id becomes a name");
    auto graph = make_graph_with_output();
    add_node(graph, "tint", "multiply");
    check(make_unique_material_graph_node_id(graph, "tint") == "tint_1", "a taken id is numbered");
    check(make_unique_material_graph_node_id(graph, "Glow") == "glow", "a free id is kept, made safe");
    link(graph, "output", "base_color", "tint.out");
    check(rename_material_graph_node(graph, "tint", "Tinted Albedo") == "tinted_albedo", "a rename returns the safe id");
    const auto* input = find_material_graph_input(graph.nodes[0], "base_color");
    check(input && input->link == "tinted_albedo.out", "a rename renames the links that name the node");
    check(remove_material_graph_node(graph, "tinted_albedo"), "a node is removed");
    check(input->link.empty(), "removing a node clears the links into it");
    check(!remove_material_graph_node(graph, "output"), "the surface output is never removed");
    check(!ensure_material_graph_output(graph), "a graph keeps its one output");
}

void test_copy_and_paste()
{
    std::printf("test_copy_and_paste\n");
    auto graph = make_graph_with_output();
    add_node(graph, "uv", "texcoord");
    add_node(graph, "scaled", "multiply");
    link(graph, "scaled", "a", "uv");
    add_node(graph, "wave", "sine");
    link(graph, "wave", "in", "scaled.out");
    const auto fragment = copy_material_graph_nodes(graph, {"scaled", "wave", "output"});
    check(fragment.nodes.size() == 2, "a copy holds the picked nodes, never the output");
    const auto added = paste_material_graph_nodes(graph, fragment, {10.0f, 20.0f});
    check(added.size() == 2 && added[0] == "scaled_1" && added[1] == "wave_1", "pasted nodes get free ids");
    const auto& wave = graph.nodes[size_t(find_material_graph_node(graph, "wave_1"))];
    check(wave.inputs[0].link == "scaled_1.out", "a link between pasted nodes follows their new ids");
    const auto& scaled = graph.nodes[size_t(find_material_graph_node(graph, "scaled_1"))];
    check(scaled.inputs[0].link == "uv", "a link to a node the graph has stays");
    check(scaled.position == math::vec2(10.0f, 20.0f), "pasted nodes move by the offset");
    material_graph whole;
    ensure_material_graph_output(whole);
    add_node(whole, "glow", "constant");
    link(whole, "output", "emissive", "glow");
    link(whole, "glow", "value", "missing");
    material_graph target = make_graph_with_output();
    add_node(target, "glow", "time");
    paste_material_graph_nodes(target, whole, {});
    const auto* emissive = find_material_graph_input(target.nodes[0], "emissive");
    check(target.nodes.size() == 3 && emissive && emissive->link == "glow_1", "a pasted graph wires the output it brings into the graph's own");
    check(target.nodes[2].inputs[0].link.empty(), "a link to a node neither has is cleared");
    material_graph function;
    add_node(function, "value", "function_input");
    add_node(function, "result", "function_output");
    paste_material_graph_nodes(function, whole, {});
    check(function.nodes.size() == 3 && find_material_graph_output(function) < 0,
          "a whole graph pasted into a material function brings its nodes and no Surface Output");
}

/// A reroute of either kind: its value is its input's.
auto is_pass_through(const material_node_def& def) -> bool
{
    return def.code == material_node_code::reroute || def.code == material_node_code::named_reroute_declaration ||
           def.code == material_node_code::named_reroute || def.code == material_node_code::function_output;
}

void test_library()
{
    std::printf("test_library\n");
    const auto& library = get_material_node_library();
    std::set<std::string> types;
    std::set<char> shortcuts;
    for(const auto& def : library)
    {
        check(types.insert(def.type).second, "the node type " + def.type + " is unique");
        check(def.shortcut == 0 || shortcuts.insert(def.shortcut).second, def.type + " has a shortcut of its own");
        const bool is_root = def.code == material_node_code::surface_output || def.code == material_node_code::discard;
        check(!def.outputs.empty() || is_root, def.type + " has an output");
        check(!def.description.empty(), def.type + " says what it does");
        const bool has_value = !is_root && !is_pass_through(def);
        check(has_material_node_preview(def) == has_value, def.type + (has_value ? " has a preview swatch" : " has no preview swatch"));
        for(const auto& setting : def.settings)
        {
            check(setting.choice_labels.empty() || setting.choice_labels.size() == setting.choices.size(),
                  def.type + "'s " + setting.name + " names every choice it labels");
        }
        for(const auto* expression : {&def.expression, &def.scalar_expression})
        {
            size_t position = 0;
            while((position = expression->find('{', position)) != std::string::npos)
            {
                const size_t close = expression->find('}', position);
                const std::string name = expression->substr(position + 1, close - position - 1);
                check(find_material_pin_def(def.inputs, name) || find_material_setting_def(def, name),
                      def.type + "'s code names " + name + ", a pin or setting it has");
                position = close;
            }
        }
    }
    check(find_material_node_def(MATERIAL_GRAPH_OUTPUT_TYPE) != nullptr, "the library has the surface output");
}

void test_round_trip()
{
    std::printf("test_round_trip\n");
    auto graph = make_graph_with_output();
    auto& constant = add_node(graph, "rough", "constant");
    constant.position = {-200.0f, 40.0f};
    set_value(graph, "rough", "value", {0.25f, 0.0f, 0.0f, 0.0f});
    link(graph, "output", "roughness", "rough");
    set_material_graph_setting(graph.nodes[0], "two_sided", "on");
    graph.comments.push_back({"Note", {1.0f, 2.0f}, {300.0f, 100.0f}});
    check(!contains(save_to_string(graph), "preview_hidden"), "a node showing its preview writes nothing for it");
    constant.is_preview_hidden = true;
    const std::string text = save_to_string(graph);
    check(contains(text, "\"preview_hidden\": true"), "a node with its preview hidden says so");
    material_graph loaded;
    check(load_from_string(text, loaded), "a saved graph loads");
    const int rough = find_material_graph_node(loaded, "rough");
    check(loaded == graph && rough >= 0 && loaded.nodes[size_t(rough)].is_preview_hidden, "a round trip keeps the graph, hidden previews too");
    check(contains(text, "\"value\": [\n") || contains(text, "\"value\": ["), "values save as lists of numbers");
    // Hand-written: fields in another order, positions and values left out.
    const std::string hand_written = R"({"material_graph": {"nodes": [
        {"type": "surface_output", "id": "output", "inputs": [{"link": "c", "pin": "base_color"}]},
        {"inputs": [{"value": [1.0, 0.5], "pin": "value"}], "type": "vector2", "id": "c"}
    ]}})";
    material_graph written;
    check(load_from_string(hand_written, written), "a hand-written graph loads");
    check(written.nodes.size() == 2 && written.nodes[1].inputs.size() == 1 && written.nodes[1].inputs[0].value == math::vec4(1.0f, 0.5f, 0.0f, 0.0f),
          "fields load in any order, and the missing ones keep their defaults");
    check(is_material_graph_never_laid_out(written), "a graph without positions is laid out by the editor");
    material_graph broken;
    check(!load_from_string("{ not json", broken), "text that does not parse fails the load");
}

void test_types()
{
    std::printf("test_types\n");
    auto graph = make_graph_with_output();
    add_node(graph, "uv", "texcoord");
    add_node(graph, "scaled", "multiply");
    link(graph, "scaled", "a", "uv");
    set_value(graph, "scaled", "b", math::vec4(4.0f));
    add_node(graph, "facing", "dot");
    link(graph, "facing", "a", "normal_in");
    add_node(graph, "normal_in", "vertex_normal");
    add_node(graph, "joined", "append");
    link(graph, "joined", "a", "scaled");
    add_node(graph, "position", "world_position");
    add_node(graph, "ground", "swizzle");
    link(graph, "ground", "in", "position");
    set_material_graph_setting(graph.nodes.back(), "mask", "xz");
    add_node(graph, "parts", "split");
    link(graph, "parts", "in", "ground");
    link(graph, "output", "base_color", "joined");
    link(graph, "output", "roughness", "facing");
    link(graph, "output", "metallic", "parts.z");
    link(graph, "output", "ambient_occlusion", "parts.y");
    const auto result = compile_material_graph(graph);
    check(!result.has_errors(), "the graph compiles" + describe(result));
    check(get_info(graph, result, "scaled").type == material_value_type::float2, "Multiply takes the widest linked value");
    const auto& facing = get_info(graph, result, "facing");
    check(facing.type == material_value_type::float1 && facing.input_types[1] == material_value_type::float3,
          "Dot gives a float, and its unlinked input reads as wide as its linked one");
    check(get_info(graph, result, "joined").type == material_value_type::float3, "Append adds the widths up (2 + 1)");
    check(get_info(graph, result, "ground").type == material_value_type::float2, "Swizzle is as wide as its mask");
    check(contains(result.shader, "s.metallic = 0.0;"), "a component a vector does not have reads 0");
    check(contains(result.shader, "n_scaled = (i.uv0 * vec2_splat(4.0))"), "an unlinked dynamic input broadcasts its value");
    check(contains(result.shader, "vec3 n_joined = vec3(n_scaled, 0.0)"), "Append joins its inputs at their own widths");
}

void test_components()
{
    std::printf("test_components\n");
    auto graph = make_graph_with_output();
    add_node(graph, "paint", "color");
    set_value(graph, "paint", "value", {0.2f, 0.4f, 0.6f, 1.0f});
    add_node(graph, "noise", "noise");
    add_node(graph, "panned", "panner");
    link(graph, "panned", "speed", "paint.rgba.rg");
    link(graph, "noise", "uv", "panned");
    link(graph, "output", "roughness", "paint.rgba.g");
    link(graph, "output", "base_color.g", "noise");
    set_value(graph, "output", "base_color", {0.1f, 0.0f, 0.3f, 0.0f});
    const auto result = compile_material_graph(graph);
    check(!result.has_errors(), "component links compile" + describe(result));
    check(contains(result.shader, "s.roughness = vec4(0.2, 0.4, 0.6, 1.0).y;"), "a link reads one component of an output");
    check(contains(result.shader, "vec4(0.2, 0.4, 0.6, 1.0).xy * i.time"), "or several, in order");
    check(contains(result.shader, "s.base_color = vec3(0.1, n_noise, 0.3);"),
          "a vector input with a linked component is built from its components, the others from its value");
    check(split_material_graph_component_pins(graph), "component links mark their pins split");
    check(is_material_graph_output_split(graph.nodes[size_t(find_material_graph_node(graph, "paint"))], "rgba") &&
              is_material_graph_input_split(graph.nodes[0], "base_color"),
          "the output a single component is read from, and the input a component feeds");
    link(graph, "output", "emissive", "paint.rgba.q");
    link(graph, "output", "metallic", "panned.uv.z");
    const auto bad = compile_material_graph(graph);
    check(has_diagnostic(bad, material_graph_severity::error, "output", "emissive"), "a component that is no letter is an error");
    check(has_diagnostic(bad, material_graph_severity::error, "output", "metallic"), "so is one the output does not have");
}

void test_vector_into_float()
{
    std::printf("test_vector_into_float\n");
    auto graph = make_graph_with_output();
    add_node(graph, "paint", "color");
    add_node(graph, "wide", "multiply");
    link(graph, "output", "roughness", "wide");
    add_node(graph, "position", "world_position");
    check(!check_material_graph_link(graph, "paint", "rgba", "output", "metallic").empty(), "a vector is not linked into a float");
    check(check_material_graph_link(graph, "paint", "rgba.r", "output", "metallic").empty(), "one of its components is");
    check(check_material_graph_link(graph, "paint", "a", "output", "metallic").empty(), "and so is a float output");
    check(!check_material_graph_link(graph, "position", "xyz", "wide", "a").empty(),
          "a vector is not linked into a node it would widen while that node feeds a float");
    check(check_material_graph_link(graph, "paint", "rgba", "output", "base_color").empty(), "a wider vector still goes into a vector");
    check(check_material_graph_link(graph, "paint", "rgba.b", "output", "base_color.r").empty(), "a float goes into a component");
    check(!check_material_graph_link(graph, "paint", "rgba", "output", "base_color.r").empty(), "a vector does not");
    check(!check_material_graph_link(graph, "paint", "rgba", "output", "roughness.r").empty(), "a float input has no components");
    link(graph, "wide", "a", "position");
    const auto result = compile_material_graph(graph);
    check(has_diagnostic(result, material_graph_severity::error, "output", "roughness"), "a vector reaching a float is an error in a file too");
}

void test_terrain_layers()
{
    std::printf("test_terrain_layers\n");
    auto graph = make_graph_with_output();
    add_node(graph, "ground", "terrain_layers");
    link(graph, "output", MATERIAL_ATTRIBUTES_PIN, "ground");
    const auto result = compile_material_graph(graph);
    check(!result.has_errors(), "a surface of a terrain's layers compiles" + describe(result));
    check(result.uses_terrain_layers && make_material_graph_binding(result).uses_terrain_layers,
          "it reads the terrain's layers, and its binding says so");
    check(contains(result.shader, "#define MATERIAL_TERRAIN_LAYERS 1"), "its shader declares the terrain's textures");
    check(contains(result.shader, "mg_terrain_layers(i, 0.2, 1.0)"), "steep slopes take the textures from the side at High");
    material_graph_compile_options low;
    low.quality = material_graph_quality::low;
    check(contains(compile_material_graph(graph, low).shader, "mg_terrain_layers(i, 0.2, 0.0)"),
          "a Low build leaves the side projection off when the graph leaves it at its default");
    set_value(graph, "ground", "side_projection", math::vec4(0.25f));
    check(contains(compile_material_graph(graph, low).shader, "mg_terrain_layers(i, 0.2, 0.25)"),
          "a value of the graph's own is kept at Low");
    set_material_graph_setting(graph.nodes[0], MATERIAL_BLEND_MODE_SETTING, "translucent");
    const auto translucent = compile_material_graph(graph);
    check(!translucent.uses_terrain_layers && !contains(translucent.shader, "#define MATERIAL_TERRAIN_LAYERS 1"),
          "a surface of the translucency pass reads the default surface: its main takes the stages the layers would");
    auto plain = make_graph_with_output();
    check(!compile_material_graph(plain).uses_terrain_layers, "a graph without the node reads no layers");
}

auto make_summed_graph(const std::string& type, const std::string& output, uint32_t count, const std::string& prefix) -> material_graph;
auto make_wave_offset_graph() -> material_graph;

void test_terrain_layer_nodes()
{
    std::printf("test_terrain_layer_nodes\n");
    auto weight = make_graph_with_output();
    add_node(weight, "shore", "terrain_layer_weight");
    set_value(weight, "shore", "layer", math::vec4(3.0f));
    link(weight, "output", "roughness", "shore");
    const auto weighted = compile_material_graph(weight);
    check(!weighted.has_errors(), "a layer's weight compiles" + describe(weighted));
    check(weighted.uses_terrain_layers && contains(weighted.shader, "#define MATERIAL_TERRAIN_LAYERS 1"),
          "a graph reading a layer's weight is a terrain material: the control map is bound for it");
    check(contains(weighted.shader, "mg_terrain_layer_weight(i, 3.0)"), "it reads the layer it names");
    auto place = make_graph_with_output();
    add_node(place, "coords", "terrain_coordinates");
    add_node(place, "map", "texture_sample");
    link(place, "map", "uv", "coords");
    link(place, "output", "base_color", make_material_graph_link("map", "rgb"));
    const auto placed = compile_material_graph(place);
    check(!placed.has_errors(), "a texture read by the place on the terrain compiles" + describe(placed));
    check(placed.uses_terrain_layers && contains(placed.shader, "mg_terrain_coordinates(i)"),
          "a graph reading the place on the terrain is a terrain material too");
    auto limited = make_summed_graph("texture_sample", "rgb", MATERIAL_GRAPH_MAX_TERRAIN_TEXTURES + 1, "tex_");
    add_node(limited, "shore", "terrain_layer_weight");
    link(limited, "output", "roughness", "shore");
    const auto textures = compile_material_graph(limited);
    check(textures.textures.size() == MATERIAL_GRAPH_MAX_TERRAIN_TEXTURES &&
              has_diagnostic(textures, material_graph_severity::error, "tex_" + std::to_string(MATERIAL_GRAPH_MAX_TERRAIN_TEXTURES)),
          "a graph reading a layer's weight keeps to the textures a terrain material leaves");
    set_material_graph_setting(weight.nodes[0], MATERIAL_BLEND_MODE_SETTING, "translucent");
    check(!compile_material_graph(weight).uses_terrain_layers, "a translucent surface reads no layer weight");
}

void test_terrain_blend()
{
    std::printf("test_terrain_blend\n");
    auto graph = make_graph_with_output();
    add_node(graph, "ground", "terrain_surface");
    add_node(graph, "height", "height_above_terrain");
    link(graph, "output", MATERIAL_ATTRIBUTES_PIN, "ground");
    const auto result = compile_material_graph(graph);
    check(!result.has_errors(), "a mesh surface of the terrain under it compiles" + describe(result));
    check(result.uses_terrain_blend && make_material_graph_binding(result).uses_terrain_blend && !result.uses_terrain_layers,
          "it reads the terrain under the mesh, and its binding says so");
    check(contains(result.shader, "#define MATERIAL_TERRAIN_BLEND 1"), "its shader declares the terrain's heights and layers");
    auto height = make_graph_with_output();
    add_node(height, "height", "height_above_terrain");
    link(height, "output", "roughness", "height");
    check(compile_material_graph(height).uses_terrain_blend, "the height over the ground alone reads the terrain too");
    set_material_graph_setting(graph.nodes[0], MATERIAL_BLEND_MODE_SETTING, "translucent");
    const auto translucent = compile_material_graph(graph);
    check(!translucent.uses_terrain_blend && !contains(translucent.shader, "#define MATERIAL_TERRAIN_BLEND 1"),
          "a surface of the translucency pass reads no terrain");
    auto own = make_graph_with_output();
    add_node(own, "layers", "terrain_layers");
    add_node(own, "height", "height_above_terrain");
    link(own, "output", MATERIAL_ATTRIBUTES_PIN, "layers");
    link(own, "output", "roughness", "height");
    const auto terrain = compile_material_graph(own);
    check(terrain.uses_terrain_layers && !terrain.uses_terrain_blend && !contains(terrain.shader, "#define MATERIAL_TERRAIN_BLEND 1"),
          "on a terrain's own material the nodes read no ground: it draws its own layers");
    auto limited = make_summed_graph("texture_sample", "rgb", MATERIAL_GRAPH_MAX_TERRAIN_BLEND_TEXTURES + 1, "tex_");
    add_node(limited, "height", "height_above_terrain");
    link(limited, "output", "roughness", "height");
    const auto textures = compile_material_graph(limited);
    check(textures.textures.size() == MATERIAL_GRAPH_MAX_TERRAIN_BLEND_TEXTURES &&
              has_diagnostic(textures, material_graph_severity::error, "tex_" + std::to_string(MATERIAL_GRAPH_MAX_TERRAIN_BLEND_TEXTURES)),
          "a mesh reading the terrain binds one texture less: the heights take its stage");
}

void test_foliage_ground_variant()
{
    std::printf("test_foliage_ground_variant\n");
    const std::string variant = "foliage             FOLIAGE_GROUND";
    const auto stage_define = [](uint32_t textures)
    {
        return "#define FOLIAGE_GROUND_STAGE " + std::to_string(uint32_t(get_material_graph_texture_stage(textures)));
    };
    // A surface reads the ground map at the stage after its own textures.
    const auto two = compile_material_graph(make_summed_graph("texture_sample", "rgb", 2, "tex_"));
    check(!two.has_errors(), "a surface of two textures compiles" + describe(two));
    check(two.foliage_ground_stage == get_material_graph_texture_stage(2) && make_material_graph_binding(two).foliage_ground_stage == two.foliage_ground_stage,
          "a surface reads the ground at the stage after its textures, and its binding says so");
    check(contains(two.shader, variant) && contains(two.shader, stage_define(2)), "its shader has the foliage variant and names the stage");
    const auto seven = compile_material_graph(make_summed_graph("texture_sample", "rgb", 7, "tex_"));
    check(seven.foliage_ground_stage == 8, "after seven textures the ground skips the skinning palette's stage");
    // A surface whose textures take every stage has no such variant: plants draw it with the default one.
    const auto full = compile_material_graph(make_summed_graph("texture_sample", "rgb", MATERIAL_GRAPH_MAX_TEXTURES, "tex_"));
    check(full.foliage_ground_stage == MATERIAL_NO_FOLIAGE_GROUND_STAGE && !contains(full.shader, variant),
          "a surface whose textures take every stage has no foliage variant");
    // A mesh reading the terrain leaves the terrain's stages alone.
    auto blend = make_summed_graph("texture_sample", "rgb", MATERIAL_GRAPH_MAX_TERRAIN_BLEND_TEXTURES - 1, "tex_");
    add_node(blend, "height", "height_above_terrain");
    link(blend, "output", "roughness", "height");
    const auto blending = compile_material_graph(blend);
    check(blending.uses_terrain_blend && blending.foliage_ground_stage == get_material_graph_texture_stage(MATERIAL_GRAPH_MAX_TERRAIN_BLEND_TEXTURES - 1) &&
              blending.foliage_ground_stage < 12,
          "a mesh reading the terrain reads the ground below the terrain's stages");
    auto crowded = make_summed_graph("texture_sample", "rgb", MATERIAL_GRAPH_MAX_TERRAIN_BLEND_TEXTURES, "tex_");
    add_node(crowded, "height", "height_above_terrain");
    link(crowded, "output", "roughness", "height");
    check(compile_material_graph(crowded).foliage_ground_stage == MATERIAL_NO_FOLIAGE_GROUND_STAGE,
          "a mesh reading the terrain with every texture it may have reads no ground");
    // Neither a surface of the translucency pass nor a terrain's own has it.
    auto translucent = make_summed_graph("texture_sample", "rgb", 2, "tex_");
    set_material_graph_setting(translucent.nodes[0], MATERIAL_BLEND_MODE_SETTING, "translucent");
    check(compile_material_graph(translucent).foliage_ground_stage == MATERIAL_NO_FOLIAGE_GROUND_STAGE, "a translucent surface has no foliage variant");
    auto own = make_graph_with_output();
    add_node(own, "layers", "terrain_layers");
    link(own, "output", MATERIAL_ATTRIBUTES_PIN, "layers");
    check(compile_material_graph(own).foliage_ground_stage == MATERIAL_NO_FOLIAGE_GROUND_STAGE, "a terrain's own material has no foliage variant");
}

void test_cluster_surface_variant()
{
    std::printf("test_cluster_surface_variant\n");
    const auto has_variant = [](const material_graph& graph)
    {
        const auto result = compile_material_graph(graph);
        check(result.has_cluster_surface == contains(result.shader, "cluster_surface     CLUSTER_SURFACE"),
              "the result says whether the shader has the cluster surface variant");
        check(make_material_graph_binding(result).has_cluster_surface == result.has_cluster_surface, "the binding keeps it");
        return result.has_cluster_surface;
    };
    const auto set_blend_mode = [](material_graph graph, const char* mode)
    {
        set_material_graph_setting(graph.nodes[0], MATERIAL_BLEND_MODE_SETTING, mode);
        return graph;
    };
    const auto plain = make_summed_graph("texture_sample", "rgb", 2, "tex_");
    check(has_variant(plain), "an opaque surface draws the pixels of clusters that compute shaders drew");
    check(!has_variant(set_blend_mode(plain, "translucent")), "a translucent one does not");
    check(!has_variant(make_summed_graph("texture_sample", "rgb", MATERIAL_GRAPH_MAX_TEXTURES, "tex_")),
          "nor one whose textures take the stages of the clusters");
    check(!has_variant(make_wave_offset_graph()), "nor one that moves its vertices");

    // A surface that fades near the camera leaves out pixels: only its distance at 0 draws whole.
    auto fading = plain;
    set_value(fading, "output", "camera_fade_distance", math::vec4(2.0f));
    check(!has_variant(fading), "nor one that always fades near the camera");
    const auto standard = make_standard_material_graph(standard_surface{});
    const auto compiled = compile_material_graph(standard);
    check(has_variant(standard), "the Standard graph has it");
    const auto sits_at = [&](const material_graph_scalar_source& source, const std::string& name, uint32_t component)
    {
        const auto parameter = std::find_if(compiled.parameters.begin(),
                                            compiled.parameters.end(),
                                            [&](const material_graph_parameter& candidate)
                                            {
                                                return candidate.name == name;
                                            });
        return parameter != compiled.parameters.end() && source.register_index == parameter->register_index &&
               source.component == parameter->component + component;
    };
    check(sits_at(compiled.camera_fade, "Dither Threshold", 0) && sits_at(compiled.fade, "Base Color", 3),
          "and says where the parameters that fade it are");
    graph_material mat;
    mat.set_graph(standard);
    check(mat.draws_cluster_surface(), "a Standard material that does not fade draws with it");
    mat.set_parameter("Dither Threshold", math::vec4(1.0f));
    check(!mat.draws_cluster_surface(), "one that fades near the camera does not");
    mat.set_parameter("Dither Threshold", math::vec4(0.0f));
    mat.set_parameter("Base Color", math::vec4(1.0f, 1.0f, 1.0f, 0.5f));
    check(!mat.draws_cluster_surface(), "nor one that fades everywhere");

    // The branch that a Static Switch leaves out fades nothing.
    auto switched = plain;
    add_node(switched, "whole", "scalar_parameter");
    add_node(switched, "pick", "static_switch");
    link(switched, "pick", "true", "whole");
    link(switched, "output", "fade", "pick");
    check(has_variant(switched) && compile_material_graph(switched).fade.register_index != material_graph_scalar_source::FIXED,
          "a Fade is followed through a Static Switch");

    // Code written by hand takes the pixels beside one for the same surface.
    const auto set_code = [&](const char* text)
    {
        auto written = plain;
        set_material_graph_setting(add_node(written, "code", "custom"), "code", text);
        link(written, "output", "emissive", "code");
        return written;
    };
    check(has_variant(set_code("return vec3_splat(mg_fwidth(i.uv0.x));")), "a Custom node may take the derivatives of the engine's shader code");
    check(!has_variant(set_code("return vec3_splat(mg_dFdx(i.uv0.x) + dFdy(i.uv0.x));")), "one that takes its own leaves the surface without the variant");
    check(!has_variant(set_code("if(i.uv0.x < 0.5) { discard; } return vec3_splat(0.0);")), "as one that leaves out pixels does");
}

void test_textures()
{
    std::printf("test_textures\n");
    const std::string key = "engine:/data/textures/default_color.dds";
    const std::string text = R"({"material_graph": {"nodes": [
        {"id": "output", "type": "surface_output", "inputs": [{"pin": "base_color", "link": "albedo.rgb"}]},
        {"id": "albedo", "type": "texture_sample", "texture_key": ")" + key + R"("}
    ]}})";
    material_graph graph;
    check(load_from_string(text, graph), "a graph naming a texture by key loads");
    const auto& albedo = graph.nodes[1];
    check(albedo.texture && albedo.texture.id() == key, "the key finds the texture");
    const auto result = compile_material_graph(graph);
    check(result.textures.size() == 1 && result.textures[0].texture == albedo.texture, "the compile binds the node's texture");
    check(!has_diagnostic(result, material_graph_severity::warning, "albedo"), "a node with a texture warns of nothing");
    check(contains(result.shader, "SAMPLER2D(s_mg_texture0, 0); // albedo"), "the shader names the texture's node");
    check(!contains(result.shader, MATERIAL_GRAPH_NORMAL_CHANNELS_UNIFORM), "a graph reading no normal map declares no layouts");
    material_graph other_texture = graph;
    other_texture.nodes[1].texture = {};
    check(compile_material_graph(other_texture).shader == result.shader,
          "another texture leaves the code as it is: it is bound at draw time");
    const std::string saved = save_to_string(graph);
    check(contains(saved, "\"texture_key\": \"" + key + "\"") && contains(saved, "\"uid\""), "it saves by uid and key");
    material_graph reloaded;
    check(load_from_string(saved, reloaded) && reloaded.nodes[1].texture == albedo.texture, "and reads back the same texture");
    check(!contains(save_to_string(make_graph_with_output()), "texture"), "a node without a texture saves none");
}

void test_conversions()
{
    std::printf("test_conversions\n");
    auto graph = make_graph_with_output();
    add_node(graph, "grey", "constant");
    set_value(graph, "grey", "value", math::vec4(0.5f));
    add_node(graph, "paint", "color");
    add_node(graph, "uv", "texcoord");
    link(graph, "output", "base_color", "grey");
    link(graph, "output", "emissive", "paint");
    link(graph, "output", "subsurface_color", "uv");
    const auto result = compile_material_graph(graph);
    check(contains(result.shader, "s.base_color = vec3_splat(0.5);"), "a float is broadcast to a vector");
    check(contains(result.shader, "s.emissive = vec4_splat(1.0).xyz;"), "a wider vector loses its last components");
    check(contains(result.shader, "s.subsurface_color = vec3(i.uv0, 0.0);"), "a narrower vector is padded with zeros");
    check(has_diagnostic(result, material_graph_severity::warning, "output", "subsurface_color"), "padding a vector is a warning");
    check(!result.has_errors(), "conversions are not errors");
}

void test_errors()
{
    std::printf("test_errors\n");
    auto graph = make_graph_with_output();
    add_node(graph, "mystery", "no_such_node");
    add_node(graph, "lost", "add");
    link(graph, "lost", "a", "nowhere");
    link(graph, "lost", "b", "uv.nothing");
    add_node(graph, "uv", "texcoord");
    add_node(graph, "loop_a", "add");
    add_node(graph, "loop_b", "add");
    link(graph, "loop_a", "a", "loop_b");
    link(graph, "loop_b", "a", "loop_a");
    add_node(graph, "fixed", "constant");
    link(graph, "fixed", "value", "uv");
    add_node(graph, "first", "scalar_parameter");
    set_material_graph_setting(graph.nodes.back(), "name", "Strength");
    add_node(graph, "second", "vector_parameter");
    set_material_graph_setting(graph.nodes.back(), "name", "Strength");
    add_node(graph, "picker", "swizzle");
    set_material_graph_setting(graph.nodes.back(), "mask", "xq");
    add_node(graph, "sum", "add");
    link(graph, "sum", "a", "first");
    link(graph, "sum", "b", "second.x");
    add_node(graph, "picked", "add");
    link(graph, "picked", "a", "picker");
    link(graph, "picked", "b", "loop_a");
    add_node(graph, "both", "add");
    link(graph, "both", "a", "sum");
    link(graph, "both", "b", "picked");
    link(graph, "output", "roughness", "both");
    link(graph, "output", "metallic", "fixed");
    link(graph, "output", "ambient_occlusion", "lost");
    set_material_graph_setting(graph.nodes[0], "two_sided", "sometimes");
    const auto result = compile_material_graph(graph);
    check(has_diagnostic(result, material_graph_severity::error, "mystery"), "an unknown node type is an error");
    check(has_diagnostic(result, material_graph_severity::error, "lost", "a"), "a link to a missing node is an error");
    check(has_diagnostic(result, material_graph_severity::error, "lost", "b"), "a link to a missing output is an error");
    check(has_diagnostic(result, material_graph_severity::error, "loop_a") || has_diagnostic(result, material_graph_severity::error, "loop_b"),
          "a loop is an error");
    check(has_diagnostic(result, material_graph_severity::error, "fixed", "value"), "a link into a value-only input is an error");
    check(has_diagnostic(result, material_graph_severity::error, "second", "name"), "two parameters of one name and two types are an error");
    check(contains(result.shader, "vec4 n_second = vec4") && !contains(result.shader, "n_second = MG_PARAM"),
          "and the second reads its default, not the first one's register");
    check(has_diagnostic(result, material_graph_severity::error, "picker", "mask"), "a bad mask is an error");
    check(has_diagnostic(result, material_graph_severity::error, "output", "two_sided"), "a choice that is not one is an error");
    check(contains(result.shader, "void evaluate_material"), "a graph with errors still gives a shader");
    material_graph empty;
    check(compile_material_graph(empty).has_errors(), "a graph without output is an error");
    check(!check_material_graph_link(graph, "loop_a", "", "loop_a", "b").empty(), "a node never links into itself");
    check(!check_material_graph_link(graph, "both", "", "sum", "a").empty(), "a link that closes a loop is refused");
    check(!check_material_graph_link(graph, "uv", "", "fixed", "value").empty(), "a value-only input takes no link");
    check(!check_material_graph_link(graph, "uv", "nothing", "sum", "a").empty(), "a missing output takes no link");
    check(check_material_graph_link(graph, "uv", "u", "sum", "a").empty(), "any two value types link");
}

void test_used_nodes_and_lines()
{
    std::printf("test_used_nodes_and_lines\n");
    auto graph = make_graph_with_output();
    add_node(graph, "wave", "sine");
    add_node(graph, "time", "time");
    link(graph, "wave", "in", "time");
    add_node(graph, "orphan", "cosine");
    link(graph, "output", "roughness", "wave");
    const auto result = compile_material_graph(graph);
    check(get_info(graph, result, "wave").is_used && get_info(graph, result, "time").is_used, "what feeds the output is used");
    check(!get_info(graph, result, "orphan").is_used, "a node the output never reads is unused");
    check(!contains(result.shader, "n_orphan"), "an unused node is not in the shader");
    check(!contains(result.shader, "n_time"), "a built-in input is written where it is read");
    const auto& wave = get_info(graph, result, "wave");
    std::vector<std::string> lines;
    std::stringstream stream(result.shader);
    for(std::string line; std::getline(stream, line);)
    {
        lines.push_back(line);
    }
    check(wave.first_line > 0 && wave.first_line <= lines.size() && contains(lines[wave.first_line - 1], "// wave: Sine"),
          "a node's first line is its comment");
    check(wave.line_count == 2 && contains(lines[wave.first_line], "float n_wave = sin(i.time);"), "and its statement follows");
}

void test_parameters()
{
    std::printf("test_parameters\n");
    auto graph = make_graph_with_output();
    std::string previous;
    const auto chain = [&](const std::string& id, const std::string& output)
    {
        const std::string read = make_material_graph_link(id, output);
        if(previous.empty())
        {
            previous = read;
            return;
        }
        const std::string sum = "sum_" + id;
        add_node(graph, sum, "add");
        link(graph, sum, "a", previous);
        link(graph, sum, "b", read);
        previous = sum;
    };
    for(int i = 0; i < 5; ++i)
    {
        const std::string id = "scalar_" + std::to_string(i);
        add_node(graph, id, "scalar_parameter");
        chain(id, "");
    }
    for(int i = 0; i < 2; ++i)
    {
        const std::string id = "color_" + std::to_string(i);
        add_node(graph, id, "color_parameter");
        chain(id, "rgb");
    }
    link(graph, "output", "base_color", previous);
    const auto result = compile_material_graph(graph);
    check(!result.has_errors(), "parameters compile" + describe(result));
    check(result.parameters.size() == 7 && result.parameter_registers == 4, "2 vectors and 5 scalars take 4 registers");
    const auto find = [&](const std::string& id) -> const material_graph_parameter*
    {
        for(const auto& parameter : result.parameters)
        {
            if(parameter.node_id == id)
            {
                return &parameter;
            }
        }
        return nullptr;
    };
    check(find("color_0") && find("color_0")->register_index == 0 && find("color_1")->register_index == 1, "vectors come first");
    check(find("scalar_4") && find("scalar_4")->register_index == 3 && find("scalar_4")->component == 0, "scalars share registers four to one");
    check(contains(result.shader, "uniform vec4 u_mg_params[4];"), "the array is declared at its size");
    check(find("scalar_0") && find("scalar_0")->name == "scalar_0", "a parameter without a name takes its node's id");
}

/// A texture handle found by @p key, as a graph file naming it gives it.
auto make_texture_handle(const std::string& key) -> asset_handle<gfx::texture>
{
    const std::string text = R"({"material_graph": {"nodes": [{"id": "map", "type": "texture_sample", "texture_key": ")" + key + R"("}]}})";
    material_graph graph;
    load_from_string(text, graph);
    return graph.nodes.empty() ? asset_handle<gfx::texture>{} : graph.nodes.front().texture;
}

auto find_parameter(const material_graph_compile_result& result, const std::string& name) -> const material_graph_parameter*
{
    const auto it = std::find_if(result.parameters.begin(),
                                 result.parameters.end(),
                                 [&](const material_graph_parameter& parameter)
                                 {
                                     return parameter.name == name;
                                 });
    return it == result.parameters.end() ? nullptr : &*it;
}

auto find_link(const material_graph& graph, const std::string& node_id, const std::string& pin) -> std::string
{
    const int index = find_material_graph_node(graph, node_id);
    const auto* input = index >= 0 ? find_material_graph_input(graph.nodes[size_t(index)], pin) : nullptr;
    return input ? input->link : std::string{};
}

void test_graph_defaults()
{
    std::printf("test_graph_defaults\n");
    auto graph = make_graph_with_output();
    add_node(graph, "gloss", "scalar_parameter");
    add_node(graph, "albedo", "texture_sample");
    link(graph, "output", "roughness", "gloss");
    link(graph, "output", "base_color", "albedo.rgb");
    const auto before = compile_material_graph(graph);
    check(set_material_graph_parameter_default(graph, "gloss", math::vec4(0.7f)), "a parameter's default is set by node");
    check(!set_material_graph_parameter_default(graph, "albedo", math::vec4(0.7f)), "a texture node has no parameter default");
    const auto texture = make_texture_handle("engine:/data/textures/default_color.dds");
    check(set_material_graph_node_texture(graph, "albedo", texture), "a texture node's texture is set by node");
    check(!set_material_graph_node_texture(graph, "gloss", texture), "a parameter reads no texture");
    const auto after = compile_material_graph(graph);
    const auto* gloss = find_parameter(after, "gloss");
    check(gloss && std::abs(gloss->default_value.x - 0.7f) < 0.0001f, "the compile takes the new default");
    check(after.shader == before.shader, "a default and a texture change no code: the shader stays");
    auto& node = graph.nodes[size_t(find_material_graph_node(graph, "gloss"))];
    check(!find_material_parameter_slider(node), "a parameter has no slider until Slider Max is above Slider Min");
    set_material_graph_setting(node, MATERIAL_PARAMETER_SLIDER_MAX_SETTING, "2");
    const auto slider = find_material_parameter_slider(node);
    check(slider && slider->x == 0.0f && slider->y == 2.0f, "Slider Max alone ranges from the default minimum, 0");
    set_material_graph_setting(node, MATERIAL_PARAMETER_SLIDER_MIN_SETTING, "2");
    check(!find_material_parameter_slider(node), "an empty range is no slider");
}

/// The names of the Standard graph's maps, in the order the PBR inspector showed them.
const std::vector<std::string> STANDARD_MAPS = {"Color Map", "Normal Map", "Roughness Map", "Metallic Map", "Emissive Map", "AO Map"};

/// A masked, tiled, two-sided Standard material with a color map, a map of its own for roughness and for metallic,
/// and a normal map, as its graph: every node kind the builder makes.
auto make_mapped_standard_graph() -> material_graph
{
    standard_surface mapped;
    mapped.color_map = make_texture_handle("engine:/data/textures/default_color.dds");
    mapped.roughness_map = make_texture_handle("engine:/data/textures/default_color.dds");
    mapped.metallic_map = make_texture_handle("engine:/data/textures/default_normal.dds");
    mapped.normal_map = make_texture_handle("engine:/data/textures/default_normal.dds");
    mapped.tiling = math::vec2(2.0f, 3.0f);
    mapped.alpha = alpha_mode::mask;
    mapped.alpha_cutoff = 0.4f;
    mapped.camera_fade_distance = 2.0f;
    mapped.cull = cull_type::none;
    return make_standard_material_graph(mapped);
}

/// A Standard material in the specular workflow, with its specular map.
auto make_specular_standard_graph() -> material_graph
{
    standard_surface specular;
    specular.workflow = standard_workflow::specular;
    specular.specular_color = math::color(0.5f, 0.5f, 0.5f, 1.0f);
    specular.glossiness = 0.7f;
    specular.specular_map = make_texture_handle("engine:/data/textures/default_color.dds");
    return make_standard_material_graph(specular);
}

auto find_static_switch_value(const material_graph& graph, const std::string& id) -> std::string
{
    const int index = find_material_graph_node(graph, id);
    const auto* value = index >= 0 ? find_material_graph_setting(graph.nodes[size_t(index)], "value") : nullptr;
    return value ? *value : std::string{};
}

auto get_texture_names(const material_graph_compile_result& result) -> std::vector<std::string>
{
    std::vector<std::string> names;
    for(const auto& texture : result.textures)
    {
        names.push_back(texture.name);
    }
    return names;
}

auto find_texture(const material_graph_compile_result& result, const std::string& name) -> const material_graph_texture*
{
    for(const auto& texture : result.textures)
    {
        if(texture.name == name)
        {
            return &texture;
        }
    }
    return nullptr;
}

void test_standard_material()
{
    std::printf("test_standard_material\n");
    const standard_surface plain;
    const auto standard = make_standard_material_graph(plain);
    const auto plain_result = compile_material_graph(standard);
    check(!plain_result.has_errors() && !has_warning(plain_result),
          "the default Standard material compiles cleanly, empty maps without warnings" + describe(plain_result));
    for(const char* name : {"Base Color", "Roughness", "Metallic", "Bumpiness", "Emissive Color", "Emissive Intensity",
                            "Subsurface Color", "Tiling", "Dither Threshold"})
    {
        check(find_parameter(plain_result, name) != nullptr, std::string("its values are parameters: ") + name);
    }
    check(find_parameter(plain_result, "Alpha Cutoff") == nullptr, "an opaque material has no Alpha Cutoff to clip with");
    check(find_parameter(plain_result, "Specular Color") == nullptr, "the metallic workflow has no specular color");
    check(get_texture_names(plain_result) == STANDARD_MAPS, "every map is a named texture, empty or not, in the PBR inspector's order");
    const auto* roughness_map = find_texture(plain_result, "Roughness Map");
    check(roughness_map && !roughness_map->description.empty(), "a map carries its hint");
    check(find_link(standard, "color_map", "uv") == "uv" && find_link(standard, "uv", "tiling") == "tiling.xyzw.xy",
          "the maps are read at the UV the Tiling parameter scales");
    const auto* roughness = find_parameter(plain_result, "Roughness");
    check(roughness && std::abs(roughness->default_value.x - plain.roughness) < 0.0001f, "a parameter's default is the surface's value");
    const auto* base = find_parameter(plain_result, "Base Color");
    check(base && base->default_value == plain.base_color.to_linear().value, "colors are given in linear space");
    check(find_static_switch_value(standard, "packed_metal_roughness") == "false", "two empty maps are not one packed map");
    check(plain_result.static_switches.size() == 1 && plain_result.static_switches.front().name == "Packed Metal Roughness" &&
              !plain_result.static_switches.front().value,
          "the packing is a named Static Switch the inspector shows");
    const auto& roughness_node = standard.nodes[size_t(find_material_graph_node(standard, "roughness"))];
    const auto range = find_material_parameter_slider(roughness_node);
    check(range && range->x == 0.0f && range->y == 1.0f, "Roughness keeps the PBR inspector's slider");
    check(find_link(standard, "output", "camera_fade_distance") == "dither_threshold", "the Dither Threshold fades it near the camera");
    graph_material plain_graph;
    plain_graph.set_graph(standard);
    check(!plain_result.uses_opacity_mask && plain_graph.get_cull_type() != cull_type::none && plain_graph.casts_shadow(),
          "an opaque, culled material draws and casts so");
    check(find_parameter(plain_result, "Base Color")->changes == (render_change::albedo | render_change::fade) &&
              find_parameter(plain_result, "Roughness")->changes == render_change::specular &&
              find_parameter(plain_result, "Emissive Intensity")->changes == render_change::emission &&
              find_texture(plain_result, "Color Map")->changes == render_change::albedo,
          "each value changes only the aspects its channels feed");

    standard_surface packed;
    packed.roughness_map = make_texture_handle("engine:/data/textures/default_color.dds");
    packed.metallic_map = packed.roughness_map;
    const auto packed_graph = make_standard_material_graph(packed);
    const auto packed_result = compile_material_graph(packed_graph);
    check(find_static_switch_value(packed_graph, "packed_metal_roughness") == "true" && packed_result.static_switches.front().value,
          "one map for both is the packed one");
    check(find_link(packed_graph, "packed_roughness_metallic", "a") == "roughness_map.g" &&
              find_link(packed_graph, "packed_roughness_metallic", "b") == "metallic_map.b" &&
              get_texture_names(packed_result) == STANDARD_MAPS,
          "packed, roughness is read from green and metallic from blue, and both maps keep their rows");

    const auto graph = make_mapped_standard_graph();
    const auto result = compile_material_graph(graph);
    check(!result.has_errors() && !has_warning(result), "a mapped, masked, two-sided material compiles cleanly" + describe(result));
    check(find_link(graph, "roughness_metallic", "a") == "roughness_map.r" && find_link(graph, "roughness_metallic", "b") == "metallic_map.r",
          "a map of each reads roughness and metallic from their red");
    check(find_link(graph, "normal_map", "strength") == "bumpiness", "the normal map reads at the material's bumpiness");
    const auto* tiling = find_parameter(result, "Tiling");
    check(tiling && tiling->default_value.x == 2.0f && tiling->default_value.y == 3.0f, "the Tiling parameter holds the surface's");
    check(find_link(graph, "output", "opacity_mask") == "albedo.out.a" && find_link(graph, "output", "opacity_mask_clip") == "alpha_cutoff" &&
              result.uses_opacity_mask,
          "the alpha cutout is the Opacity Mask, clipped at the Alpha Cutoff parameter");
    const auto* cutoff = find_parameter(result, "Alpha Cutoff");
    check(cutoff && std::abs(cutoff->default_value.x - 0.4f) < 0.0001f && cutoff->changes == render_change::coverage,
          "Alpha Cutoff holds the surface's cutoff, and changes coverage");
    check((find_parameter(result, "Base Color")->changes & render_change::coverage) != 0u, "a masked base color's alpha is coverage");
    const auto* fade = find_parameter(result, "Dither Threshold");
    check(fade && fade->default_value.x == 2.0f, "Dither Threshold holds the surface's distance");
    graph_material masked_graph;
    masked_graph.set_graph(graph);
    check(masked_graph.get_cull_type() == cull_type::none, "no culling is Two Sided");
    const size_t two_sided_define = result.shader.find("#define MATERIAL_TWO_SIDED 1");
    check(two_sided_define != std::string::npos && two_sided_define < result.shader.find("material_graph/material_graph.sh"),
          "Two Sided is defined before material_graph.sh, whose back-face normal flip tests it with #if");
    check(contains(result.shader, std::string("uniform vec4 ") + MATERIAL_GRAPH_NORMAL_CHANNELS_UNIFORM) &&
              contains(result.shader, std::string(MATERIAL_GRAPH_NORMAL_CHANNELS_UNIFORM) + "["),
          "a normal map reads its texture's channel layout, set at draw time");

    standard_surface blended;
    blended.alpha = alpha_mode::blend;
    blended.cull = cull_type::clockwise;
    const auto blended_standard = make_standard_material_graph(blended);
    const auto blended_result = compile_material_graph(blended_standard);
    check(blended_result.blend_mode == k_default_translucent_blend_mode && blended_result.is_translucent() &&
              !blended_result.uses_opacity_mask,
          "a transparent material takes the default see-through Blend Mode, with no shadow casters");
    check(k_default_translucent_blend_mode != material_blend_mode::dithered || contains(blended_result.shader, "#define MATERIAL_DITHERED 1"),
          "the Dithered default dithers it by its alpha in the G-buffer");
    graph_material blended_graph;
    blended_graph.set_graph(blended_standard);
    check(!blended_graph.casts_shadow() && blended_graph.is_translucent(), "and casts no shadow");
    check(blended_graph.get_cull_type() == cull_type::clockwise, "front-face culling is Cull Front Faces");
    standard_surface faded;
    faded.base_color = math::color(1.0f, 1.0f, 1.0f, 0.5f);
    const auto faded_result = compile_material_graph(make_standard_material_graph(faded));
    check(faded_result.uses_opacity_mask && !faded_result.is_translucent() && contains(faded_result.shader, "s.opacity_mask_clip = 0.25;"),
          "an opaque material whose base color's alpha is below 1 dithers it out, as the PBR material did");
}

/// The Opacity of a graph's Surface Output: its link, empty while unlinked.
auto get_opacity_link(const material_graph& graph) -> std::string
{
    const auto* opacity =
        find_material_graph_input(graph.nodes[size_t(find_material_graph_output(graph))], "opacity_mask");
    return opacity != nullptr ? opacity->link : std::string();
}

/// A Blend Mode chosen in the inspector or the Material Graph window keeps the Opacity with it: a see-through Standard
/// material reads its colour's alpha as its Opacity, so a material instance's Base Color alpha changes it, and Opaque
/// lets it go again unless the material masks by it on purpose.
void test_blend_mode_keeps_opacity()
{
    std::printf("test_blend_mode_keeps_opacity\n");
    auto standard = make_standard_material_graph({});
    check(get_opacity_link(standard).empty() && !compile_material_graph(standard).uses_opacity_mask,
          "the default Standard material is opaque and reads no alpha");
    check(apply_material_graph_blend_mode(standard, material_blend_mode::dithered) &&
              get_opacity_link(standard) == "albedo.out.a",
          "Dithered reads the Base Color's alpha, times the Color Map's, as the Opacity");
    const auto dithered = compile_material_graph(standard);
    check(dithered.blend_mode == material_blend_mode::dithered && !dithered.has_errors() &&
              contains(dithered.shader, "s.opacity_mask = "),
          "the dithered surface compiles with its Opacity read from the colour: " + describe(dithered));
    const bool has_base_color = std::any_of(dithered.parameters.begin(),
                                            dithered.parameters.end(),
                                            [](const material_graph_parameter& parameter)
                                            {
                                                return parameter.node_id == "base_color";
                                            });
    check(has_base_color, "the Base Color is a parameter, which a material instance sets, its alpha with it");
    check(apply_material_graph_blend_mode(standard, material_blend_mode::translucent) &&
              get_opacity_link(standard) == "albedo.out.a",
          "another see-through mode keeps the link");
    check(apply_material_graph_blend_mode(standard, material_blend_mode::opaque) &&
              get_opacity_link(standard).empty() && !compile_material_graph(standard).uses_opacity_mask,
          "Opaque lets the alpha go again, so the surface is not masked by it");
    check(!apply_material_graph_blend_mode(standard, material_blend_mode::opaque),
          "setting the mode it has changes nothing");

    standard_surface faded;
    faded.base_color = math::color(1.0f, 1.0f, 1.0f, 0.5f);
    auto faded_graph = make_standard_material_graph(faded);
    apply_material_graph_blend_mode(faded_graph, material_blend_mode::dithered);
    apply_material_graph_blend_mode(faded_graph, material_blend_mode::opaque);
    check(compile_material_graph(faded_graph).uses_opacity_mask,
          "an opaque material masked by its alpha (an Opacity Mask Clip of its own) keeps the link");

    auto textured = make_graph_with_output();
    const std::string output = textured.nodes[size_t(find_material_graph_output(textured))].id;
    add_node(textured, "tex", "texture_sample");
    link(textured, output, "base_color", "tex.rgb");
    apply_material_graph_blend_mode(textured, material_blend_mode::translucent);
    check(get_opacity_link(textured) == "tex.a", "a Base Color read from a texture's RGB takes the texture's A");
    auto linked = make_graph_with_output();
    add_node(linked, "tex", "texture_sample");
    add_node(linked, "mask", "texture_sample");
    link(linked, output, "base_color", "tex.rgb");
    link(linked, output, "opacity_mask", "mask.r");
    apply_material_graph_blend_mode(linked, material_blend_mode::dithered);
    check(get_opacity_link(linked) == "mask.r", "an Opacity linked already stays as it is");
    apply_material_graph_blend_mode(linked, material_blend_mode::opaque);
    check(get_opacity_link(linked) == "mask.r", "and Opaque keeps it: the graph masks by it");
    auto plain = make_graph_with_output();
    apply_material_graph_blend_mode(plain, material_blend_mode::dithered);
    check(get_opacity_link(plain).empty(), "a Base Color that reads no colour leaves the Opacity unlinked");

    // A three-component colour has no alpha: its "a" would read 0 and hide the surface.
    auto narrow = make_graph_with_output();
    add_node(narrow, "tint", "vector3");
    add_node(narrow, "shade", "multiply");
    link(narrow, "shade", "a", "tint");
    link(narrow, output, "base_color", "shade.out.rgb");
    apply_material_graph_blend_mode(narrow, material_blend_mode::translucent);
    check(get_opacity_link(narrow).empty(), "a Base Color of three components leaves the Opacity unlinked");

    // An Opacity typed in stays: a Translucent surface at 0.4 turned Additive keeps 0.4.
    auto typed = make_graph_with_output();
    add_node(typed, "tex", "texture_sample");
    link(typed, output, "base_color", "tex.rgb");
    set_value(typed, output, "opacity_mask", math::vec4(0.4f));
    apply_material_graph_blend_mode(typed, material_blend_mode::translucent);
    apply_material_graph_blend_mode(typed, material_blend_mode::additive);
    const auto* typed_opacity =
        find_material_graph_input(typed.nodes[size_t(find_material_graph_output(typed))], "opacity_mask");
    check(get_opacity_link(typed).empty() && typed_opacity != nullptr && typed_opacity->value.x == 0.4f,
          "an Opacity set to a value of its own keeps it");
}

/// The Surface Output's Fade input of @p graph: its link, "none" without the input.
auto get_fade_link(const material_graph& graph) -> std::string
{
    const auto* fade =
        find_material_graph_input(graph.nodes[size_t(find_material_graph_output(graph))], MATERIAL_FADE_PIN);
    return fade != nullptr ? fade->link : std::string("none");
}

/// @p graph as a file written before the Fade: no Fade input, and format version 1.
auto make_pre_fade_file(material_graph graph) -> std::string
{
    auto& output = graph.nodes[size_t(find_material_graph_output(graph))];
    output.inputs.erase(std::remove_if(output.inputs.begin(),
                                       output.inputs.end(),
                                       [](const material_graph_input& input)
                                       {
                                           return input.pin == MATERIAL_FADE_PIN;
                                       }),
                        output.inputs.end());
    std::string text = save_to_string(graph);
    const auto version = text.find("\"version\": 2");
    if(version != std::string::npos)
    {
        text.replace(version, std::string("\"version\": 2").size(), "\"version\": 1");
    }
    return text;
}

/// An Opaque Standard material fades by its Base Color's own alpha where the camera sees it, per material instance too,
/// while its shadow stays the shared depth-only one; a see-through or masked one reads its alpha as its Opacity
/// instead. Standard graphs saved before the Fade get it on load.
void test_standard_fade()
{
    std::printf("test_standard_fade\n");
    auto standard = make_standard_material_graph({});
    check(get_fade_link(standard) == "base_color.a", "an opaque Standard material fades by its Base Color's own alpha");
    const auto opaque = compile_material_graph(standard);
    check(contains(opaque.shader, "#define MATERIAL_FADE 1") && contains(opaque.shader, "s.fade = ") &&
              !opaque.uses_opacity_mask && !opaque.has_errors(),
          "it compiles the fade without a mask: " + describe(opaque));
    graph_material faded;
    faded.set_graph(standard);
    check(!faded.draws_own_shadow() && !faded.is_translucent(),
          "its shadow is the shared depth-only one, and the GI keeps it whole");
    apply_material_graph_blend_mode(standard, material_blend_mode::dithered);
    const auto dithered = compile_material_graph(standard);
    check(!contains(dithered.shader, "#define MATERIAL_FADE 1") && !contains(dithered.shader, "s.fade = "),
          "a see-through mode reads its Opacity and not the Fade");
    apply_material_graph_blend_mode(standard, material_blend_mode::opaque);
    check(get_fade_link(standard) == "base_color.a" &&
              contains(compile_material_graph(standard).shader, "#define MATERIAL_FADE 1"),
          "back to Opaque it fades again");
    standard_surface masked;
    masked.alpha = alpha_mode::mask;
    check(get_fade_link(make_standard_material_graph(masked)) == "none",
          "a masked Standard material masks by its alpha and does not fade");
    auto plain = make_graph_with_output();
    check(!contains(compile_material_graph(plain).shader, "#define MATERIAL_FADE 1"),
          "a surface with no Fade of its own compiles no fade");
    // A value feeding only the Fade changes only what the camera sees: the shadow maps and the GI's cards keep theirs.
    add_node(plain, "fade_amount", "scalar_parameter");
    link(plain, plain.nodes[size_t(find_material_graph_output(plain))].id, MATERIAL_FADE_PIN, "fade_amount");
    const auto scalar_fade = compile_material_graph(plain);
    const auto fade_parameter = std::find_if(scalar_fade.parameters.begin(),
                                             scalar_fade.parameters.end(),
                                             [](const material_graph_parameter& parameter)
                                             {
                                                 return parameter.node_id == "fade_amount";
                                             });
    check(fade_parameter != scalar_fade.parameters.end() && fade_parameter->changes == render_change::fade &&
              (render_interest::shadow_caster & render_change::fade) == 0u &&
              (render_interest::gi_card_capture & render_change::fade) == 0u &&
              (render_change::material_aspects & render_change::fade) != 0u,
          "a value feeding only the Fade is a change of the fade alone, which no shadow or GI card reads");

    // Saved before the Fade: an opaque Standard graph gets it, a Dithered one reads its colour's alpha, others nothing.
    material_graph loaded;
    check(load_from_string(make_pre_fade_file(make_standard_material_graph({})), loaded) &&
              get_fade_link(loaded) == "base_color.a",
          "an opaque Standard graph saved before the Fade gets it on load");
    auto old_dithered = make_standard_material_graph({});
    set_material_graph_blend_mode(old_dithered, material_blend_mode::dithered);
    material_graph loaded_dithered;
    check(load_from_string(make_pre_fade_file(old_dithered), loaded_dithered) &&
              get_opacity_link(loaded_dithered) == "albedo.out.a",
          "a Dithered Standard graph saved with its Opacity left at 1 reads its colour's alpha on load");
    auto custom = make_graph_with_output();
    add_node(custom, "tex", "texture_sample");
    link(custom, custom.nodes[size_t(find_material_graph_output(custom))].id, "base_color", "tex.rgb");
    material_graph loaded_custom;
    check(load_from_string(make_pre_fade_file(custom), loaded_custom) && get_fade_link(loaded_custom) == "none" &&
              get_opacity_link(loaded_custom).empty(),
          "a graph of another shape loads as it was saved");
    material_graph resaved;
    auto unlinked = make_standard_material_graph({});
    find_material_graph_input(unlinked.nodes[size_t(find_material_graph_output(unlinked))], MATERIAL_FADE_PIN)
        ->link.clear();
    check(get_fade_link(unlinked).empty() && load_from_string(save_to_string(unlinked), resaved) &&
              get_fade_link(resaved).empty(),
          "a Fade a file of this version leaves unlinked stays unlinked");
}

/// Where scripts' Standard properties land: Roughness is Glossiness inverted on a specular material, which has no
/// Metallic or Roughness Map.
void test_standard_property_resolution()
{
    std::printf("test_standard_property_resolution\n");
    const auto* roughness = find_standard_property("roughness");
    const auto* glossiness = find_standard_property("glossiness");
    const auto* metallic_property = find_standard_property("metallic");
    const auto* roughness_map = find_standard_property("roughness_map");
    check(roughness && glossiness && metallic_property && roughness_map, "the table has the properties");
    if(!roughness || !glossiness || !metallic_property || !roughness_map)
    {
        return;
    }
    graph_material metallic;
    metallic.set_graph(make_standard_material_graph({}));
    const auto metallic_roughness = resolve_standard_property(metallic, *roughness);
    check(metallic_roughness.property == roughness && !metallic_roughness.is_inverted, "a metallic material holds Roughness itself");
    standard_surface specular_surface;
    specular_surface.workflow = standard_workflow::specular;
    graph_material specular;
    specular.set_graph(make_standard_material_graph(specular_surface));
    const auto specular_roughness = resolve_standard_property(specular, *roughness);
    check(specular_roughness.property == glossiness && specular_roughness.is_inverted,
          "a specular material holds Roughness as Glossiness, inverted");
    const auto held = make_standard_parameter_value(*glossiness, apply_standard_inversion(specular_roughness, math::vec4(0.3f)));
    check(specular.set_parameter(glossiness->name, held) && std::abs(specular.get_parameter(glossiness->name)->x - 0.7f) < 0.0001f,
          "a roughness of 0.3 is a glossiness of 0.7");
    check(std::abs(apply_standard_inversion(specular_roughness, *specular.get_parameter(glossiness->name)).x - 0.3f) < 0.0001f,
          "and reads back as 0.3");
    check(resolve_standard_property(specular, *metallic_property).property == nullptr &&
              resolve_standard_property(specular, *roughness_map).property == nullptr,
          "it holds no Metallic and no Roughness Map");
}

void test_specular_workflow()
{
    std::printf("test_specular_workflow\n");
    const auto graph = make_specular_standard_graph();
    const auto result = compile_material_graph(graph);
    check(!result.has_errors() && !has_warning(result), "a specular Standard material compiles cleanly" + describe(result));
    const size_t define = result.shader.find("#define MATERIAL_SPECULAR_WORKFLOW 1");
    check(define != std::string::npos && define < result.shader.find("material_graph/material_graph.sh"),
          "the workflow is defined before the includes");
    check(contains(result.shader, "s.specular = ") && contains(result.shader, "s.glossiness = ") &&
              !contains(result.shader, "s.metallic = ") && !contains(result.shader, "s.roughness = "),
          "the shader writes specular and glossiness, not the other workflow's channels");
    check(find_parameter(result, "Specular Color") && find_parameter(result, "Glossiness") && !find_parameter(result, "Roughness"),
          "its values are the specular workflow's");
    check(find_parameter(result, "Specular Color")->register_index >= material::MAX_INSTANCE_CONSTANTS &&
              find_parameter(result, "Glossiness")->register_index < material::MAX_INSTANCE_CONSTANTS,
          "the specular color is the material's, so the scalars keep a per-instance register");
    check(find_texture(result, "Specular Map") && !find_texture(result, "Roughness Map"), "the specular map replaces roughness and metallic");
    check((find_parameter(result, "Base Color")->changes & render_change::specular) != 0u, "the diffuse color takes part in the specular");
    auto metallic = make_graph_with_output();
    add_node(metallic, "rough", "scalar_parameter");
    link(metallic, "output", "roughness", "rough");
    auto& output = metallic.nodes[size_t(find_material_graph_output(metallic))];
    set_material_graph_setting(output, MATERIAL_WORKFLOW_SETTING, MATERIAL_WORKFLOW_SPECULAR);
    const auto unused = compile_material_graph(metallic);
    check(!get_info(metallic, unused, "rough").is_used && unused.parameters.empty(),
          "a link into the other workflow's channel is not in the shader");
    check(is_material_graph_specular_workflow(metallic) && get_material_graph_workflow_label(metallic) == "Specular" &&
              !is_material_graph_specular_workflow(make_graph_with_output()) &&
              get_material_graph_workflow_label(make_graph_with_output()) == "Metallic",
          "the workflow is named as the Surface Output's setting shows it");
    const auto* workflow = find_material_setting_def(*find_material_node_def(MATERIAL_GRAPH_OUTPUT_TYPE), MATERIAL_WORKFLOW_SETTING);
    check(get_material_setting_choice_label(*workflow, MATERIAL_WORKFLOW_METALLIC) == "Metallic" &&
              get_material_setting_choice_label(*workflow, "unknown") == "unknown",
          "a choice shows its label, a value outside the choices itself");
    const auto dielectric = convert_specular_to_metallic(math::vec3(0.8f, 0.2f, 0.2f), math::vec3(0.02f), 0.6f);
    check(dielectric.metallic == 0.0f && std::abs(dielectric.roughness - 0.4f) < 0.0001f,
          "a specular below a dielectric's is a dielectric, rough by 1 - glossiness");
    const auto metal = convert_specular_to_metallic(math::vec3(0.0f), math::vec3(0.95f, 0.64f, 0.54f), 1.0f);
    check(metal.metallic > 0.99f && std::abs(metal.base_color.x - 0.95f) < 0.01f && metal.roughness == 0.0f,
          "a black diffuse under a bright specular is a metal of the specular's color");
}

void test_graph_naming_and_estimates()
{
    std::printf("test_graph_naming_and_estimates\n");
    auto graph = make_graph_with_output();
    add_node(graph, "tex", "texture_sample");
    set_material_graph_setting(graph.nodes.back(), MATERIAL_PARAMETER_NAME_SETTING, "Detail Map");
    set_material_graph_setting(graph.nodes.back(), MATERIAL_PARAMETER_DESCRIPTION_SETTING, "Fine detail.");
    add_node(graph, "glow", "color_parameter");
    set_material_graph_setting(graph.nodes.back(), MATERIAL_PARAMETER_NAME_SETTING, "Glow");
    set_value(graph, "glow", "value", math::vec4(0.5f, 0.25f, 1.0f, 1.0f));
    add_node(graph, "strength", "scalar_parameter");
    set_material_graph_setting(graph.nodes.back(), MATERIAL_PARAMETER_PER_INSTANCE_SETTING, MATERIAL_PARAMETER_PER_INSTANCE_OFF);
    set_value(graph, "strength", "value", math::vec4(4.0f));
    add_node(graph, "tint", "multiply");
    link(graph, "tint", "a", "tex.rgb");
    link(graph, "tint", "b", "glow.rgb");
    add_node(graph, "lit", "multiply");
    link(graph, "lit", "a", "tint");
    link(graph, "lit", "b", "strength");
    link(graph, "output", "emissive", "lit");
    add_node(graph, "tone", "vector_parameter");
    link(graph, "output", "base_color", "tone.xyz");
    const auto result = compile_material_graph(graph);
    check(!result.has_errors(), "a named texture compiles" + describe(result));
    const auto* texture = find_texture(result, "Detail Map");
    check(texture && texture->description == "Fine detail.", "a texture node is set by its Parameter Name, and carries its Description");
    const auto* strength = find_parameter(result, "strength");
    const auto* tone = find_parameter(result, "tone");
    check(strength && tone && strength->register_index > tone->register_index,
          "a parameter that is not per instance takes a register after those that are");
    check(result.parameters.size() == 3 && result.parameters[0].name == "Glow" && result.parameters[1].name == "strength",
          "the parameters list in the graph's order");
    check(result.emissive.is_known && result.emissive.parameters.size() == 2, "the emissive chain of Multiply nodes is estimated");
    graph_material mat;
    mat.set_graph(graph);
    const auto emissive = mat.get_emissive_estimate();
    check(std::abs(emissive.x - 2.0f) < 0.0001f && std::abs(emissive.z - 4.0f) < 0.0001f,
          "the estimate is the product of the parameters' values, a texture reading white");
    mat.set_parameter("strength", math::vec4(1.0f));
    check(std::abs(mat.get_emissive_estimate().z - 1.0f) < 0.0001f, "and follows a value set by name");
    auto noisy = make_graph_with_output();
    add_node(noisy, "holes", "noise");
    link(noisy, "output", "emissive", "holes");
    check(!compile_material_graph(noisy).emissive.is_known, "an emissive that is not such a chain is not estimated");
}

/// A PBR material's .mat as an older version saved it: values packed into surface_data, the alpha test apart.
constexpr const char* LEGACY_PBR_SOURCE = R"({"material": {"polymorphic_id": 2147483649, "polymorphic_name": "pbr_material",
    "ptr_wrapper": {"id": 2147483649, "data": {
        "base_type": {"cull_type": 0},
        "base_color": {"r": 1.0, "g": 0.5, "b": 0.25, "a": 1.0},
        "emissive_intensity": 2.0,
        "surface_data": {"x": 0.6, "y": 0.2, "z": 1.5, "w": 0.4},
        "tiling": {"x": 2.0, "y": 2.0},
        "dither_threshold": {"x": 0.5, "y": 3.0}}}}})";

void test_legacy_pbr_material()
{
    std::printf("test_legacy_pbr_material\n");
    const fs::path file = temp_path("unravel_legacy_pbr_material.mat");
    {
        std::ofstream out(file, std::ios::binary);
        out << LEGACY_PBR_SOURCE;
    }
    std::shared_ptr<material> loaded;
    load_from_file(file.string(), loaded);
    const auto* graph = loaded ? loaded->safe_cast<graph_material>() : nullptr;
    check(graph != nullptr, "a PBR material's file loads as a graph material");
    if(graph == nullptr)
    {
        return;
    }
    check(std::abs(graph->get_parameter("Roughness")->x - 0.6f) < 0.0001f &&
              std::abs(graph->get_parameter("Metallic")->x - 0.2f) < 0.0001f &&
              std::abs(graph->get_parameter("Bumpiness")->x - 1.5f) < 0.0001f,
          "its packed values become the Standard graph's parameters");
    check(graph->get_parameter("Base Color") == math::color(1.0f, 0.5f, 0.25f, 1.0f).to_linear().value, "its colors, in linear space");
    check(graph->uses_opacity_mask() && std::abs(graph->get_parameter("Alpha Cutoff")->x - 0.4f) < 0.0001f,
          "a cutoff other than the opaque one, saved before the alpha mode was, makes it masked");
    check(graph->get_parameter("Dither Threshold")->x == 3.0f, "the dither threshold keeps its distance");
    check(graph->get_cull_type() == cull_type::none, "no culling stays Two Sided");
    fs::error_code ec;
    fs::remove(file, ec);
}

void test_conditions_and_discard()
{
    std::printf("test_conditions_and_discard\n");
    auto graph = make_graph_with_output();
    add_node(graph, "clock", "time");
    add_node(graph, "half", "constant");
    set_value(graph, "half", "value", math::vec4(0.5f));
    add_node(graph, "early", "compare");
    set_material_graph_setting(graph.nodes.back(), "operation", "<");
    link(graph, "early", "a", "clock");
    link(graph, "early", "b", "half");
    add_node(graph, "red", "vector3");
    set_value(graph, "red", "value", math::vec4(1.0f, 0.0f, 0.0f, 0.0f));
    add_node(graph, "pick", "branch");
    link(graph, "pick", "condition", "early");
    link(graph, "pick", "true", "red");
    add_node(graph, "split_at", "if");
    link(graph, "split_at", "a", "clock");
    link(graph, "split_at", "b", "half");
    link(graph, "split_at", "greater", "pick");
    link(graph, "output", "base_color", "split_at");
    add_node(graph, "holes", "noise");
    add_node(graph, "cut", "discard");
    link(graph, "cut", "value", "holes");
    auto result = compile_material_graph(graph);
    check(!result.has_errors(), "If, Compare, Branch and Discard compile" + describe(result));
    check(get_info(graph, result, "pick").type == material_value_type::float3 &&
              get_info(graph, result, "split_at").type == material_value_type::float3,
          "Branch and If take the widest input they choose between");
    check(contains(result.shader, "((i.time < 0.5) ? 1.0 : 0.0)"), "Compare writes its operation between A and B");
    check(get_info(graph, result, "cut").is_used && contains(result.shader, "mg_discard_if(n_holes < 0.5);"),
          "a Discard node acts with no link: its test is in the shader");
    check(result.uses_opacity_mask && !result.is_opacity_mask_animated, "a Discard node masks the material: shadow casters clip too");
    link(graph, "cut", "threshold", "clock");
    result = compile_material_graph(graph);
    check(result.is_opacity_mask_animated, "a Discard node reading the time changes its shadow every frame");
    material_graph_compile_options preview;
    preview.is_preview = true;
    check(!contains(compile_material_graph(graph, preview).shader, "mg_discard_if"), "a node's swatch never discards");
    auto offset = make_graph_with_output();
    add_node(offset, "cut", "discard");
    set_value(offset, "output", "world_position_offset", math::vec4(0.0f, 0.1f, 0.0f, 0.0f));
    result = compile_material_graph(offset);
    check(!contains(result.vertex_shader, "mg_discard_if"), "the vertex stage never discards");
}

void test_graph_upgrade()
{
    std::printf("test_graph_upgrade\n");
    const std::string text = R"({"material_graph": {"nodes": [
        {"id": "output", "type": "surface_output", "inputs": [{"pin": "opacity_mask", "value": [0.2]}],
         "settings": [{"name": "opacity_mask_clip", "value": "0.3"}]}
    ]}})";
    material_graph graph;
    check(load_from_string(text, graph), "a graph naming Opacity Mask Clip as a setting loads");
    const auto& output = graph.nodes.front();
    const auto* clip = find_material_graph_input(output, MATERIAL_OPACITY_MASK_CLIP_PIN);
    check(clip && std::abs(clip->value.x - 0.3f) < 0.0001f && find_material_graph_setting(output, MATERIAL_OPACITY_MASK_CLIP_PIN) == nullptr,
          "the setting becomes the input's value");
    check(contains(compile_material_graph(graph).shader, "s.opacity_mask_clip = 0.3;"), "the shader clips at it");
}

/// Blend Mode and Shading Model: the old Translucent setting's upgrade, the pins each reads, the defines the mains test,
/// the binding, and what a glTF unlit material imports as.
/// The stage defines of mg_forward.sh, per shading model: what a lit and what an unlit surface's main declares.
struct forward_stage_defines
{
    std::map<std::string, std::set<int>> lit;
    std::map<std::string, std::set<int>> unlit;
    /// A lit surface's "gi" variant (FORWARD_GI).
    std::map<std::string, std::set<int>> gi;
    /// A lit surface's front layer variant (FORWARD_GI_LAYER).
    std::map<std::string, std::set<int>> layer;
};

auto read_forward_stage_defines() -> forward_stage_defines
{
    forward_stage_defines defines;
    std::ifstream file(fs::resolve_protocol("engine:/data/shaders/material_graph/mg_forward.sh"));
    // Each open #if chain: what its first branch tests (0 other, 1 MATERIAL_UNLIT, 2 FORWARD_GI, 3 FORWARD_GI_LAYER),
    // whether an #elif FORWARD_GI follows that and whether the front layer takes it too, and which branch the lines are
    // in (0 the first).
    struct block
    {
        int test = 0;
        bool has_gi_branch = false;
        bool gi_branch_has_layer = false;
        int branch = 0;
    };
    std::vector<block> blocks;
    std::string line;
    while(std::getline(file, line))
    {
        if(!line.empty() && line.back() == '\r')
        {
            line.pop_back();
        }
        if(line.rfind("#if", 0) == 0)
        {
            const int test = line == "#if MATERIAL_UNLIT" ? 1 : line == "#if FORWARD_GI" ? 2 : line == "#if FORWARD_GI_LAYER" ? 3 : 0;
            blocks.push_back({test, false, false, 0});
            continue;
        }
        if(line.rfind("#el", 0) == 0 && !blocks.empty())
        {
            if(line.rfind("#elif FORWARD_GI", 0) == 0 && !blocks.back().has_gi_branch)
            {
                blocks.back().has_gi_branch = true;
                blocks.back().gi_branch_has_layer = line == "#elif FORWARD_GI || FORWARD_GI_LAYER";
            }
            blocks.back().branch++;
            continue;
        }
        if(line.rfind("#endif", 0) == 0 && !blocks.empty())
        {
            blocks.pop_back();
            continue;
        }
        std::istringstream words(line);
        std::string directive;
        std::string name;
        int value = -1;
        if(!(words >> directive >> name >> value) || directive != "#define" || name.find("_STAGE") == std::string::npos)
        {
            continue;
        }
        bool for_lit = true;
        bool for_unlit = true;
        bool for_gi = true;
        bool for_layer = true;
        for(const auto& chain : blocks)
        {
            // Which kinds of main the branch the line is in compiles into.
            bool in_lit = true;
            bool in_gi = true;
            bool in_unlit = true;
            bool in_layer = true;
            if(chain.test == 1)
            {
                // #if MATERIAL_UNLIT, then #elif FORWARD_GI when the chain has it, then the lit branch.
                in_unlit = chain.branch == 0;
                in_lit = chain.branch == (chain.has_gi_branch ? 2 : 1);
                in_gi = chain.has_gi_branch ? chain.branch == 1 : in_lit;
                in_layer = chain.gi_branch_has_layer ? chain.branch == 1 : in_lit;
            }
            else if(chain.test == 2)
            {
                in_gi = chain.branch == 0;
                in_lit = chain.branch != 0;
                in_unlit = chain.branch != 0;
                in_layer = chain.branch != 0;
            }
            else if(chain.test == 3)
            {
                in_layer = chain.branch == 0;
                in_lit = chain.branch != 0;
                in_unlit = chain.branch != 0;
                in_gi = chain.branch != 0;
            }
            for_lit = for_lit && in_lit;
            for_gi = for_gi && in_gi;
            for_unlit = for_unlit && in_unlit;
            for_layer = for_layer && in_layer;
        }
        if(for_lit)
        {
            defines.lit[name].insert(value);
        }
        if(for_unlit)
        {
            defines.unlit[name].insert(value);
        }
        if(for_gi)
        {
            defines.gi[name].insert(value);
        }
        if(for_layer)
        {
            defines.layer[name].insert(value);
        }
    }
    return defines;
}

void test_forward_stages()
{
    std::printf("test_forward_stages\n");
    const auto defines = read_forward_stage_defines();
    require(!defines.lit.empty() && !defines.unlit.empty(), "mg_forward.sh declares its stages");
    const uint32_t reads = material_scene_texture_color | material_scene_texture_depth | material_scene_texture_blurred_color;
    // Lit, unlit, the "gi" variant and the front layer ("gi_layer"), which reads the scene where the "gi" variant does.
    for(const int kind : {0, 1, 2, 3})
    {
        const bool is_lit = kind != 1;
        const bool is_layer = kind == 3;
        const bool is_gi = kind == 2 || is_layer;
        const auto& declared = is_layer ? defines.layer : is_gi ? defines.gi : is_lit ? defines.lit : defines.unlit;
        const uint32_t limit = is_gi    ? MATERIAL_GRAPH_MAX_FORWARD_GI_TEXTURES
                               : is_lit ? MATERIAL_GRAPH_MAX_FORWARD_LIT_TEXTURES
                                        : MATERIAL_GRAPH_MAX_FORWARD_UNLIT_TEXTURES;
        std::set<int> graph_stages;
        for(uint32_t i = 0; i < limit; ++i)
        {
            graph_stages.insert(get_material_graph_texture_stage(i));
        }
        const auto stages = get_forward_scene_texture_stages(is_lit, reads, is_gi);
        const std::string model = is_layer ? "front layer" : is_gi ? "lit gi" : is_lit ? "lit" : "unlit";
        // The scene reads take the graph's top stages, the ones its limit gives up for them.
        check(stages.color == get_material_graph_texture_stage(limit - 1) && stages.depth == get_material_graph_texture_stage(limit - 2) &&
                  stages.blurred_color == get_material_graph_texture_stage(limit - 3),
              "an " + model + " surface's scene reads take the top stages of its graph's textures");
        const auto declares = [&](const char* name, int stage)
        {
            const auto found = declared.find(name);
            return found != declared.end() && found->second == std::set<int>{stage};
        };
        check(declares("FORWARD_SCENE_FIRST_STAGE", stages.color) && declares("FORWARD_SCENE_SECOND_STAGE", stages.depth),
              "mg_forward.sh declares the " + model + " scene reads where get_forward_scene_texture_stages puts them");
        if(is_lit)
        {
            check(declares("FORWARD_SCENE_BLURRED_STAGE", stages.blurred_color), "and the blurred copy of a rough Refraction");
        }
        if(is_gi && !is_layer)
        {
            check(declares("FORWARD_GI_INDIRECTION_STAGE", MATERIAL_FORWARD_GI_INDIRECTION_STAGE) &&
                      declares("FORWARD_GI_SH_STAGE", MATERIAL_FORWARD_GI_SH_STAGE),
                  "mg_forward.sh reads the radiance cache where the pipeline binds it");
        }
        if(is_layer)
        {
            // pipeline::bind_forward_gi_layer binds the opaque depth at the radiance cache's indirection stage.
            check(declares("FORWARD_GI_LAYER_DEPTH_STAGE", MATERIAL_FORWARD_GI_INDIRECTION_STAGE) &&
                      declared.count("FORWARD_GI_INDIRECTION_STAGE") == 0,
                  "the front layer reads the opaque depth where the pipeline binds it");
        }
        // Every stage of the engine's own reads lies above the graph's.
        for(const auto& [name, values] : declared)
        {
            if(name.rfind("FORWARD_SCENE_", 0) == 0)
            {
                continue;
            }
            for(const int value : values)
            {
                check(graph_stages.count(value) == 0, model + " " + name + " stays clear of the graph's texture stages");
            }
        }
    }
}

void test_gi_variant()
{
    std::printf("test_gi_variant\n");
    // A lit see-through surface has the "gi" variant while its textures and scene reads leave the radiance cache's
    // two stages free; an unlit one, an opaque one and a full one have none.
    const auto make_glass = [](material_blend_mode mode, size_t textures)
    {
        auto graph = make_graph_with_output();
        set_material_graph_blend_mode(graph, mode);
        std::string sum;
        for(size_t i = 0; i < textures; ++i)
        {
            const std::string id = "map" + std::to_string(i);
            add_node(graph, id, "texture_sample");
            if(sum.empty())
            {
                sum = id + ".rgb";
                continue;
            }
            const std::string add_id = "sum" + std::to_string(i);
            add_node(graph, add_id, "add");
            link(graph, add_id, "a", sum);
            link(graph, add_id, "b", id + ".rgb");
            sum = add_id;
        }
        if(!sum.empty())
        {
            link(graph, "output", "base_color", sum);
        }
        return graph;
    };
    const auto glass = compile_material_graph(make_glass(material_blend_mode::translucent, 0));
    check(!glass.has_errors() && glass.has_gi_variant && contains(glass.shader, "FORWARD_GI") && !contains(glass.shader, "oit_gi"),
          "a lit Translucent surface has the gi variant" + describe(glass));
    auto weighed_graph = make_glass(material_blend_mode::translucent, 0);
    set_material_graph_setting(weighed_graph.nodes[size_t(find_material_graph_output(weighed_graph))], MATERIAL_ORDER_INDEPENDENT_SETTING, "on");
    const auto weighed = compile_material_graph(weighed_graph);
    check(weighed.has_gi_variant && contains(weighed.shader, "oit_gi"), "an Order Independent one has oit_gi too" + describe(weighed));
    auto unlit_graph = make_glass(material_blend_mode::translucent, 0);
    set_material_graph_setting(unlit_graph.nodes[size_t(find_material_graph_output(unlit_graph))], MATERIAL_SHADING_MODEL_SETTING, "unlit");
    check(!compile_material_graph(unlit_graph).has_gi_variant, "an unlit one takes no light, so it has none");
    check(!compile_material_graph(make_glass(material_blend_mode::opaque, 0)).has_gi_variant,
          "an opaque surface takes the GI in the G-buffer");
    const auto fits = compile_material_graph(make_glass(material_blend_mode::translucent, MATERIAL_GRAPH_MAX_FORWARD_GI_TEXTURES));
    const auto full = compile_material_graph(make_glass(material_blend_mode::translucent, MATERIAL_GRAPH_MAX_FORWARD_GI_TEXTURES + 1));
    check(fits.textures.size() == MATERIAL_GRAPH_MAX_FORWARD_GI_TEXTURES && fits.has_gi_variant && full.textures.size() > MATERIAL_GRAPH_MAX_FORWARD_GI_TEXTURES &&
              !full.has_gi_variant,
          "a surface whose textures take the GI's stages draws without the GI" + describe(full));
}

void test_gi_reflection_variants()
{
    std::printf("test_gi_reflection_variants\n");
    // GI Reflections is an opt in: a surface without it compiles nothing more.
    const auto make = [](material_blend_mode mode, bool reflections, bool order_independent)
    {
        auto graph = make_graph_with_output();
        set_material_graph_blend_mode(graph, mode);
        auto& output = graph.nodes[size_t(find_material_graph_output(graph))];
        if(reflections)
        {
            set_material_graph_setting(output, MATERIAL_GI_REFLECTIONS_SETTING, MATERIAL_SETTING_ON);
        }
        if(order_independent)
        {
            set_material_graph_setting(output, MATERIAL_ORDER_INDEPENDENT_SETTING, MATERIAL_ORDER_INDEPENDENT_ON);
        }
        return compile_material_graph(graph);
    };
    const auto plain = make(material_blend_mode::translucent, false, false);
    check(plain.has_gi_variant && !plain.has_gi_reflection_variant && !contains(plain.shader, "gi_layer") &&
              !contains(plain.shader, "gi_reflect"),
          "a see-through surface without GI Reflections has no front layer or traced reflection variant" + describe(plain));
    const auto glass = make(material_blend_mode::translucent, true, false);
    check(!glass.has_errors() && glass.has_gi_reflection_variant && contains(glass.shader, "FORWARD_GI_LAYER") &&
              contains(glass.shader, "FORWARD_GI_REFLECTIONS") && !contains(glass.shader, "oit_gi_reflect"),
          "with it a Translucent surface draws its front layer and reads the traced reflection" + describe(glass));
    const auto weighed = make(material_blend_mode::translucent, true, true);
    check(weighed.has_gi_reflection_variant && contains(weighed.shader, "oit_gi_reflect"),
          "an Order Independent one reads it in its order-independent variant too" + describe(weighed));
    check(make(material_blend_mode::premultiplied, true, false).has_gi_reflection_variant, "so does a Premultiplied one");
    check(!make(material_blend_mode::additive, true, false).has_gi_reflection_variant &&
              !make(material_blend_mode::opaque, true, false).has_gi_reflection_variant,
          "an Additive surface reflects nothing over the scene, and an opaque one traces from the G-buffer");
    check(make_material_graph_binding(glass).has_gi_reflection_variant, "the binding keeps it");
}

void test_blend_modes_and_shading_models()
{
    std::printf("test_blend_modes_and_shading_models\n");
    for(uint32_t i = 0; i < MATERIAL_BLEND_MODE_COUNT; ++i)
    {
        const auto mode = material_blend_mode(i);
        check(find_material_blend_mode(get_material_blend_mode_key(mode)) == mode, "a Blend Mode's key names it");
    }
    check(!is_material_blend_mode_forward(material_blend_mode::opaque) && !is_material_blend_mode_forward(material_blend_mode::dithered) &&
              is_material_blend_mode_forward(material_blend_mode::translucent) && is_material_blend_mode_forward(material_blend_mode::modulate),
          "Opaque and Dithered draw in the G-buffer, the others in the translucency pass");

    const std::string old_text = R"({"material_graph": {"nodes": [
        {"id": "output", "type": "surface_output", "inputs": [{"pin": "opacity_mask", "value": [0.4]}],
         "settings": [{"name": "translucent", "value": "on"}]}
    ]}})";
    material_graph old_graph;
    check(load_from_string(old_text, old_graph), "a graph with the old Translucent setting loads");
    check(get_material_graph_blend_mode(old_graph) == k_default_translucent_blend_mode &&
              find_material_graph_setting(old_graph.nodes.front(), MATERIAL_TRANSLUCENT_SETTING) == nullptr,
          "Translucent on becomes the default see-through Blend Mode, and the old setting goes");
    const std::string off_text = R"({"material_graph": {"nodes": [
        {"id": "output", "type": "surface_output", "settings": [{"name": "translucent", "value": "off"}]}
    ]}})";
    material_graph off_graph;
    check(load_from_string(off_text, off_graph) && get_material_graph_blend_mode(off_graph) == material_blend_mode::opaque &&
              off_graph.nodes.front().settings.empty(),
          "Translucent off stays Opaque");
    const std::string both_text = R"({"material_graph": {"nodes": [
        {"id": "output", "type": "surface_output", "settings": [{"name": "translucent", "value": "on"}, {"name": "blend_mode", "value": "additive"}]}
    ]}})";
    material_graph both_graph;
    check(load_from_string(both_text, both_graph) && get_material_graph_blend_mode(both_graph) == material_blend_mode::additive,
          "a Blend Mode the file names wins over the old setting");

    material_graph graph;
    ensure_material_graph_output(graph);
    const size_t output_index = size_t(find_material_graph_output(graph));
    check(is_material_output_pin_used(graph.nodes[output_index], MATERIAL_OPACITY_MASK_CLIP_PIN) &&
              is_material_output_pin_used(graph.nodes[output_index], "subsurface_color") &&
              get_material_output_pin_label(graph.nodes[output_index], "opacity_mask") == nullptr,
          "an Opaque surface reads every channel of its workflow, Opacity Mask by its name");
    set_material_graph_blend_mode(graph, material_blend_mode::translucent);
    const char* translucent_label = get_material_output_pin_label(graph.nodes[output_index], "opacity_mask");
    check(!is_material_output_pin_used(graph.nodes[output_index], MATERIAL_OPACITY_MASK_CLIP_PIN) &&
              !is_material_output_pin_used(graph.nodes[output_index], "subsurface_color") &&
              is_material_output_pin_used(graph.nodes[output_index], "base_color") && translucent_label != nullptr &&
              std::string(translucent_label) == "Opacity",
          "a Translucent surface reads Opacity Mask as its Opacity, and no clip or subsurface");
    check(is_material_output_setting_shown(graph.nodes[output_index], MATERIAL_PRESERVE_SPECULAR_SETTING) &&
              is_material_output_setting_shown(graph.nodes[output_index], MATERIAL_TAA_RESPONSE_SETTING),
          "Preserve Specular and TAA Response show on a Translucent surface");
    set_material_graph_setting(graph.nodes[output_index], MATERIAL_SHADING_MODEL_SETTING, get_material_shading_model_key(material_shading_model::unlit));
    check(!is_material_output_pin_used(graph.nodes[output_index], "base_color") &&
              !is_material_output_pin_used(graph.nodes[output_index], "roughness") &&
              is_material_output_pin_used(graph.nodes[output_index], "emissive") &&
              is_material_output_pin_used(graph.nodes[output_index], "normal") &&
              !is_material_output_setting_shown(graph.nodes[output_index], MATERIAL_PRESERVE_SPECULAR_SETTING),
          "an Unlit Translucent surface reads Emissive, Opacity and Normal (for its refraction)");
    const auto unlit = compile_material_graph(graph);
    check(unlit.shading_model == material_shading_model::unlit && unlit.blend_mode == material_blend_mode::translucent &&
              contains(unlit.shader, "#define MATERIAL_UNLIT 1") && contains(unlit.shader, "#define MATERIAL_FORWARD 1") &&
              contains(unlit.shader, "#define MATERIAL_BLEND_TRANSLUCENT 1") && !contains(unlit.shader, "s.base_color ="),
          "the shader defines Unlit and the blend, and writes no channel Unlit does not read");
    set_material_graph_blend_mode(graph, material_blend_mode::modulate);
    set_material_graph_setting(graph.nodes[output_index],
                               MATERIAL_SHADING_MODEL_SETTING,
                               get_material_shading_model_key(material_shading_model::default_lit));
    const auto modulate = compile_material_graph(graph);
    check(modulate.shading_model == material_shading_model::unlit && contains(modulate.shader, "#define MATERIAL_BLEND_MODULATE 1") &&
              !is_material_output_setting_shown(graph.nodes[output_index], MATERIAL_SHADING_MODEL_SETTING),
          "Modulate is always Unlit, and hides its Shading Model");
    set_material_graph_blend_mode(graph, material_blend_mode::opaque);
    set_material_graph_setting(graph.nodes[output_index], MATERIAL_SHADING_MODEL_SETTING, get_material_shading_model_key(material_shading_model::unlit));
    const auto opaque_unlit = compile_material_graph(graph);
    check(contains(opaque_unlit.shader, "#define MATERIAL_UNLIT 1") && !contains(opaque_unlit.shader, "MATERIAL_FORWARD") &&
              !opaque_unlit.is_translucent(),
          "an Opaque Unlit surface draws in the G-buffer");
    // Foliage lights in the G-buffer alone: drawn after the lighting, a surface lights as Default Lit.
    set_material_graph_setting(graph.nodes[output_index], MATERIAL_SHADING_MODEL_SETTING, get_material_shading_model_key(material_shading_model::foliage));
    check(find_material_shading_model("foliage") == material_shading_model::foliage &&
              std::string(get_material_shading_model_label(material_shading_model::foliage)) == "Foliage",
          "Foliage is a Shading Model by its key and label");
    const auto opaque_foliage = compile_material_graph(graph);
    check(opaque_foliage.shading_model == material_shading_model::foliage && contains(opaque_foliage.shader, "#define MATERIAL_FOLIAGE 1") &&
              !contains(opaque_foliage.shader, "MATERIAL_UNLIT") && is_material_output_pin_used(graph.nodes[output_index], "subsurface_color") &&
              is_material_output_pin_used(graph.nodes[output_index], "base_color"),
          "an Opaque Foliage surface marks the G-buffer and reads every lit channel and its subsurface");
    set_material_graph_blend_mode(graph, material_blend_mode::translucent);
    const auto translucent_foliage = compile_material_graph(graph);
    const bool warns_foliage = std::any_of(translucent_foliage.diagnostics.begin(),
                                           translucent_foliage.diagnostics.end(),
                                           [](const material_graph_diagnostic& diagnostic)
                                           {
                                               return diagnostic.severity == material_graph_severity::warning &&
                                                      diagnostic.message.find("lights as Default Lit") != std::string::npos;
                                           });
    check(translucent_foliage.shading_model == material_shading_model::default_lit && !contains(translucent_foliage.shader, "MATERIAL_FOLIAGE") &&
              warns_foliage,
          "a Translucent Foliage surface lights as Default Lit, and the compile says so");
    set_material_graph_setting(graph.nodes[output_index], MATERIAL_SHADING_MODEL_SETTING, get_material_shading_model_key(material_shading_model::unlit));
    set_material_graph_blend_mode(graph, material_blend_mode::dithered);
    const auto dithered = compile_material_graph(graph);
    check(contains(dithered.shader, "#define MATERIAL_DITHERED 1") && !contains(dithered.shader, "MATERIAL_FORWARD") && dithered.is_translucent() &&
              !dithered.is_forward(),
          "a Dithered surface dithers in the G-buffer");

    set_material_graph_blend_mode(graph, material_blend_mode::premultiplied);
    set_material_graph_setting(graph.nodes[output_index], MATERIAL_TAA_RESPONSE_SETTING, "0.8");
    graph_material mat;
    mat.set_graph(graph);
    check(mat.get_blend_mode() == material_blend_mode::premultiplied && mat.is_forward() && mat.is_translucent() && !mat.casts_shadow() &&
              mat.get_shading_model() == material_shading_model::unlit && std::abs(mat.get_taa_response() - 0.8f) < 0.0001f,
          "the material keeps its Blend Mode, Shading Model and TAA Response, and casts no shadow");

    standard_surface glass;
    glass.alpha = alpha_mode::blend;
    check(get_material_graph_blend_mode(make_standard_material_graph(glass)) == k_default_translucent_blend_mode,
          "a transparent Standard surface takes the default see-through Blend Mode");
    standard_surface unlit_surface;
    unlit_surface.unlit = true;
    const auto unlit_standard = make_standard_material_graph(unlit_surface);
    check(get_material_graph_shading_model(unlit_standard) == material_shading_model::unlit &&
              find_link(unlit_standard, "output", "emissive") == "albedo.out.rgb",
          "an unlit Standard surface shows its albedo as its Emissive");

    // Refraction and the scene reads of the translucency pass.
    material_graph bending;
    ensure_material_graph_output(bending);
    set_material_graph_blend_mode(bending, material_blend_mode::translucent);
    auto& bending_output = bending.nodes[size_t(find_material_graph_output(bending))];
    get_or_add_material_graph_input(bending_output, MATERIAL_REFRACTION_PIN, math::vec4(1.5f)).value = math::vec4(1.5f);
    get_or_add_material_graph_input(bending_output, MATERIAL_ROUGHNESS_PIN, math::vec4(0.0f)).value = math::vec4(0.0f);
    const auto refracting = compile_material_graph(bending);
    check(!refracting.has_errors() && contains(refracting.shader, "#define MATERIAL_REFRACTION 1") &&
              contains(refracting.shader, "#define MG_READS_SCENE_COLOR 1") && contains(refracting.shader, "#define MG_READS_SCENE_DEPTH 1") &&
              (refracting.scene_textures & (material_scene_texture_color | material_scene_texture_depth)) ==
                  (material_scene_texture_color | material_scene_texture_depth),
          "a Refraction off 1 reads the scene's colour and depth" + describe(refracting));
    check(get_material_graph_max_textures(material_blend_mode::translucent, material_shading_model::default_lit, refracting.scene_textures) ==
              MATERIAL_GRAPH_MAX_FORWARD_LIT_TEXTURES - 2,
          "each scene read takes a stage from the graph's textures");
    check(!contains(refracting.shader, "MATERIAL_ROUGH_REFRACTION") && (refracting.scene_textures & material_scene_texture_blurred_color) == 0,
          "smooth glass reads no blurred copy" + describe(refracting));
    {
        material_graph frosted = bending;
        auto& frosted_output = frosted.nodes[size_t(find_material_graph_output(frosted))];
        get_or_add_material_graph_input(frosted_output, MATERIAL_ROUGHNESS_PIN, math::vec4(0.0f)).value = math::vec4(0.4f);
        const auto rough = compile_material_graph(frosted);
        check(!rough.has_errors() && contains(rough.shader, "#define MATERIAL_ROUGH_REFRACTION 1") &&
                  (rough.scene_textures & material_scene_texture_blurred_color) != 0 &&
                  get_material_graph_max_textures(material_blend_mode::translucent, material_shading_model::default_lit, rough.scene_textures) ==
                      MATERIAL_GRAPH_MAX_FORWARD_LIT_TEXTURES - 3,
              "rough glass reads the blurred copy too, on a stage of its own" + describe(rough));
        set_material_graph_setting(frosted_output, MATERIAL_SHADING_MODEL_SETTING, "unlit");
        check(!contains(compile_material_graph(frosted).shader, "MATERIAL_ROUGH_REFRACTION"), "an unlit surface has no roughness to blur by");
    }
    {
        material_graph weighed = bending;
        set_material_graph_setting(weighed.nodes[size_t(find_material_graph_output(weighed))], MATERIAL_ORDER_INDEPENDENT_SETTING, "on");
        const auto oit = compile_material_graph(weighed);
        check(!oit.has_errors() && oit.order_independent && !contains(oit.shader, "MATERIAL_REFRACTION") && oit.scene_textures == 0,
              "an Order Independent surface does not refract, so it reads nothing of the scene" + describe(oit));
    }
    set_material_graph_blend_mode(bending, material_blend_mode::additive);
    check(!contains(compile_material_graph(bending).shader, "MATERIAL_REFRACTION"), "an Additive surface does not refract");
    const auto lit_stages = get_forward_scene_texture_stages(true, material_scene_texture_color | material_scene_texture_depth);
    const auto depth_stage = get_forward_scene_texture_stages(false, material_scene_texture_depth);
    check(lit_stages.color == 6 && lit_stages.depth == 5 && lit_stages.blurred_color == 4 && depth_stage.depth == 13,
          "the scene reads take the stages below the engine's, as mg_forward.sh declares them");

    material_graph reads_scene;
    ensure_material_graph_output(reads_scene);
    add_node(reads_scene, "behind", "scene_texture");
    set_material_graph_setting(reads_scene.nodes.back(), MATERIAL_SCENE_TEXTURE_SOURCE_SETTING, "scene_color");
    link(reads_scene, "output", "emissive", "behind");
    check(has_diagnostic(compile_material_graph(reads_scene), material_graph_severity::error, "behind"),
          "an Opaque surface cannot read the scene's colour");
    set_material_graph_blend_mode(reads_scene, material_blend_mode::translucent);
    const auto through = compile_material_graph(reads_scene);
    check(!through.has_errors() && (through.scene_textures & material_scene_texture_color) != 0,
          "a Translucent surface reads it" + describe(through));
    material_graph soft;
    ensure_material_graph_output(soft);
    set_material_graph_blend_mode(soft, material_blend_mode::translucent);
    add_node(soft, "edge", MATERIAL_DEPTH_FADE_TYPE);
    link(soft, "output", "opacity_mask", "edge");
    const auto soft_result = compile_material_graph(soft);
    check(!soft_result.has_errors() && (soft_result.scene_textures & material_scene_texture_depth) != 0 &&
              contains(soft_result.shader, "#define MG_READS_SCENE_DEPTH 1"),
          "Depth Fade reads the scene's depth" + describe(soft_result));
}

/// The renderers a graph shader must compile for: the desktop's, and the web's, which deploys cook.
auto get_tested_renderers() -> std::set<std::string>
{
    std::set<std::string> renderers = get_shaderc_renderer_extensions();
    renderers.insert(gfx::get_renderer_filename_extension(bgfx::RendererType::WebGPU));
    renderers.insert(gfx::get_renderer_filename_extension(bgfx::RendererType::OpenGLES));
    return renderers;
}

auto read_text(const fs::path& file) -> std::string
{
    std::ifstream in(file, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

/// Whether @p a and @p b bind the same parameters at the same registers and the same textures at the same stages.
auto has_same_parameters_and_textures(const material_graph_binding& a, const material_graph_binding& b) -> bool
{
    const auto same_parameter = [](const material_graph_parameter& x, const material_graph_parameter& y)
    {
        return x.name == y.name && x.type == y.type && x.register_index == y.register_index && x.component == y.component;
    };
    const auto same_texture = [](const material_graph_texture& x, const material_graph_texture& y)
    {
        return x.name == y.name && x.sampler == y.sampler && x.stage == y.stage;
    };
    return a.parameter_registers == b.parameter_registers &&
           std::equal(a.parameters.begin(), a.parameters.end(), b.parameters.begin(), b.parameters.end(), same_parameter) &&
           std::equal(a.textures.begin(), a.textures.end(), b.textures.begin(), b.textures.end(), same_texture);
}

/// The path tracer's hit records: mg_path_hit.sh's layout, stage and uniform are material_graph_path_hit's.
void test_path_hit_record_layout()
{
    std::printf("test_path_hit_record_layout\n");
    const std::string text = read_text(fs::resolve_protocol("engine:/data/shaders/material_graph/mg_path_hit.sh"));
    check(contains(text, "#define MG_PATH_HIT_WORDS " + std::to_string(material_graph_path_hit::record_words) + "u") &&
              contains(text, "#define MG_PATH_HIT_TARGET_WIDTH " + std::to_string(material_graph_path_hit::target_width) + "u") &&
              contains(text, "#define MG_PATH_HIT_STAGE " + std::to_string(material_graph_path_hit::records_stage)),
          "the hit records' words, target width and stage are the same in mg_path_hit.sh and material_graph_path_hit");
    check(contains(text, std::string("uniform vec4 ") + material_graph_path_hit::uniform_name + ";") &&
              contains(text, "(_slot) * " + std::to_string(material_graph_path_hit::range_words) + "u)"),
          "the records' uniform and the words of a slot's range are the same in mg_path_hit.sh and material_graph_path_hit");
}

void write_text(const fs::path& file, const std::string& text)
{
    fs::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out << text;
}

/**
 * @brief A graph with one node of every type, each read by a chain of Adds that ends in the emissive channel. Each
 * node type with a dynamic input is there twice: with nothing linked (its float form) and with a Vector 3 linked
 * into its first input.
 */
auto make_graph_of_every_node(material_domain domain = material_domain::surface) -> material_graph
{
    auto graph = make_graph_with_output();
    set_material_graph_domain(graph, domain);
    add_node(graph, "position", "world_position");
    std::string previous = "position";
    const auto add_read = [&](const std::string& id)
    {
        const std::string sum = make_unique_material_graph_node_id(graph, "sum_" + id);
        add_node(graph, sum, "add");
        link(graph, sum, "a", previous);
        link(graph, sum, "b", id);
        previous = sum;
    };
    // A domain whose main reads textures of its own leaves the graph fewer: the texture nodes past its limit stay out.
    uint32_t textures = 0;
    for(const auto& def : get_material_node_library())
    {
        // Functions have tests of their own: a call needs a function.
        const bool is_function_node = def.code == material_node_code::function_input || def.code == material_node_code::function_output ||
                                      def.code == material_node_code::function_call;
        // The scene reads of a surface work in the translucency pass alone; the forward graphs test them.
        const bool is_surface_scene_read = domain == material_domain::surface &&
                                           (def.type == MATERIAL_SCENE_TEXTURE_TYPE || def.type == MATERIAL_DEPTH_FADE_TYPE);
        if(def.code == material_node_code::surface_output || is_function_node || !is_material_node_in_domain(def, domain) ||
           is_surface_scene_read)
        {
            continue;
        }
        if(is_material_texture_node(def) && ++textures > get_material_graph_max_textures(domain))
        {
            continue;
        }
        const std::string id = make_unique_material_graph_node_id(graph, def.type);
        auto& node = add_node(graph, id, def.type);
        // A usage reads the declaration the library lists before it.
        if(def.code == material_node_code::named_reroute)
        {
            set_material_graph_setting(node, "name", "named_reroute_declaration");
        }
        // A Discard node has no output to read: it acts as it is. A texture or a surface is read through a node
        // taking it: a sample, Break Material Attributes.
        if(!def.outputs.empty())
        {
            const auto output_type = def.outputs.front().type;
            const char* consumer_type = output_type == material_value_type::texture2d      ? "texture_sample"
                                        : output_type == material_value_type::texture_cube ? "sample_cubemap"
                                        : output_type == material_value_type::attributes   ? "break_material_attributes"
                                                                                           : nullptr;
            if(consumer_type == nullptr)
            {
                add_read(id);
            }
            else
            {
                const std::string consumer = make_unique_material_graph_node_id(graph, id + "_reader");
                add_node(graph, consumer, consumer_type);
                link(graph, consumer, output_type == material_value_type::attributes ? "attributes" : MATERIAL_TEXTURE_PIN, id);
                add_read(consumer);
            }
        }
        const auto first_dynamic = std::find_if(def.inputs.begin(),
                                                def.inputs.end(),
                                                [](const material_pin_def& pin)
                                                {
                                                    return pin.type == material_value_type::dynamic && !pin.is_hidden;
                                                });
        // A Custom node's default code reads a float.
        if(first_dynamic == def.inputs.end() || def.code == material_node_code::custom)
        {
            continue;
        }
        const std::string vector_id = make_unique_material_graph_node_id(graph, def.type + "_vector");
        add_node(graph, vector_id, def.type);
        link(graph, vector_id, first_dynamic->name, "position");
        add_read(vector_id);
    }
    if(domain == material_domain::post_process)
    {
        link(graph, "output", MATERIAL_COLOR_PIN, previous);
        return graph;
    }
    link(graph, "output", "emissive", previous);
    link(graph, "output", "normal", "normal_map");
    return graph;
}

auto make_summed_graph(const std::string& type, const std::string& output, uint32_t count, const std::string& prefix) -> material_graph;

/// The "<type> <name>" varyings a shader section declares, defaults dropped and an interpolation qualifier kept with
/// the type ("flat vec4"): of @p text between the line @p first and the line @p last.
auto read_varyings(const std::string& text, const std::string& first, const std::string& last) -> std::map<std::string, std::string>
{
    std::map<std::string, std::string> varyings;
    std::istringstream lines(text);
    std::string line;
    bool is_inside = false;
    while(std::getline(lines, line))
    {
        if(!line.empty() && line.back() == '\r')
        {
            line.pop_back();
        }
        if(line == first)
        {
            is_inside = true;
            continue;
        }
        if(is_inside && line == last)
        {
            break;
        }
        std::istringstream words(line);
        std::string type;
        std::string name;
        // An interpolation qualifier belongs to the type: "flat vec4".
        if(is_inside && (words >> type) && type == "flat")
        {
            std::string qualified;
            words >> qualified;
            type += " " + qualified;
        }
        if(is_inside && (words >> name) && name.rfind("v_", 0) == 0)
        {
            varyings[name] = type;
        }
    }
    return varyings;
}

/// A surface for particles: the particle's colour times a texture read at its sheet frame and the frame after it,
/// mixed by the frame blend, dissolving by the erosion and the custom data, its random number in the roughness.
auto make_particle_graph(material_blend_mode mode, material_shading_model model) -> material_graph
{
    auto graph = make_graph_with_output();
    set_material_graph_blend_mode(graph, mode);
    auto& output = graph.nodes[size_t(find_material_graph_output(graph))];
    set_material_graph_setting(output, MATERIAL_SHADING_MODEL_SETTING, get_material_shading_model_key(model));
    set_material_graph_particle_use(graph, true);
    add_node(graph, "frames", "particle_sub_uv");
    add_node(graph, "sheet", "texture_sample");
    link(graph, "sheet", "uv", "frames.uv");
    add_node(graph, "next_sheet", "texture_sample");
    link(graph, "next_sheet", "uv", "frames.next_uv");
    add_node(graph, "blend", "particle_frame_blend");
    add_node(graph, "flipbook", "lerp");
    link(graph, "flipbook", "a", "sheet.rgba");
    link(graph, "flipbook", "b", "next_sheet.rgba");
    link(graph, "flipbook", "alpha", "blend");
    add_node(graph, "tint", "vertex_color");
    add_node(graph, "tinted", "multiply");
    link(graph, "tinted", "a", "flipbook");
    link(graph, "tinted", "b", "tint.rgba");
    add_node(graph, "erosion", "particle_erosion");
    add_node(graph, "custom", "particle_custom_data");
    add_node(graph, "dissolve", "add");
    link(graph, "dissolve", "a", "erosion");
    link(graph, "dissolve", "b", "custom.x");
    add_node(graph, "eroded", "subtract");
    link(graph, "eroded", "a", "tinted.out.a");
    link(graph, "eroded", "b", "dissolve");
    add_node(graph, "particle", "particle_data");
    add_node(graph, "glow", "multiply");
    link(graph, "glow", "a", "tinted.out.rgb");
    link(graph, "glow", "b", "particle.life");
    link(graph, "output", "emissive", "glow");
    link(graph, "output", "opacity_mask", "eroded");
    if(model != material_shading_model::unlit)
    {
        link(graph, "output", "base_color", "tinted.out.rgb");
        link(graph, "output", "roughness", "particle.random");
        link(graph, "output", "metallic", "particle.speed");
    }
    return graph;
}

/// A lit particle surface that says nothing of how it reflects light: the particle's colour as its Base Color.
auto make_matte_particle_graph() -> material_graph
{
    auto graph = make_graph_with_output();
    set_material_graph_blend_mode(graph, material_blend_mode::translucent);
    set_material_graph_particle_use(graph, true);
    add_node(graph, "tint", "vertex_color");
    link(graph, "output", "base_color", "tint.rgba");
    link(graph, "output", "opacity_mask", "tint.a");
    return graph;
}

/// The texture stages the samplers of shader file @p key are declared at: SAMPLER2D(name, 12) and its kin with a
/// number for the stage.
auto read_sampler_stages(const std::string& key) -> std::set<uint8_t>
{
    std::set<uint8_t> stages;
    const std::string text = read_text(fs::resolve_protocol(key));
    const std::string marker = "SAMPLER";
    for(size_t at = text.find(marker); at != std::string::npos; at = text.find(marker, at + 1))
    {
        // A declaration starts its line.
        if(at > 0 && text[at - 1] != '\n')
        {
            continue;
        }
        const size_t comma = text.find(',', at);
        const size_t close = text.find(')', at);
        if(comma == std::string::npos || close == std::string::npos || comma > close)
        {
            continue;
        }
        const std::string stage = text.substr(comma + 1, close - comma - 1);
        const size_t first = stage.find_first_not_of(' ');
        if(first != std::string::npos && stage.find_first_not_of("0123456789", first) == std::string::npos)
        {
            stages.insert(uint8_t(std::stoi(stage.substr(first))));
        }
    }
    return stages;
}

/// The varyings of @p read that @p written does not write with the same type, as " type name" each; with
/// @p flat_too false the flat ones (an instance's values) are left out.
auto get_unwritten_varyings(const std::map<std::string, std::string>& read,
                            const std::map<std::string, std::string>& written,
                            bool flat_too = true) -> std::string
{
    std::string unwritten;
    for(const auto& [name, type] : read)
    {
        if(!flat_too && type.rfind("flat ", 0) == 0)
        {
            continue;
        }
        const auto found = written.find(name);
        if(found == written.end() || found->second != type)
        {
            unwritten += " " + type + " " + name;
        }
    }
    return unwritten;
}

void test_mesh_varyings()
{
    // A surface's pixels read what every vertex shader drawing a mesh writes, by name, type and interpolation: the
    // engine's mesh shader and the graph's own when it moves its vertices, and the terrain's, which draws no instance
    // values (gpu_program refuses a pair that differs). The stand-in surface reads what the mesh shader writes.
    auto graph = make_graph_with_output();
    set_value(graph, "output", "world_position_offset", math::vec4(0.0f, 0.1f, 0.0f, 0.0f));
    const auto surface = compile_material_graph(graph);
    require(!surface.has_errors() && surface.uses_world_position_offset, "a surface moving its vertices compiles" + describe(surface));
    const auto shaders = std::string("engine:/data/shaders/");
    const auto read = read_varyings(surface.shader, "[inputs]", "[code]");
    const auto stand_in = read_varyings(read_text(fs::resolve_protocol(shaders + "deferred_geom/fs_deferred_geom.eshader")), "[inputs]", "[code]");
    const auto mesh = read_varyings(read_text(fs::resolve_protocol(shaders + "deferred_geom/vs_deferred_geom.eshader")), "[outputs]", "[code]");
    const auto terrain = read_varyings(read_text(fs::resolve_protocol(shaders + "terrain/vs_terrain.eshader")), "[outputs]", "[code]");
    const auto own = read_varyings(surface.vertex_shader, "[outputs]", "[code]");
    const auto unwritten = get_unwritten_varyings(read, mesh) + get_unwritten_varyings(read, own) +
                           get_unwritten_varyings(read, terrain, false) + get_unwritten_varyings(stand_in, mesh);
    check(read.count("v_material0") == 1 && read.at("v_material0") == "flat vec4" && unwritten.empty() && read.size() == mesh.size() &&
              stand_in.size() == mesh.size(),
          "a surface and the stand-in read exactly what the mesh, terrain and graph vertex shaders write:" + unwritten);
    const auto lod = read.find("v_lod_params");
    check(lod != read.end() && lod->second == "vec4" && read.count("v_pos") == 0,
          "v_lod_params carries the share of the light a plant's base gets as its z and the share of the ambient light its "
          "canopy lets through as its w, and no unread clip position is read");
}

/// Emitters batch by what their materials bind: two materials of one code and the same values draw together, and any
/// difference of code, value or texture keeps them apart. A shader is told apart by its code, since the loader's
/// shader handles carry no uid.
void test_particle_draw_identity()
{
    std::printf("test_particle_draw_identity\n");
    const auto make = [](const particle_surface& surface, const char* code_hash)
    {
        auto mat = make_particle_material(surface);
        mat->set_shader_hash(code_hash);
        return mat;
    };
    const particle_surface additive{material_blend_mode::additive, false, false};
    const particle_surface additive_mask{material_blend_mode::additive, true, false};
    const auto a = make(additive, "code-a");
    const auto same = make(additive, "code-a");
    const auto other_code = make(additive_mask, "code-b");
    check(a->get_parameter_registers() == other_code->get_parameter_registers() &&
              a->get_textures().size() == other_code->get_textures().size(),
          "two Standard particle materials differ in their code alone: no parameter, one texture");
    check(a->binds_same_draw(*same) && a->get_draw_hash() == same->get_draw_hash(),
          "two materials of one code and the same values bind the same draw");
    check(!a->binds_same_draw(*other_code) && a->get_draw_hash() != other_code->get_draw_hash(),
          "materials of different code never share a draw, whatever else they bind alike");
    const auto textured = make(additive, "code-a");
    asset_handle<gfx::texture> texture;
    texture.set_internal_ids(generate_uuid("particle draw identity"), "app:/data/draw_identity.png");
    check(textured->set_texture(PARTICLE_TEXTURE_NAME, texture), "the Standard particle material has a Texture to set");
    check(a->get_draw_hash() != textured->get_draw_hash(), "another texture is another draw, which the sort keeps apart");
    const auto textured_twin = make(additive, "code-a");
    textured_twin->set_texture(PARTICLE_TEXTURE_NAME, texture);
    check(textured->binds_same_draw(*textured_twin) && textured->get_draw_hash() == textured_twin->get_draw_hash(),
          "the same texture on the same code is the same draw");
    const auto no_code = make(additive, "");
    const auto no_code_twin = make(additive, "");
    check(no_code->binds_same_draw(*no_code_twin) && !no_code->binds_same_draw(*a),
          "materials without a code hash are told apart by their loaded shader, and from the ones with one");
}

/// Particle Use: a surface of the translucency pass also compiled for particle emitters. The setting needs a Blend
/// Mode of that pass; the shader gets the particle variants, the inputs vs_particle.eshader's graph variants write and
/// its textures at the stages a particle draw leaves, fewer than a mesh's; the notes say what a particle leaves out.
void test_particle_use()
{
    std::printf("test_particle_use\n");
    auto opaque = make_graph_with_output();
    check(!is_material_graph_particle_use(opaque) && set_material_graph_particle_use(opaque, true) &&
              !set_material_graph_particle_use(opaque, true),
          "Particle Use is off by default, and setting it says whether it changed");
    const auto& opaque_output = opaque.nodes[size_t(find_material_graph_output(opaque))];
    const auto refused = compile_material_graph(opaque);
    check(!is_material_graph_particle_use(opaque) && !refused.particle_use && !refused.has_errors() &&
              !contains(refused.shader, "MATERIAL_PARTICLE") && !is_material_output_setting_shown(opaque_output, MATERIAL_PARTICLE_USE_SETTING),
          "an Opaque surface hides the setting and is not compiled for particles, whatever the setting holds");
    for(const auto mode : {material_blend_mode::translucent,
                           material_blend_mode::premultiplied,
                           material_blend_mode::additive,
                           material_blend_mode::modulate})
    {
        auto graph = opaque;
        set_material_graph_blend_mode(graph, mode);
        const auto result = compile_material_graph(graph);
        check(is_material_graph_particle_use(graph) && result.particle_use && !result.has_errors() &&
                  is_material_output_setting_shown(graph.nodes[size_t(find_material_graph_output(graph))], MATERIAL_PARTICLE_USE_SETTING),
              std::string("a ") + get_material_blend_mode_label(mode) + " surface compiles for particles" + describe(result));
    }

    const auto lit_graph = make_particle_graph(material_blend_mode::translucent, material_shading_model::default_lit);
    const auto lit = compile_material_graph(lit_graph);
    check(!lit.has_errors() && lit.particle_use && lit.reads_vertex_color, "a lit particle surface compiles" + describe(lit));
    check(contains(lit.shader, "\nparticle            MATERIAL_PARTICLE\n") && !contains(lit.shader, "particle_velocity") &&
              contains(lit.shader, "\nparticle_unlit      MATERIAL_PARTICLE PARTICLE_UNLIT\n") && contains(lit.shader, "\ndefault\n"),
          "its shader has the particle variant beside the mesh's, one for an emitter whose Lighting is Unlit, and no velocity one");
    check(contains(lit.shader, "#if MATERIAL_PARTICLE\n#include \"material_graph/mg_particle.sh\"\n#else\n#include \"material_graph/mg_forward.sh\"\n#endif") &&
              contains(lit.shader, "#if MATERIAL_PARTICLE\n#include \"material_graph/fs_material_graph_particle.sh\"\n#else\n"),
          "the particle variant reads the particle header and main, the others the translucency pass's");
    check(contains(lit.shader, "i.particle_sheet_uv") && contains(lit.shader, "i.particle_custom.z") && contains(lit.shader, "i.particle_custom.w") &&
              contains(lit.shader, "i.particle_custom.xy") && contains(lit.shader, "i.particle_data"),
          "the particle nodes read the particle's inputs");
    check(!contains(lit.shader, "MATERIAL_NORMAL_LINKED") &&
              !has_diagnostic(lit, material_graph_severity::info, "output", MATERIAL_PARTICLE_USE_SETTING),
          "a graph that leaves Normal alone shades as a sphere, and one reading Vertex Color has no note");
    check(contains(lit.shader, "#define MATERIAL_PARTICLE_SPECULAR 1"),
          "a lit particle whose Roughness and Metallic are linked shows the sun's highlight");
    {
        const auto matte_graph = make_matte_particle_graph();
        const auto matte = compile_material_graph(matte_graph);
        check(!matte.has_errors() && matte.particle_use && !contains(matte.shader, "#define MATERIAL_PARTICLE_SPECULAR"),
              "a graph that leaves Roughness and Metallic alone is matte" + describe(matte));
        auto glossy = matte_graph;
        set_value(glossy, "output", MATERIAL_ROUGHNESS_PIN, math::vec4(0.2f, 0.0f, 0.0f, 0.0f));
        const auto with_roughness = compile_material_graph(glossy);
        check(!with_roughness.has_errors() && contains(with_roughness.shader, "#define MATERIAL_PARTICLE_SPECULAR 1"),
              "a Roughness of its own gives a lit particle the sun's highlight" + describe(with_roughness));
        auto metal = matte_graph;
        add_node(metal, "metalness", "constant");
        link(metal, "output", MATERIAL_METALLIC_PIN, "metalness");
        const auto with_metallic = compile_material_graph(metal);
        check(!with_metallic.has_errors() && contains(with_metallic.shader, "#define MATERIAL_PARTICLE_SPECULAR 1"),
              "and so does a linked Metallic" + describe(with_metallic));
        auto unlit_glossy = glossy;
        set_material_graph_setting(unlit_glossy.nodes[size_t(find_material_graph_output(unlit_glossy))],
                                   MATERIAL_SHADING_MODEL_SETTING,
                                   get_material_shading_model_key(material_shading_model::unlit));
        const auto unlit_result = compile_material_graph(unlit_glossy);
        check(!contains(unlit_result.shader, "#define MATERIAL_PARTICLE_SPECULAR"), "an unlit particle has no highlight to show");
        // Only the workflow's own inputs count: a Glossiness left from the other workflow is not read.
        auto stale = matte_graph;
        set_value(stale, "output", MATERIAL_GLOSSINESS_PIN, math::vec4(0.9f, 0.0f, 0.0f, 0.0f));
        check(!contains(compile_material_graph(stale).shader, "#define MATERIAL_PARTICLE_SPECULAR"),
              "the other workflow's Glossiness asks for no highlight");
        auto polished = stale;
        set_material_graph_setting(polished.nodes[size_t(find_material_graph_output(polished))],
                                   MATERIAL_WORKFLOW_SETTING,
                                   MATERIAL_WORKFLOW_SPECULAR);
        check(contains(compile_material_graph(polished).shader, "#define MATERIAL_PARTICLE_SPECULAR 1"),
              "in the specular workflow that Glossiness does");
        auto stale_roughness = glossy;
        set_material_graph_setting(stale_roughness.nodes[size_t(find_material_graph_output(stale_roughness))],
                                   MATERIAL_WORKFLOW_SETTING,
                                   MATERIAL_WORKFLOW_SPECULAR);
        check(!contains(compile_material_graph(stale_roughness).shader, "#define MATERIAL_PARTICLE_SPECULAR"),
              "and the metallic workflow's Roughness does not there");
        // Material Attributes ask for it when the attributes they carry set one of the inputs.
        auto plain_attributes = make_graph_with_output();
        set_material_graph_blend_mode(plain_attributes, material_blend_mode::translucent);
        set_material_graph_particle_use(plain_attributes, true);
        add_node(plain_attributes, "surface", "make_material_attributes");
        link(plain_attributes, "output", MATERIAL_ATTRIBUTES_PIN, "surface");
        const auto with_plain_attributes = compile_material_graph(plain_attributes);
        check(!with_plain_attributes.has_errors() && !contains(with_plain_attributes.shader, "#define MATERIAL_PARTICLE_SPECULAR"),
              "attributes that leave Roughness and Metallic alone are matte" + describe(with_plain_attributes));
        auto glossy_attributes = plain_attributes;
        set_value(glossy_attributes, "surface", MATERIAL_ROUGHNESS_PIN, math::vec4(0.2f, 0.0f, 0.0f, 0.0f));
        check(contains(compile_material_graph(glossy_attributes).shader, "#define MATERIAL_PARTICLE_SPECULAR 1"),
              "attributes with a Roughness of their own are not");
    }
    {
        // Flipbook Motion feeds a Flipbook Sample the two frames' coordinates, the particle's by default.
        auto flowing = make_matte_particle_graph();
        add_node(flowing, "flow", "flipbook_motion");
        add_node(flowing, "sheet", "flipbook_sample");
        link(flowing, "sheet", "uv", "flow.uv");
        link(flowing, "sheet", "next_uv", "flow.next_uv");
        link(flowing, "output", "emissive", "sheet.rgb");
        const auto with_flow = compile_material_graph(flowing);
        check(!with_flow.has_errors() &&
                  contains(with_flow.shader, "mg_flipbook_motion(i.particle_sheet_uv.xy, i.particle_sheet_uv.zw, i.particle_custom.z, ") &&
                  contains(with_flow.shader, "mg_flipbook("),
              "Flipbook Motion warps the particle's two frames for a Flipbook Sample" + describe(with_flow));
    }
    {
        auto bumped = lit_graph;
        add_node(bumped, "bump", "normal_map");
        link(bumped, "output", "normal", "bump");
        const auto with_normal = compile_material_graph(bumped);
        check(!with_normal.has_errors() && contains(with_normal.shader, "#define MATERIAL_NORMAL_LINKED 1"),
              "a linked Normal is the particle's normal" + describe(with_normal));
    }
    {
        auto moving = lit_graph;
        set_material_graph_setting(moving.nodes[size_t(find_material_graph_output(moving))], MATERIAL_WRITE_VELOCITY_SETTING, MATERIAL_SETTING_ON);
        const auto with_velocity = compile_material_graph(moving);
        check(with_velocity.writes_velocity && contains(with_velocity.shader, "\nparticle_velocity   MATERIAL_PARTICLE PARTICLE_VELOCITY\n"),
              "Write Velocity adds the particle velocity variant" + describe(with_velocity));
    }

    // The fragment inputs are what vs_particle.eshader's graph variants write, by name and type.
    const auto vertex_text = read_text(fs::resolve_protocol("engine:/data/shaders/particles/vs_particle.eshader"));
    const auto written = read_varyings(vertex_text, "[outputs]", "[code]");
    const auto read_by_lit = read_varyings(lit.shader, "#if MATERIAL_PARTICLE", "#else");
    const auto unlit_graph = make_particle_graph(material_blend_mode::additive, material_shading_model::unlit);
    const auto unlit = compile_material_graph(unlit_graph);
    const auto read_by_unlit = read_varyings(unlit.shader, "#if MATERIAL_PARTICLE", "#else");
    const auto is_written = [&](const std::map<std::string, std::string>& read)
    {
        return std::all_of(read.begin(),
                           read.end(),
                           [&](const auto& varying)
                           {
                               const auto found = written.find(varying.first);
                               return found != written.end() && found->second == varying.second;
                           });
    };
    check(read_by_lit.size() == 17 && read_by_unlit.size() == 13 && is_written(read_by_lit) && is_written(read_by_unlit) &&
              read_by_lit.count("v_light_sun") == 1 && read_by_unlit.count("v_light_sun") == 0,
          "the particle variants read the varyings vs_particle.eshader writes; a lit surface alone reads the light");
    // A program is refused when its two shader files give one varying name two types, in any variant of either
    // (gpu_program::find_refusal): the mesh variants' varyings of a graph that reads every vertex output count too.
    auto every_output = make_graph_of_every_node();
    set_material_graph_blend_mode(every_output, material_blend_mode::translucent);
    set_material_graph_particle_use(every_output, true);
    const auto read_by_every_variant = read_varyings(compile_material_graph(every_output).shader, "[inputs]", "[code]");
    std::string clashing;
    for(const auto& [name, type] : read_by_every_variant)
    {
        const auto found = written.find(name);
        if(found != written.end() && found->second != type)
        {
            clashing += " " + name;
        }
    }
    check(clashing.empty() && read_by_every_variant.count("v_texcoord0") == 1 && read_by_every_variant.count("v_color0") == 1,
          "no varying of a particle surface's mesh variants has another type in vs_particle.eshader:" + clashing);

    // Textures: the stages a particle draw leaves, fewer for a lit surface, one fewer with a read of the scene's colour.
    check(get_material_graph_particle_max_textures(material_shading_model::default_lit) == MATERIAL_GRAPH_MAX_PARTICLE_LIT_TEXTURES &&
              get_material_graph_particle_max_textures(material_shading_model::unlit) == MATERIAL_GRAPH_MAX_PARTICLE_UNLIT_TEXTURES &&
              get_material_graph_particle_max_textures(material_shading_model::default_lit, material_scene_texture_color) ==
                  MATERIAL_GRAPH_MAX_PARTICLE_LIT_TEXTURES - 1 &&
              get_material_graph_particle_max_textures(material_shading_model::unlit, material_scene_texture_depth) ==
                  MATERIAL_GRAPH_MAX_PARTICLE_UNLIT_TEXTURES,
          "a read of the scene's colour takes a texture's stage, a read of its depth none");
    // What every particle draw binds, read from where it is declared: the particle data's stages, and the samplers of
    // the particle shaders (the noise, the sky's SH and the view's depth; a lit draw's cascades, an unlit one's fog
    // column).
    const std::set<uint8_t> data_stages = {ps_soa::gpu_records_stage,
                                           ps_soa::gpu_static_stage,
                                           ps_soa::gpu_dynamic_stage,
                                           ps_soa::gpu_luts_stage,
                                           ps_soa::gpu_sorted_stage};
    const auto common_stages = read_sampler_stages("engine:/data/shaders/particles/particle_common.sh");
    const auto shading_stages = read_sampler_stages("engine:/data/shaders/particles/particle_shading.sh");
    const auto lighting_stages = read_sampler_stages("engine:/data/shaders/particles/particle_lighting.sh");
    check(common_stages.count(ps_soa::gpu_noise_stage) == 1 && shading_stages.count(ps_soa::gpu_scene_depth_stage) == 1 &&
              shading_stages.size() == 3 && lighting_stages.size() == 5,
          "the particle shaders declare the noise, the view's depth, the sky's SH, a fog column and four cascades");
    for(const bool is_lit : {true, false})
    {
        const auto model = is_lit ? material_shading_model::default_lit : material_shading_model::unlit;
        const uint32_t limit = get_material_graph_particle_max_textures(model);
        // An unlit draw holds the fog's column where a lit one holds the first cascade.
        std::set<uint8_t> engine_stages = data_stages;
        engine_stages.insert(common_stages.begin(), common_stages.end());
        engine_stages.insert(shading_stages.begin(), shading_stages.end());
        if(is_lit)
        {
            engine_stages.insert(lighting_stages.begin(), lighting_stages.end());
        }
        std::set<uint8_t> stages;
        bool is_clear = true;
        for(uint32_t i = 0; i < limit; ++i)
        {
            const uint8_t stage = get_material_graph_particle_texture_stage(i);
            stages.insert(stage);
            is_clear = is_clear && engine_stages.count(stage) == 0 && stage < 16;
        }
        check(is_clear && stages.size() == limit && get_material_graph_particle_scene_color_stage(model) == get_material_graph_particle_texture_stage(limit - 1),
              std::string(is_lit ? "a lit" : "an unlit") +
                  " particle surface's textures take distinct stages clear of the particle draw's own, the scene's colour the last");
        auto many = make_summed_graph("texture_sample", "rgb", limit + 1, "tex_");
        set_material_graph_blend_mode(many, material_blend_mode::translucent);
        set_material_graph_setting(many.nodes[size_t(find_material_graph_output(many))],
                                   MATERIAL_SHADING_MODEL_SETTING,
                                   get_material_shading_model_key(model));
        link(many, "output", "emissive", find_link(many, "output", "base_color"));
        set_material_graph_particle_use(many, true);
        const auto crowded = compile_material_graph(many);
        check(crowded.textures.size() == limit && has_diagnostic(crowded, material_graph_severity::error, "tex_" + std::to_string(limit)),
              "the texture past the particle limit is an error" + describe(crowded));
        bool is_declared = true;
        for(uint32_t i = 0; i < limit; ++i)
        {
            const std::string sampler = get_material_graph_sampler_name(i);
            const std::string node = "); // " + crowded.textures[i].node_id + "\n";
            is_declared = is_declared && contains(crowded.shader,
                                                  "#if MATERIAL_PARTICLE\nSAMPLER2D(" + sampler + ", " +
                                                      std::to_string(get_material_graph_particle_texture_stage(i)) + node + "#else\nSAMPLER2D(" +
                                                      sampler + ", " + std::to_string(crowded.textures[i].stage) + node + "#endif");
        }
        check(is_declared, "each sampler is declared at its particle stage in the particle variants and at its own in the others");
        set_material_graph_particle_use(many, false);
        check(compile_material_graph(many).textures.size() == limit + 1, "without Particle Use the surface keeps the translucency pass's limit");
    }
    const auto header = read_text(fs::resolve_protocol("engine:/data/shaders/material_graph/mg_particle.sh"));
    check(contains(header,
                   "#if MATERIAL_UNLIT\n#define PARTICLE_SCENE_COLOR_STAGE " +
                       std::to_string(get_material_graph_particle_scene_color_stage(material_shading_model::unlit)) +
                       "\n#else\n#define PARTICLE_SCENE_COLOR_STAGE " +
                       std::to_string(get_material_graph_particle_scene_color_stage(material_shading_model::default_lit)) + "\n#endif") ||
              contains(header,
                       "#if MATERIAL_UNLIT\r\n#define PARTICLE_SCENE_COLOR_STAGE " +
                           std::to_string(get_material_graph_particle_scene_color_stage(material_shading_model::unlit)) +
                           "\r\n#else\r\n#define PARTICLE_SCENE_COLOR_STAGE " +
                           std::to_string(get_material_graph_particle_scene_color_stage(material_shading_model::default_lit)) + "\r\n#endif"),
          "mg_particle.sh reads the scene's colour where get_material_graph_particle_scene_color_stage puts it");

    // A lit particle draw that takes the GI's light holds the radiance cache's two buffers where the third and fourth
    // texture and the copy of the lit scene would sit: below the eight buffer bindings every device has, clear of what
    // the draw holds anyway, and a material that needs those stages keeps the sky's light.
    std::string lighting_header = read_text(fs::resolve_protocol("engine:/data/shaders/particles/particle_lighting.sh"));
    std::erase(lighting_header, '\r');
    const particle_gi_stages gi_stages = get_material_graph_particle_gi_stages();
    check(contains(lighting_header, "#define PARTICLE_GI_INDIRECTION_STAGE " + std::to_string(gi_stages.indirection) + "\n") &&
              contains(lighting_header, "#define PARTICLE_GI_SH_STAGE " + std::to_string(gi_stages.sh) + "\n"),
          "particle_lighting.sh reads the radiance cache where get_material_graph_particle_gi_stages puts it");
    std::set<uint8_t> lit_draw_stages = data_stages;
    lit_draw_stages.insert(common_stages.begin(), common_stages.end());
    lit_draw_stages.insert(shading_stages.begin(), shading_stages.end());
    lit_draw_stages.insert(lighting_stages.begin(), lighting_stages.end());
    for(uint32_t i = 0; i < MATERIAL_GRAPH_MAX_PARTICLE_GI_TEXTURES; ++i)
    {
        lit_draw_stages.insert(get_material_graph_particle_texture_stage(i));
    }
    check(gi_stages.indirection != gi_stages.sh && gi_stages.indirection < 8 && gi_stages.sh < 8 &&
              lit_draw_stages.count(gi_stages.indirection) == 0 && lit_draw_stages.count(gi_stages.sh) == 0,
          "the radiance cache's buffers take two stages below 8 that a lit draw of two textures leaves");
    const uint8_t lit_scene_stage = get_material_graph_particle_scene_color_stage(material_shading_model::default_lit);
    check(fits_material_graph_particle_gi(MATERIAL_GRAPH_MAX_PARTICLE_GI_TEXTURES, 0) &&
              fits_material_graph_particle_gi(0, material_scene_texture_depth) &&
              !fits_material_graph_particle_gi(MATERIAL_GRAPH_MAX_PARTICLE_GI_TEXTURES + 1, 0) &&
              !fits_material_graph_particle_gi(0, material_scene_texture_color) &&
              (lit_scene_stage == gi_stages.indirection || lit_scene_stage == gi_stages.sh),
          "a material of more textures, or one that reads the scene's colour there, does not take the GI's light");

    // What a particle leaves out is said on the output.
    auto plain = make_graph_with_output();
    set_material_graph_blend_mode(plain, material_blend_mode::additive);
    set_material_graph_particle_use(plain, true);
    add_node(plain, "per_vertex", "vertex_interpolator");
    add_node(plain, "uv", "texcoord");
    link(plain, "per_vertex", "in", "uv");
    link(plain, "output", "emissive", "per_vertex.out.x");
    add_node(plain, "up", "vector3");
    set_value(plain, "up", "value", math::vec4(0.0f, 1.0f, 0.0f, 0.0f));
    link(plain, "output", "world_position_offset", "up");
    const auto noted = compile_material_graph(plain);
    const auto count_notes = [&](const std::string& pin)
    {
        return std::count_if(noted.diagnostics.begin(),
                             noted.diagnostics.end(),
                             [&](const material_graph_diagnostic& diagnostic)
                             {
                                 return diagnostic.severity == material_graph_severity::info && diagnostic.node_id == "output" &&
                                        diagnostic.pin == pin;
                             });
    };
    check(!noted.has_errors() && noted.particle_use && count_notes(MATERIAL_PARTICLE_USE_SETTING) == 2 &&
              count_notes("world_position_offset") == 1,
          "notes say a particle shows no emitter colour without Vertex Color, is not moved by the offset and has no interpolators" +
              describe(noted));

    graph_material mat;
    mat.set_graph(lit_graph);
    check(mat.is_particle_use() && mat.is_forward(), "a graph material knows it draws on particles");
    graph_material mesh_only;
    mesh_only.set_graph(opaque);
    check(!mesh_only.is_particle_use(), "and an Opaque one asked for particles does not");
}

/// Random's code follows the width of its seed; a pixel-only node cannot feed the offset; a Color Ramp blends its
/// stops in the order of their positions; Math Constant and Wave name their choices.
void test_node_code_choices()
{
    std::printf("test_node_code_choices\n");
    auto graph = make_graph_with_output();
    add_node(graph, "seed", "world_position");
    add_node(graph, "random_vector", "random");
    link(graph, "random_vector", "seed", "seed");
    add_node(graph, "random_float", "random");
    add_node(graph, "sum", "add");
    link(graph, "sum", "a", "random_vector");
    link(graph, "sum", "b", "random_float");
    link(graph, "output", "roughness", "sum");
    const auto result = compile_material_graph(graph);
    check(!result.has_errors() && contains(result.shader, "mg_hash13(") && contains(result.shader, "mg_hash11("),
          "Random hashes its seed by the seed's width" + describe(result));

    auto offset = make_graph_with_output();
    add_node(offset, "slope", "ddx");
    add_node(offset, "position", "world_position");
    link(offset, "slope", "in", "position");
    link(offset, "output", "world_position_offset", "slope");
    const auto derived = compile_material_graph(offset);
    check(has_diagnostic(derived, material_graph_severity::error, "slope") && !derived.uses_world_position_offset &&
              !contains(derived.vertex_shader, "dFdx"),
          "a pixel-only node cannot feed World Position Offset: an error, and nothing moves");

    auto ramp = make_graph_with_output();
    auto& ramp_node = add_node(ramp, "ramp", "color_ramp");
    set_material_graph_setting(ramp_node, MATERIAL_COLOR_RAMP_COUNT_SETTING, "3");
    set_value(ramp, "ramp", get_material_color_ramp_position_pin(2), math::vec4(0.5f));
    set_value(ramp, "ramp", get_material_color_ramp_color_pin(2), math::vec4(1.0f, 0.0f, 0.0f, 1.0f));
    link(ramp, "output", "base_color", "ramp.rgb");
    const auto ramped = compile_material_graph(ramp);
    const auto red = ramped.shader.find("vec4(1.0, 0.0, 0.0, 1.0)");
    const auto white = ramped.shader.find("vec4_splat(1.0)");
    check(!ramped.has_errors() && red != std::string::npos && white != std::string::npos && red < white,
          "a Color Ramp blends its stops in the order of their positions, the red one at 0.5 before the white one at 1" +
              describe(ramped));
    set_material_graph_setting(ramp.nodes[size_t(find_material_graph_node(ramp, "ramp"))], MATERIAL_COLOR_RAMP_INTERPOLATION_SETTING, "constant");
    check(contains(compile_material_graph(ramp).shader, "step(0.5, "), "Constant interpolation steps at each stop");

    auto shapes = make_graph_with_output();
    auto& constant = add_node(shapes, "pi", "math_constant");
    set_material_graph_setting(constant, "constant", "tau");
    auto& wave = add_node(shapes, "wave", "wave");
    set_material_graph_setting(wave, "shape", "triangle");
    add_node(shapes, "both", "multiply");
    link(shapes, "both", "a", "pi");
    link(shapes, "both", "b", "wave");
    link(shapes, "output", "metallic", "both");
    const auto shaped = compile_material_graph(shapes);
    check(!shaped.has_errors() && contains(shaped.shader, "mg_const_tau") && contains(shaped.shader, "mg_wave_triangle(i.time"),
          "Math Constant and Wave put their choices into the code" + describe(shaped));
}

/// Object inputs, Transform and Vertex Interpolators give a graph a vertex stage of its own.
void test_vertex_stage_outputs()
{
    std::printf("test_vertex_stage_outputs\n");
    auto object = make_graph_with_output();
    add_node(object, "pivot", "object_position");
    add_node(object, "tint", "object_random");
    add_node(object, "both", "multiply");
    link(object, "both", "a", "pivot");
    link(object, "both", "b", "tint");
    link(object, "output", "base_color", "both");
    const auto read = compile_material_graph(object);
    check(!read.has_errors() && read.reads_object_data && !read.uses_world_position_offset && !read.computes_vertex_values(),
          "a graph reading the object's pivot reads object data and computes nothing per vertex" + describe(read));
    check(contains(read.shader, "#define MATERIAL_OBJECT_DATA 1") && contains(read.shader, "flat vec4 v_object0") &&
              contains(read.vertex_shader, "flat vec4 v_object2 = vec4(0.0, 0.0, 1.0, 0.0)") &&
              contains(read.vertex_shader, "INSTANCED INSTANCE_MATERIAL\n"),
          "its pixels read the object's transform from varyings its own vertex shader writes, which has the instanced material "
          "variants so instances keep sharing the draw");
    check(contains(read.vertex_shader, "\nclustered ") && contains(read.vertex_shader, "\nclustered_material "),
          "and those that draw clusters, as it moves no vertex");

    auto transform = make_graph_with_output();
    auto& to_object = add_node(transform, "local", "transform");
    set_material_graph_setting(to_object, "from", "world");
    set_material_graph_setting(to_object, "to", "object");
    set_material_graph_setting(to_object, "kind", "position");
    add_node(transform, "position", "world_position");
    link(transform, "local", "in", "position");
    link(transform, "output", "emissive", "local");
    const auto local = compile_material_graph(transform);
    check(!local.has_errors() && local.reads_object_data && contains(local.shader, "mg_world_to_object_position(i, "),
          "Transform into object space reads the object's transform" + describe(local));
    auto& tangent = transform.nodes[size_t(find_material_graph_node(transform, "local"))];
    set_material_graph_setting(tangent, "to", "tangent");
    check(!compile_material_graph(transform).reads_object_data, "Transform between world and tangent space reads no object data");

    auto interpolated = make_graph_with_output();
    add_node(interpolated, "clock", "time");
    add_node(interpolated, "wave", "sine");
    link(interpolated, "wave", "in", "clock");
    add_node(interpolated, "per_vertex", "vertex_interpolator");
    link(interpolated, "per_vertex", "in", "wave");
    link(interpolated, "output", "metallic", "per_vertex");
    add_node(interpolated, "mask", "vertex_interpolator");
    add_node(interpolated, "uv", "texcoord");
    link(interpolated, "mask", "in", "uv");
    link(interpolated, "output", "opacity_mask", "mask.out.x");
    const auto vertex = compile_material_graph(interpolated);
    check(!vertex.has_errors() && vertex.interpolator_count == 2 && vertex.computes_vertex_values() && !vertex.uses_world_position_offset,
          "two Vertex Interpolators take two varyings, and the vertex shader computes them" + describe(vertex));
    check(contains(vertex.shader, "#define MATERIAL_INTERPOLATORS 2") && contains(vertex.shader, "i.interpolator0") &&
              !contains(vertex.shader, "sin(i.time)") && contains(vertex.vertex_shader, "\ts.interpolator0 = vec4(") &&
              contains(vertex.vertex_shader, "sin(i.time)"),
          "the pixels read the varyings, the vertex shader computes what feeds them");
    check(vertex.is_opacity_mask_animated == false && vertex.uses_opacity_mask, "a mask read through an interpolator of the UV holds still");
    link(interpolated, "output", "opacity_mask", "per_vertex");
    check(compile_material_graph(interpolated).is_opacity_mask_animated, "a mask read through an interpolator of the time animates");
    auto pixel_only = make_graph_with_output();
    add_node(pixel_only, "slope", "fwidth");
    add_node(pixel_only, "per_vertex", "vertex_interpolator");
    link(pixel_only, "per_vertex", "in", "slope");
    link(pixel_only, "output", "metallic", "per_vertex");
    check(has_diagnostic(compile_material_graph(pixel_only), material_graph_severity::error, "slope"),
          "a pixel-only node cannot feed a Vertex Interpolator");
    material_graph_compile_options path_hit;
    path_hit.is_path_hit = true;
    const auto traced = compile_material_graph(interpolated, path_hit);
    check(!traced.has_errors() && traced.vertex_shader.empty() && !contains(traced.shader, "i.interpolator0") &&
              contains(traced.shader, "sin(i.time)"),
          "a path hit shader, which has no vertex stage, computes the Vertex Interpolators' values per hit" + describe(traced));
}

auto make_vertex_attribute_graph() -> material_graph;

/// Vertex Color and Texture Coordinate's second set: the pixels read them through varyings of the graph's own vertex
/// shader, which declares the attributes either stage reads; decals and post-process materials have no vertex colour.
void test_vertex_attribute_inputs()
{
    std::printf("test_vertex_attribute_inputs\n");
    const auto both = compile_material_graph(make_vertex_attribute_graph());
    check(!both.has_errors() && both.reads_vertex_color && both.reads_uv1 && both.reads_vertex_outputs() &&
              both.uses_world_position_offset,
          "a graph reading the vertex colour and the second UV set reads vertex outputs" + describe(both));
    check(contains(both.shader, "#define MATERIAL_VERTEX_COLOR 1") && contains(both.shader, "#define MATERIAL_UV1 1") &&
              contains(both.shader, "vec4 v_color0\n") && contains(both.shader, "vec2 v_texcoord1\n") &&
              contains(both.shader, "mg_vertex_color_srgb(i.color0)") && contains(both.shader, "i.uv1"),
          "the pixels read v_color0 and v_texcoord1, the colour decoded from sRGB");
    check(contains(both.vertex_shader, "vec4 a_color0\n") && contains(both.vertex_shader, "vec2 a_texcoord1\n") &&
              contains(both.vertex_shader, "vec4 v_color0 = vec4(1.0, 1.0, 1.0, 1.0)") &&
              contains(both.vertex_shader, "#define MATERIAL_VERTEX_COLOR_ATTRIBUTE 1") &&
              contains(both.vertex_shader, "mg_vertex_color_linear(i.color0)"),
          "its vertex shader declares both attributes, passes the varyings and reads the colour for the offset");

    auto offset_only = make_graph_with_output();
    add_node(offset_only, "mask", "vertex_color");
    add_node(offset_only, "lift", "multiply");
    link(offset_only, "lift", "a", "mask.a");
    add_node(offset_only, "up", "vector3");
    link(offset_only, "lift", "b", "up");
    link(offset_only, "output", "world_position_offset", "lift");
    const auto vertex_only = compile_material_graph(offset_only);
    check(!vertex_only.has_errors() && !vertex_only.reads_vertex_color && !vertex_only.reads_vertex_outputs() &&
              contains(vertex_only.vertex_shader, "vec4 a_color0\n") && !contains(vertex_only.vertex_shader, "v_color0") &&
              !contains(vertex_only.vertex_shader, "a_texcoord1"),
          "a colour read by the offset alone is an attribute of the vertex shader, not a varying" + describe(vertex_only));

    auto plain = make_graph_with_output();
    add_node(plain, "uv", "texcoord");
    link(plain, "output", "roughness", "uv.out.u");
    const auto first_set = compile_material_graph(plain);
    check(!first_set.reads_uv1 && !first_set.reads_vertex_outputs() && first_set.vertex_shader.empty(),
          "the first UV set needs no vertex shader of the graph's own");

    auto budget = make_vertex_attribute_graph();
    for(uint32_t slot = 0; slot < 3; ++slot)
    {
        const std::string id = "interpolated" + std::to_string(slot);
        add_node(budget, id, "vertex_interpolator");
        link(budget, id, "in", "second");
        link(budget, "output", slot == 0 ? "metallic" : slot == 1 ? "emissive" : "opacity_mask", id + ".out.x");
    }
    const auto crowded = compile_material_graph(budget);
    check(crowded.interpolator_count == 3 && has_diagnostic(crowded, material_graph_severity::warning, "interpolated2") &&
              !has_diagnostic(crowded, material_graph_severity::warning, "interpolated1"),
          "the vertex colour and the second UV set leave two Vertex Interpolators of the budget" + describe(crowded));

    standard_surface painted;
    painted.multiply_vertex_color = true;
    const auto standard = compile_material_graph(make_standard_material_graph(painted));
    check(!standard.has_errors() && standard.reads_vertex_color && contains(standard.shader, "mg_vertex_color_linear(i.color0)"),
          "a Standard surface multiplying by the vertex colour reads it" + describe(standard));
    check(!compile_material_graph(make_standard_material_graph(standard_surface{})).reads_vertex_color,
          "a Standard surface reads no vertex colour by default");

    for(const auto domain : {material_domain::decal, material_domain::post_process})
    {
        auto graph = make_graph_with_output();
        set_material_graph_domain(graph, domain);
        add_node(graph, "paint", "vertex_color");
        const auto& output = graph.nodes[size_t(find_material_graph_output(graph))];
        const auto* output_def = find_material_node_def(output.type);
        link(graph, output.id, output_def->inputs.front().name, "paint.rgb");
        check(has_diagnostic(compile_material_graph(graph), material_graph_severity::error, "paint"),
              std::string("Vertex Color reports in a ") + get_material_domain_label(domain) + " material");
    }
}

/// Texture Objects feed texture nodes, Custom nodes and material functions; cube textures read along a direction.
void test_texture_objects()
{
    std::printf("test_texture_objects\n");
    auto graph = make_graph_with_output();
    add_node(graph, "albedo", "texture_object");
    add_node(graph, "read", "texture_sample");
    link(graph, "read", MATERIAL_TEXTURE_PIN, "albedo");
    add_node(graph, "bumps", "texture_object");
    add_node(graph, "normal", "normal_map");
    link(graph, "normal", MATERIAL_TEXTURE_PIN, "bumps");
    link(graph, "output", "base_color", "read.rgb");
    link(graph, "output", "normal", "normal");
    const auto result = compile_material_graph(graph);
    check(!result.has_errors() && result.textures.size() == 2 && result.textures[0].node_id == "albedo" &&
              !result.textures[0].is_normal_map && result.textures[1].is_normal_map,
          "the objects hold the samplers, the nodes reading them none; the one a Normal Map reads binds as a normal map" +
              describe(result));
    check(contains(result.shader, "mg_texture2D(" + result.textures[0].sampler + ", i.uv0"),
          "the sample reads the object's sampler");

    auto custom = make_graph_with_output();
    add_node(custom, "albedo", "texture_object");
    auto& code = add_node(custom, "code", "custom");
    set_material_graph_setting(code, "code", "return mg_texture2D(a, i.uv0, i.mip_bias).rgb;");
    link(custom, "code", "a", "albedo");
    link(custom, "output", "base_color", "code");
    const auto customized = compile_material_graph(custom);
    check(!customized.has_errors() && contains(customized.shader, "sampler2D a"), "a Custom node takes a texture as a sampler2D" + describe(customized));

    auto wrong = make_graph_with_output();
    add_node(wrong, "albedo", "texture_object");
    add_node(wrong, "sum", "add");
    link(wrong, "sum", "a", "albedo");
    link(wrong, "output", "metallic", "sum");
    check(has_diagnostic(compile_material_graph(wrong), material_graph_severity::error, "sum", "a"), "a texture never goes into a number");

    material_graph function;
    auto& input = add_node(function, "tex", MATERIAL_FUNCTION_INPUT_TYPE);
    set_material_graph_setting(input, "type", "sampler2D");
    add_node(function, "read", "texture_sample");
    link(function, "read", MATERIAL_TEXTURE_PIN, "tex");
    add_node(function, "result", MATERIAL_FUNCTION_OUTPUT_TYPE);
    link(function, "result", "in", "read.rgb");
    auto caller = make_graph_with_output();
    add_node(caller, "albedo", "texture_object");
    auto& call = add_node(caller, "call", MATERIAL_FUNCTION_CALL_TYPE);
    set_material_graph_setting(call, MATERIAL_FUNCTION_KEY_SETTING, "app:/data/functions/read.mgraph");
    link(caller, "call", get_material_function_input_pin(0), "albedo");
    link(caller, "output", "base_color", "call." + get_material_function_output_pin(0));
    material_graph_compile_options options;
    const auto shared_function = std::make_shared<const material_graph>(function);
    options.resolve_function = [shared_function](const std::string&)
    {
        return shared_function;
    };
    const auto called = compile_material_graph(caller, options);
    check(!called.has_errors() && called.textures.size() == 1 && called.textures[0].node_id == "albedo" &&
              contains(called.shader, "mg_texture2D(" + called.textures[0].sampler),
          "a material function reads the texture its caller links in" + describe(called));
    caller.nodes[size_t(find_material_graph_node(caller, "call"))].inputs.clear();
    const auto own = compile_material_graph(caller, options);
    check(!own.has_errors() && own.textures.size() == 1 && own.textures[0].node_id != "albedo",
          "unlinked, the function's texture input reads its own texture" + describe(own));

    auto cube = make_graph_with_output();
    add_node(cube, "sky", "cubemap_object");
    add_node(cube, "mirror", "sample_cubemap");
    link(cube, "mirror", MATERIAL_TEXTURE_PIN, "sky");
    link(cube, "output", "emissive", "mirror.rgb");
    const auto reflected = compile_material_graph(cube);
    check(!reflected.has_errors() && reflected.textures.size() == 1 && reflected.textures[0].kind == material_value_type::texture_cube &&
              contains(reflected.shader, "SAMPLERCUBE(") && contains(reflected.shader, "mg_textureCube("),
          "a cube texture is a cube sampler read along a direction" + describe(reflected));

    auto mip = make_graph_with_output();
    auto& level = add_node(mip, "read", "texture_sample");
    set_material_graph_setting(level, MATERIAL_TEXTURE_MIP_MODE_SETTING, "level");
    set_value(mip, "read", "mip", math::vec4(2.0f));
    link(mip, "output", "base_color", "read.rgb");
    check(contains(compile_material_graph(mip).shader, "mg_texture2D_level("), "Mip Level reads the given mip");
    auto addressed = mip;
    set_material_graph_setting(addressed.nodes[size_t(find_material_graph_node(addressed, "read"))], MATERIAL_TEXTURE_ADDRESS_SETTING, "clamp");
    set_material_graph_setting(addressed.nodes[size_t(find_material_graph_node(addressed, "read"))], MATERIAL_TEXTURE_FILTER_SETTING, "point");
    const auto clamped = compile_material_graph(addressed);
    check(has_same_material_graph_code(mip, addressed) && !clamped.textures.empty() &&
              clamped.textures[0].address == material_texture_address::clamp && clamped.textures[0].filter == material_texture_filter::point,
          "a sampler state is bound, not compiled: the code stays");
}

/// Material Attributes blend whole surfaces; the Surface Output takes them, channels linked besides replace theirs.
void test_material_attributes()
{
    std::printf("test_material_attributes\n");
    auto graph = make_graph_with_output();
    add_node(graph, "dry", "make_material_attributes");
    set_value(graph, "dry", "base_color", math::vec4(0.6f, 0.4f, 0.2f, 1.0f));
    add_node(graph, "wet", "make_material_attributes");
    set_value(graph, "wet", "roughness", math::vec4(0.05f));
    add_node(graph, "blend", "blend_material_attributes");
    link(graph, "blend", "a", "dry");
    link(graph, "blend", "b", "wet");
    link(graph, "output", MATERIAL_ATTRIBUTES_PIN, "blend");
    add_node(graph, "glow", "color");
    link(graph, "output", "emissive", "glow.rgb");
    const auto result = compile_material_graph(graph);
    check(!result.has_errors() && contains(result.shader, "MaterialSurface n_blend = mg_blend_attributes(n_dry, n_wet") &&
              contains(result.shader, "\ts = n_blend;") && contains(result.shader, "\ts.emissive = ") &&
              !contains(result.shader, "\ts.base_color = ") && contains(result.shader, "\ts.opacity_mask_clip = "),
          "the surface starts from the attributes, the channels linked besides replace theirs, the clip stays the output's" +
              describe(result));
    check(!result.uses_opacity_mask, "attributes without a mask leave the material opaque");
    set_value(graph, "wet", "opacity_mask", math::vec4(0.3f));
    check(compile_material_graph(graph).uses_opacity_mask, "attributes with a mask below 1 make the material masked");
    add_node(graph, "split", "break_material_attributes");
    link(graph, "split", "attributes", "dry");
    link(graph, "output", "metallic", "split.metallic");
    check(contains(compile_material_graph(graph).shader, "n_split.metallic"), "Break Material Attributes reads a channel");
}

/// Quality Switch: the compile option picks the branch, as a Static Switch's value does.
void test_quality_switch()
{
    std::printf("test_quality_switch\n");
    auto graph = make_graph_with_output();
    add_node(graph, "rich", "noise_3d");
    add_node(graph, "cheap", "constant");
    set_value(graph, "cheap", "value", math::vec4(0.25f));
    add_node(graph, "quality", "quality_switch");
    link(graph, "quality", "high", "rich");
    link(graph, "quality", "low", "cheap");
    link(graph, "output", "roughness", "quality");
    const auto high = compile_material_graph(graph);
    material_graph_compile_options options;
    options.quality = material_graph_quality::low;
    const auto low = compile_material_graph(graph, options);
    check(!high.has_errors() && contains(high.shader, "mg_noise_value3") && !low.has_errors() && !contains(low.shader, "mg_noise_value3(") &&
              contains(low.shader, "s.roughness = 0.25;"),
          "High compiles the noise, Low the constant alone" + describe(low));
}

/// A graph of every node a vertex can run, its sum the World Position Offset: the vertex stage compiles each.
auto make_vertex_graph_of_every_node() -> material_graph
{
    auto graph = make_graph_of_every_node();
    std::vector<std::string> removed;
    for(const auto& node : graph.nodes)
    {
        const auto* def = find_material_node_def(node.type);
        if(def != nullptr && (def->is_pixel_only || def->code == material_node_code::normal_map || def->code == material_node_code::discard))
        {
            removed.push_back(node.id);
        }
    }
    for(const auto& id : removed)
    {
        remove_material_graph_node(graph, id);
    }
    auto& output = graph.nodes[size_t(find_material_graph_output(graph))];
    // The Normal Map's link went with it: its entry would read a zero normal.
    std::erase_if(output.inputs,
                  [](const material_graph_input& input)
                  {
                      return input.link.empty();
                  });
    for(auto& input : output.inputs)
    {
        if(input.pin == "emissive")
        {
            input.pin = "world_position_offset";
        }
    }
    return graph;
}

/// The variants of a generated shader: default, card_capture and instance_material, and the four shadow casters of a
/// graph that clips or moves its vertices; a preview shader has one; the vertex shader of a graph with a vertex stage
/// has twelve G-buffer variants, eight velocity ones and three that write the position alone.
constexpr size_t PLAIN_VARIANT_COUNT = 3;
constexpr size_t MASKED_VARIANT_COUNT = 7;
/// The variant plants draw a surface with, which takes on the ground far away: every surface whose textures leave it
/// a stage (material_graph_compile_result::foliage_ground_stage).
constexpr size_t FOLIAGE_GROUND_VARIANT_COUNT = 1;
/// The variant that draws the pixels of clusters which compute shaders drew (material_graph_compile_result::has_cluster_surface).
constexpr size_t CLUSTER_SURFACE_VARIANT_COUNT = 1;
/// A surface of the translucency pass: the forward main alone.
constexpr size_t FORWARD_VARIANT_COUNT = 1;
constexpr size_t PREVIEW_VARIANT_COUNT = 1;
/// The editor path tracer's shader of a surface (material_graph_compile_options::is_path_hit): its one main.
constexpr size_t PATH_HIT_VARIANT_COUNT = 1;
/// A decal material's shader: the colour path and the decal buffers' path; a post-process material's: one.
constexpr size_t DECAL_VARIANT_COUNT = 2;
constexpr size_t POST_PROCESS_VARIANT_COUNT = 1;
/// A vertex stage's shader: the G-buffer variants (the foliage pair among them), the velocity ones (with a morphed
/// model's three and a plant's pair) and the position-only ones.
constexpr size_t VERTEX_VARIANT_COUNT = 30;
/// Those that draw clusters, of a graph without a World Position Offset.
constexpr size_t CLUSTER_VERTEX_VARIANT_COUNT = 2;

/// A variant WebGL 2 leaves without code: a vertex shader's that reads the skinning palettes or a foliage store from
/// storage buffers, which need OpenGL ES 3.1, and its *_textures twin draws there instead (compile_eshader_variants), or
/// one that reads clusters, which need compute shaders besides; the pixels' "foliage" variant reads no buffer and keeps its code.
auto is_storage_buffer_variant(const std::string& name, bool is_vertex) -> bool
{
    const bool is_skinned_buffer = is_vertex &&
                                   (name.find("skinned") != std::string::npos || name.find("foliage") != std::string::npos ||
                                    name.find("clustered") != std::string::npos) &&
                                   !name.ends_with("_textures");
    // The GI variants of the translucency pass read the radiance cache's buffers: never drawn where the GI does not run.
    const bool is_gi = name == "gi" || name == "oit_gi" || name == "gi_reflect" || name == "oit_gi_reflect";
    // Compute shaders draw what it shows.
    const bool is_cluster_surface = name == "cluster_surface";
    return is_skinned_buffer || is_gi || is_cluster_surface;
}

/// One shader file's compile for one renderer.
struct shader_compile_job
{
    /// What the check names.
    std::string name;
    std::string key;
    fs::path output;
    std::string extension;
    size_t variant_count{};
    /// A vertex shader's compile.
    bool is_vertex{};
};

void save_graph_material(const fs::path& path, const material_graph& graph);
auto list_file_names(const fs::path& folder) -> std::set<std::string>;
class shader_compile_batch;
void test_shipped_particle_materials(shader_compile_batch* batch);
void test_shipped_strip_material(shader_compile_batch* batch);

/**
 * @brief The shaderc compiles of generated graph shaders, run together on every core.
 *
 * Each shader's source is written when it is added; check_all compiles everything added, then checks each compile in
 * the order it was added, so the report reads the same on every run.
 */
class shader_compile_batch
{
public:
    explicit shader_compile_batch(fs::path output_folder) : output_folder_(std::move(output_folder))
    {
    }

    /// Adds the compiles of a generated shader, and of its vertex shader if it has one, for every tested renderer; a
    /// preview or a path hit shader for the renderers of this platform, as the editor compiles them for its own.
    void add(const std::string& name, const material_graph_compile_result& result)
    {
        const bool is_preview = contains(result.shader, "evaluate_preview");
        const bool is_path_hit = contains(result.shader, "#define MATERIAL_PATH_HIT 1");
        const bool has_casters = result.uses_opacity_mask || result.uses_world_position_offset;
        const size_t domain_variant_count = result.domain == material_domain::decal ? DECAL_VARIANT_COUNT : POST_PROCESS_VARIANT_COUNT;
        const size_t surface_variant_count =
            result.is_forward() ? FORWARD_VARIANT_COUNT + (result.order_independent ? 1 : 0) +
                                      (result.has_gi_variant ? (result.order_independent ? 2 : 1) : 0) +
                                      (result.has_gi_reflection_variant ? (result.order_independent ? 3 : 2) : 0) +
                                      (result.casts_forward_shadow ? MASKED_VARIANT_COUNT - PLAIN_VARIANT_COUNT : 0) +
                                      (result.particle_use ? 1 + (result.shading_model != material_shading_model::unlit ? 1 : 0) +
                                                                 (result.writes_velocity ? 1 : 0)
                                                           : 0)
                                : (has_casters ? MASKED_VARIANT_COUNT : PLAIN_VARIANT_COUNT) +
                                      (result.foliage_ground_stage != MATERIAL_NO_FOLIAGE_GROUND_STAGE ? FOLIAGE_GROUND_VARIANT_COUNT : 0) +
                                      (result.has_cluster_surface ? CLUSTER_SURFACE_VARIANT_COUNT : 0);
        const size_t variant_count = is_preview    ? PREVIEW_VARIANT_COUNT
                                     : is_path_hit ? PATH_HIT_VARIANT_COUNT
                                                   : (result.domain == material_domain::surface ? surface_variant_count : domain_variant_count);
        const std::string file_name = sanitize_material_graph_identifier(name) + ".eshader";
        const auto renderers = is_preview || is_path_hit ? get_shaderc_renderer_extensions() : get_tested_renderers();
        add_text(name, "fs_" + file_name, result.shader, variant_count, renderers);
        if(!result.vertex_shader.empty())
        {
            const size_t vertex_variants = VERTEX_VARIANT_COUNT + (result.uses_world_position_offset ? 0 : CLUSTER_VERTEX_VARIANT_COUNT);
            add_text(name + "'s vertex shader", "vs_" + file_name, result.vertex_shader, vertex_variants, renderers, true);
        }
    }

    /// Compiles every shader added, then checks that each gave its variants with code, but the storage buffer
    /// variants of WebGL 2.
    void check_all(asset_manager& am)
    {
        std::vector<double> seconds;
        const auto compiled = run_parallel_map<char>(
            jobs_.size(),
            [&](size_t index) -> char
            {
                return compiles(am, jobs_[index]) ? 1 : 0;
            },
            &seconds);
        print_slowest(seconds,
                      [&](size_t index)
                      {
                          return jobs_[index].name + " on " + jobs_[index].extension;
                      });
        for(size_t index = 0; index < jobs_.size(); ++index)
        {
            check(compiled[index] != 0, jobs_[index].name + " compiles with shaderc on " + jobs_[index].extension + ", every variant");
        }
        jobs_.clear();
        file_names_.clear();
    }

private:
    void add_text(const std::string& name,
                  const std::string& file_name,
                  const std::string& text,
                  size_t variant_count,
                  const std::set<std::string>& renderers,
                  bool is_vertex = false)
    {
        // A second shader of the same name would overwrite the first one's source before it compiles.
        if(!file_names_.insert(file_name).second)
        {
            check(false, name + " has a file name of its own in the batch: " + file_name);
            return;
        }
        const std::string key = std::string("app:/") + SHADER_FOLDER + "/" + file_name;
        write_text(fs::resolve_protocol("app:/") / SHADER_FOLDER / file_name, text);
        for(const auto& extension : renderers)
        {
            jobs_.push_back({name, key, output_folder_ / (file_name + ".asset" + extension), extension, variant_count, is_vertex});
        }
    }

    static auto compiles(asset_manager& am, const shader_compile_job& job) -> bool
    {
        if(!ac::compile<gfx::shader>(am, job.key, job.output))
        {
            return false;
        }
        std::vector<compiled_shader_variant> variants;
        load_from_file_bin(job.output.string(), variants);
        const bool is_webgl2 = job.extension == gfx::get_renderer_filename_extension(bgfx::RendererType::OpenGLES);
        const bool has_code = std::all_of(variants.begin(),
                                          variants.end(),
                                          [&](const compiled_shader_variant& variant)
                                          {
                                              return !variant.bytes.empty() || (is_webgl2 && is_storage_buffer_variant(variant.name, job.is_vertex));
                                          });
        return variants.size() == job.variant_count && has_code;
    }

    fs::path output_folder_;
    std::vector<shader_compile_job> jobs_;
    std::set<std::string> file_names_;
};

/// A surface whose pixels read the mesh's vertex colour, decoded from sRGB, into the base colour and its second UV set
/// into the roughness, and whose vertex stage moves each vertex up by the colour's red channel.
auto make_vertex_attribute_graph() -> material_graph
{
    auto graph = make_graph_with_output();
    auto& paint = add_node(graph, "paint", "vertex_color");
    set_material_graph_setting(paint, "color_space", "srgb");
    link(graph, "output", "base_color", "paint.rgb");
    auto& second = add_node(graph, "second", "texcoord");
    set_material_graph_setting(second, "set", "1");
    link(graph, "output", "roughness", "second.u");
    add_node(graph, "mask", "vertex_color");
    add_node(graph, "lift", "multiply");
    link(graph, "lift", "a", "mask.r");
    add_node(graph, "up", "vector3");
    set_value(graph, "up", "value", math::vec4(0.0f, 0.1f, 0.0f, 0.0f));
    link(graph, "lift", "b", "up");
    link(graph, "output", "world_position_offset", "lift");
    return graph;
}

/// A graph lifting its vertices along their normal by a wave of the time and its Height parameter, with a texture and
/// a Custom node of its own feeding the offset, and others feeding the base color alone.
auto make_wave_offset_graph() -> material_graph
{
    auto graph = make_graph_with_output();
    add_node(graph, "clock", "time");
    add_node(graph, "wave", "sine");
    link(graph, "wave", "in", "clock");
    add_node(graph, "height", "scalar_parameter");
    set_material_graph_setting(graph.nodes.back(), "name", "Height");
    set_value(graph, "height", "value", math::vec4(0.2f));
    add_node(graph, "normal", "vertex_normal");
    add_node(graph, "bumps", "texture_sample");
    add_node(graph, "shape", "custom");
    set_material_graph_setting(graph.nodes.back(), "output", "float");
    set_material_graph_setting(graph.nodes.back(), "code", "return a * 0.5 + 0.5;");
    link(graph, "shape", "a", "wave");
    add_node(graph, "lift", "multiply");
    link(graph, "lift", "a", "shape");
    link(graph, "lift", "b", "bumps.r");
    add_node(graph, "scaled", "multiply");
    link(graph, "scaled", "a", "lift");
    link(graph, "scaled", "b", "height");
    // The UV widened to the normal's width: a warning on the node both stages read.
    add_node(graph, "uv", "texcoord");
    add_node(graph, "spread", "multiply");
    link(graph, "spread", "a", "normal");
    link(graph, "spread", "b", "uv");
    add_node(graph, "offset", "multiply");
    link(graph, "offset", "a", "spread");
    link(graph, "offset", "b", "scaled");
    link(graph, "output", "world_position_offset", "offset");
    add_node(graph, "tint", "custom");
    set_material_graph_setting(graph.nodes.back(), "code", "return vec3(1.0, 0.5, dFdx(i.uv0.x));");
    link(graph, "output", "base_color", "tint");
    link(graph, "output", "emissive", "spread");
    set_material_graph_setting(graph.nodes[size_t(find_material_graph_output(graph))], "max_world_position_offset", "0.4");
    return graph;
}

/// The reroutes of @p graph, named ones too: they show their input's swatch, not one of their own.
auto count_reroutes(const material_graph& graph) -> size_t
{
    return size_t(std::count_if(graph.nodes.begin(),
                                graph.nodes.end(),
                                [](const material_graph_node& node)
                                {
                                    const auto* def = find_material_node_def(node.type);
                                    return def != nullptr && is_pass_through(*def);
                                }));
}

/// A decal whose Base Color reads a texture at a UV it computes, a normal map at another, and a texture at a UV read
/// from a third texture (no gradients from the neighbours there).
auto make_decal_uv_graph() -> material_graph
{
    auto graph = make_graph_with_output();
    set_material_graph_domain(graph, material_domain::decal);
    add_node(graph, "tiling", "tiling_offset");
    set_value(graph, "tiling", "tiling", math::vec4(3.0f, 2.0f, 0.0f, 0.0f));
    add_node(graph, "panned", "panner");
    link(graph, "panned", "uv", "tiling");
    add_node(graph, "albedo", "texture_sample");
    link(graph, "albedo", "uv", "panned");
    add_node(graph, "distortion", "texture_sample");
    add_node(graph, "distorted", "texture_sample");
    link(graph, "distorted", "uv", "distortion.rgba.rg");
    add_node(graph, "tinted", "multiply");
    link(graph, "tinted", "a", "albedo.rgb");
    link(graph, "tinted", "b", "distorted.rgb");
    add_node(graph, "normal_map", "normal_map");
    link(graph, "normal_map", "uv", "tiling");
    link(graph, "output", "base_color", "tinted");
    link(graph, "output", MATERIAL_OPACITY_PIN, "albedo.a");
    link(graph, "output", "normal", "normal_map");
    return graph;
}

/// A post-process material at @p location reading each view texture it can.
auto make_post_process_graph(material_post_process_location location) -> material_graph
{
    auto graph = make_graph_with_output();
    set_material_graph_domain(graph, material_domain::post_process);
    auto& output = graph.nodes[size_t(find_material_graph_output(graph))];
    set_material_graph_setting(output, MATERIAL_POST_PROCESS_LOCATION_SETTING, get_material_post_process_location_key(location));
    std::string previous;
    for(const auto& source : get_material_scene_texture_sources())
    {
        if((source.domains & get_material_domain_bit(material_domain::post_process)) == 0)
        {
            continue;
        }
        const std::string id = std::string("read_") + source.key;
        auto& node = add_node(graph, id, MATERIAL_SCENE_TEXTURE_TYPE);
        set_material_graph_setting(node, MATERIAL_SCENE_TEXTURE_SOURCE_SETTING, source.key);
        if(previous.empty())
        {
            previous = id + ".rgb";
            continue;
        }
        const std::string sum = "sum_" + id;
        add_node(graph, sum, "add");
        link(graph, sum, "a", previous);
        link(graph, sum, "b", id + ".rgb");
        previous = sum;
    }
    add_node(graph, "offset_uv", "add");
    link(graph, "offset_uv", "a", "screen.uv");
    set_value(graph, "offset_uv", "b", math::vec4(0.01f));
    add_node(graph, "screen", "screen_position");
    add_node(graph, "neighbour", MATERIAL_SCENE_TEXTURE_TYPE);
    set_material_graph_setting(graph.nodes.back(), MATERIAL_SCENE_TEXTURE_SOURCE_SETTING, "scene_color");
    link(graph, "neighbour", "uv", "offset_uv");
    add_node(graph, "exposure", "exposure");
    add_node(graph, "scaled", "multiply");
    link(graph, "scaled", "a", "neighbour.rgb");
    link(graph, "scaled", "b", "exposure");
    add_node(graph, "mixed", "add");
    link(graph, "mixed", "a", previous);
    link(graph, "mixed", "b", "scaled");
    link(graph, "output", MATERIAL_COLOR_PIN, "mixed");
    set_value(graph, "output", MATERIAL_OPACITY_PIN, math::vec4(0.5f));
    return graph;
}

/// The decal and post-process shaders compiled with shaderc on every tested renderer: graphs of every node of their
/// domain, a decal of each kind of UV, of each normal blend and of metallic alone, a post-process material at each
/// Location, and their previews.
void add_domain_shaders(shader_compile_batch& batch)
{
    for(const auto domain : {material_domain::decal, material_domain::post_process})
    {
        const std::string name = std::string(get_material_domain_key(domain)) + "_every_node";
        const auto graph = make_graph_of_every_node(domain);
        const auto result = compile_material_graph(graph);
        check(!result.has_errors(), name + " compiles without errors" + describe(result));
        batch.add(name, result);
        material_graph_compile_options preview_options;
        preview_options.is_preview = true;
        const auto preview = compile_material_graph(graph, preview_options);
        check(!preview.has_errors(), name + "'s preview compiles without errors" + describe(preview));
        batch.add(name + "_preview", preview);
    }
    auto replaced = make_decal_uv_graph();
    set_material_graph_setting(replaced.nodes[size_t(find_material_graph_output(replaced))],
                               MATERIAL_DECAL_NORMAL_BLEND_SETTING,
                               MATERIAL_DECAL_NORMAL_BLEND_REPLACE);
    batch.add("decal_uv", compile_material_graph(make_decal_uv_graph()));
    batch.add("decal_uv_replace", compile_material_graph(replaced));
    auto metallic = make_graph_with_output();
    set_material_graph_domain(metallic, material_domain::decal);
    set_value(metallic, "output", MATERIAL_METALLIC_PIN, math::vec4(1.0f));
    add_node(metallic, "shine", "constant");
    set_value(metallic, "shine", "value", math::vec4(1.0f));
    link(metallic, "output", MATERIAL_METALLIC_PIN, "shine");
    batch.add("decal_metallic", compile_material_graph(metallic));
    for(uint32_t i = 0; i < MATERIAL_POST_PROCESS_LOCATION_COUNT; ++i)
    {
        const auto location = material_post_process_location(i);
        batch.add(std::string("post_") + get_material_post_process_location_key(location), compile_material_graph(make_post_process_graph(location)));
    }
    auto masked = make_post_process_graph(material_post_process_location::before_bloom);
    set_material_graph_setting(masked.nodes[size_t(find_material_graph_output(masked))], MATERIAL_POST_PROCESS_MASK_SETTING, "7");
    batch.add("post_run_where_mask", compile_material_graph(masked));
}

/// Material domains: the output node sets the domain; switching keeps what the new output has pins for; nodes of
/// another domain are reported and read their defaults; the compile reports what a decal writes and where a
/// post-process material runs, and the binding keeps it.
void test_material_domains()
{
    std::printf("test_material_domains\n");
    const auto* decal_output = find_material_node_def(MATERIAL_GRAPH_DECAL_OUTPUT_TYPE);
    const auto* post_output = find_material_node_def(MATERIAL_GRAPH_POST_PROCESS_OUTPUT_TYPE);
    const auto* scene = find_material_node_def(MATERIAL_SCENE_TEXTURE_TYPE);
    const auto* interpolator = find_material_node_def("vertex_interpolator");
    const auto* discard = find_material_node_def("discard");
    check(decal_output && post_output && scene && interpolator && discard, "the library has the domain nodes");
    if(!decal_output || !post_output || !scene || !interpolator || !discard)
    {
        return;
    }
    check(is_material_node_in_domain(*decal_output, material_domain::decal) &&
              !is_material_node_in_domain(*decal_output, material_domain::surface),
          "the Decal Output is a decal's alone");
    check(is_material_node_in_domain(*scene, material_domain::surface) && is_material_node_in_domain(*scene, material_domain::decal) &&
              is_material_node_in_domain(*scene, material_domain::post_process),
          "Scene Texture reads the view in surfaces (of the translucency pass), decals and post-process materials");
    check(!is_material_node_in_domain(*interpolator, material_domain::decal) && !is_material_node_in_domain(*discard, material_domain::post_process),
          "a decal has no vertex stage of its own, and a post-process pass discards nothing");
    const auto* depth_fade = find_material_node_def(MATERIAL_DEPTH_FADE_TYPE);
    check(depth_fade != nullptr && get_material_node_domains_text(*depth_fade) == "Surface" && get_material_node_domains_text(*scene).empty(),
          "a node names the domains it works in, none when it works in all");

    auto graph = make_graph_with_output();
    add_node(graph, "tint", "color_parameter");
    add_node(graph, "mask", "scalar_parameter");
    link(graph, "output", "base_color", "tint.rgb");
    link(graph, "output", "opacity_mask", "mask");
    set_material_graph_setting(graph.nodes[size_t(find_material_graph_output(graph))], MATERIAL_TWO_SIDED_SETTING, MATERIAL_TWO_SIDED_ON);
    check(get_material_graph_domain(graph) == material_domain::surface, "a graph with a Surface Output is a surface");
    check(set_material_graph_domain(graph, material_domain::decal) && get_material_graph_domain(graph) == material_domain::decal,
          "the domain switches to Decal");
    const auto& decal_node = graph.nodes[size_t(find_material_graph_output(graph))];
    check(find_link(graph, decal_node.id, "base_color") == "tint.rgb" && find_link(graph, decal_node.id, MATERIAL_OPACITY_PIN) == "mask",
          "Base Color keeps its link and Opacity Mask's moves to Opacity");
    check(decal_node.settings.empty(), "settings the Decal Output does not have are dropped");
    check(!set_material_graph_domain(graph, material_domain::decal), "switching to the same domain changes nothing");
    check(set_material_graph_domain(graph, material_domain::post_process) &&
              find_link(graph, graph.nodes[size_t(find_material_graph_output(graph))].id, "base_color").empty() &&
              find_link(graph, graph.nodes[size_t(find_material_graph_output(graph))].id, MATERIAL_OPACITY_PIN) == "mask",
          "a Post Process Output keeps Opacity and drops Base Color, which it has no pin for");

    auto empty = make_graph_with_output();
    material_graph fragment;
    add_node(fragment, "out", MATERIAL_GRAPH_DECAL_OUTPUT_TYPE);
    add_node(fragment, "tint", "color_parameter");
    link(fragment, "out", "base_color", "tint.rgb");
    paste_material_graph_nodes(empty, fragment, {});
    check(get_material_graph_domain(empty) == material_domain::decal && !find_link(empty, "output", "base_color").empty(),
          "a whole decal pasted over an empty graph makes it a decal");

    const auto decal = compile_material_graph(make_decal_uv_graph());
    check(!decal.has_errors(), "a decal graph compiles without errors" + describe(decal));
    check(decal.domain == material_domain::decal &&
              decal.decal_writes == (material_decal_writes_base_color | material_decal_writes_normal) && decal.decal_reads_surface,
          "a decal writes what its output links; a Detail normal reads the surface");
    check(contains(decal.shader, "#define DECAL_WRITES_BASE_COLOR 1") && contains(decal.shader, "#define DECAL_WRITES_NORMAL 1") &&
              !contains(decal.shader, "DECAL_WRITES_EMISSIVE") && contains(decal.shader, "material_graph/mg_decal.sh") &&
              contains(decal.shader, "material_graph/fs_material_graph_decal.sh") && contains(decal.shader, "DECAL_FULL") &&
              contains(decal.shader, "#define MATERIAL_GRAPH_INSTANCE_MATERIAL 1"),
          "a decal's shader has its domain's main, variants and defines");
    check(contains(decal.shader, "vec2 mg_decal_uv_n_albedo(MaterialInputs i)") && contains(decal.shader, "mg_decal_texture2D_at(") &&
              contains(decal.shader, "mg_decal_neighbour_x(i)"),
          "a texture read at a computed UV takes its gradients from that UV at the neighbours");
    check(contains(decal.shader, "mg_decal_texture2D(s_mg_texture") && contains(decal.shader, "mg_decal_tangent_space_normal("),
          "a read at the decal's own UV takes the main's gradients, a normal map too");
    check(!contains(decal.shader, "mg_decal_uv_n_distorted") && contains(decal.shader, "mg_texture2D("),
          "a UV read from another texture falls back to the screen's gradients");
    check(contains(decal.shader, "s.normal_opacity = s.opacity * ") && contains(decal.shader, "s.surface_opacity = s.opacity * "),
          "an unlinked Normal and Surface Opacity are Opacity times their value");
    check(decal.vertex_shader.empty() && !decal.uses_world_position_offset, "a decal has no vertex shader of its own");

    auto silent = make_graph_with_output();
    set_material_graph_domain(silent, material_domain::decal);
    const auto silent_result = compile_material_graph(silent);
    check(has_warning(silent_result) && silent_result.decal_writes == 0, "a decal setting no channel is warned about");
    auto valued = silent;
    set_value(valued, "output", MATERIAL_ROUGHNESS_PIN, math::vec4(0.9f));
    const auto valued_result = compile_material_graph(valued);
    check(valued_result.decal_writes == material_decal_writes_surface && contains(valued_result.shader, "#define DECAL_WRITES_ROUGHNESS 1") &&
              contains(valued_result.shader, "#define DECAL_WRITES_METALLIC 0"),
          "a value of its own on an unlinked channel writes it, and only it");
    const auto* roughness_pin = find_material_pin_def(find_material_node_def(MATERIAL_GRAPH_DECAL_OUTPUT_TYPE)->inputs, MATERIAL_ROUGHNESS_PIN);
    set_value(valued, "output", MATERIAL_ROUGHNESS_PIN, roughness_pin->default_value);
    check(compile_material_graph(valued).decal_writes == 0, "a channel left at its default value is not written");

    auto misplaced = make_graph_with_output();
    add_node(misplaced, "scene", MATERIAL_SCENE_TEXTURE_TYPE);
    link(misplaced, "output", "base_color", "scene.rgb");
    const auto misplaced_result = compile_material_graph(misplaced);
    check(has_diagnostic(misplaced_result, material_graph_severity::error, "scene") && !contains(misplaced_result.shader, "mg_scene_texture"),
          "a Scene Texture in a surface is an error and reads its default");
    set_material_graph_domain(misplaced, material_domain::decal);
    set_material_graph_setting(misplaced.nodes[size_t(find_material_graph_node(misplaced, "scene"))], MATERIAL_SCENE_TEXTURE_SOURCE_SETTING, "scene_color");
    check(has_diagnostic(compile_material_graph(misplaced), material_graph_severity::error, "scene", MATERIAL_SCENE_TEXTURE_SOURCE_SETTING),
          "a decal cannot read the scene's colour: lighting has not run");

    const auto post = compile_material_graph(make_post_process_graph(material_post_process_location::before_bloom));
    check(!post.has_errors(), "a post-process graph compiles without errors" + describe(post));
    check(post.domain == material_domain::post_process && post.post_location == material_post_process_location::before_bloom &&
              !contains(post.shader, "POST_PROCESS_DISPLAY") && contains(post.shader, "material_graph/fs_material_graph_post.sh"),
          "a post-process material runs at its Location");
    const uint32_t every_texture = material_scene_texture_color | material_scene_texture_depth | material_scene_texture_gbuffer0 |
                                   material_scene_texture_gbuffer1 | material_scene_texture_gbuffer2 | material_scene_texture_velocity |
                                   material_scene_texture_custom_mask | material_scene_texture_custom_depth;
    check(post.scene_textures == every_texture && post.samples_scene_neighbours, "the view textures read, one at another pixel");
    auto display = make_graph_with_output();
    set_material_graph_domain(display, material_domain::post_process);
    set_material_graph_setting(display.nodes[size_t(find_material_graph_output(display))], MATERIAL_POST_PROCESS_PRIORITY_SETTING, "3");
    const auto display_result = compile_material_graph(display);
    check(display_result.post_location == material_post_process_location::after_tonemapping && display_result.post_priority == 3 &&
              contains(display_result.shader, "#define POST_PROCESS_DISPLAY 1") && !contains(display_result.shader, "s.color ="),
          "After Tonemapping is the default; an unlinked Color keeps the scene's");
    check(display_result.scene_textures == 0 && !contains(display_result.shader, "POST_PROCESS_RUN_WHERE_MASK"),
          "a material without Run Where Mask runs everywhere and reads no mask");
    auto masked = display;
    set_material_graph_setting(masked.nodes[size_t(find_material_graph_output(masked))], MATERIAL_POST_PROCESS_MASK_SETTING, "3");
    const auto masked_result = compile_material_graph(masked);
    check(!masked_result.has_errors() && (masked_result.scene_textures & material_scene_texture_custom_mask) != 0 &&
              contains(masked_result.shader, "#define POST_PROCESS_RUN_WHERE_MASK 3") &&
              contains(masked_result.shader, "#define MG_READS_CUSTOM_MASK 1"),
          "Run Where Mask reads the post-process mask, which the pass then draws");
    set_material_graph_setting(masked.nodes[size_t(find_material_graph_output(masked))], MATERIAL_POST_PROCESS_MASK_SETTING, "900");
    check(contains(compile_material_graph(masked).shader, "#define POST_PROCESS_RUN_WHERE_MASK 255"),
          "a Run Where Mask past 255 is the largest mask value");
    const auto binding = make_material_graph_binding(decal);
    check(binding.domain == material_domain::decal && binding.decal_writes == decal.decal_writes && binding.decal_reads_surface,
          "the binding keeps the domain and what a decal writes");
    const auto post_binding = make_material_graph_binding(display_result);
    check(post_binding.post_location == material_post_process_location::after_tonemapping && post_binding.post_priority == 3,
          "the binding keeps where a post-process material runs");
    graph_material material;
    material.set_graph(make_decal_uv_graph());
    check(material.get_domain() == material_domain::decal && !material.casts_shadow(), "a decal material casts no shadow");
}

/// A value of several numbers on an input that takes one (a dynamic input, unlinked) reads its first number for every
/// component: the compile warns, and a single number or trailing zeros do not.
void test_dynamic_input_vector_values()
{
    std::printf("test_dynamic_input_vector_values\n");
    auto graph = make_graph_with_output();
    add_node(graph, "tint", "color_parameter");
    add_node(graph, "tinted", "multiply");
    link(graph, "tinted", "a", "tint.rgb");
    set_value(graph, "tinted", "b", math::vec4(0.3f, 1.0f, 0.4f, 0.0f));
    link(graph, "output", "base_color", "tinted");
    const auto vector_result = compile_material_graph(graph);
    check(has_diagnostic(vector_result, material_graph_severity::warning, "tinted", "b") &&
              contains(vector_result.shader, "vec3_splat(0.3)"),
          "a vector on a one-number input is read as its first number, with a warning");
    set_value(graph, "tinted", "b", math::vec4(2.0f, 0.0f, 0.0f, 0.0f));
    check(!has_diagnostic(compile_material_graph(graph), material_graph_severity::warning, "tinted", "b"),
          "a single number on such an input is no warning");
}

void test_examples(asset_manager* am, const fs::path& output_folder)
{
    std::printf("test_examples\n");
    shader_compile_batch batch(output_folder);
    const fs::path folder = fs::path(EDITOR_DATA_DIR) / EXAMPLES_FOLDER;
    size_t count = 0;
    fs::error_code ec;
    for(const auto& entry : fs::directory_iterator(folder, ec))
    {
        if(entry.path().extension() != GRAPH_EXTENSION)
        {
            continue;
        }
        ++count;
        const std::string name = entry.path().stem().string();
        material_graph graph;
        check(load_from_string(read_text(entry.path()), graph), name + " loads");
        material_graph_compile_options options;
        options.source_name = name;
        const auto result = compile_material_graph(graph, options);
        check(!result.has_errors(), name + " compiles without errors" + describe(result));
        const bool every_node_used = std::all_of(result.nodes.begin(),
                                                 result.nodes.end(),
                                                 [](const material_graph_node_info& info)
                                                 {
                                                     return info.is_used;
                                                 });
        check(every_node_used, name + " uses every node it has");
        material_graph_compile_options preview_options;
        preview_options.source_name = name;
        preview_options.is_preview = true;
        const auto preview = compile_material_graph(graph, preview_options);
        check(!preview.has_errors() && contains(preview.shader, "vec4 evaluate_preview(MaterialInputs i, float node)"),
              name + " has a preview shader" + describe(preview));
        if(am)
        {
            batch.add(name, result);
            batch.add(name + "_preview", preview);
        }
    }
    check(count >= 5, "the examples are found");
    const auto every_node = make_graph_of_every_node();
    const auto result = compile_material_graph(every_node);
    check(!result.has_errors(), "a graph of every node type compiles without errors" + describe(result));
    material_graph_compile_options preview_options;
    preview_options.is_preview = true;
    const auto preview = compile_material_graph(every_node, preview_options);
    size_t previewed = 0;
    for(size_t i = 0; i < every_node.nodes.size(); ++i)
    {
        previewed += has_material_graph_preview(every_node, preview, i) &&
                     contains(preview.shader, "MG_PREVIEW(" + std::to_string(i) + ".0, ")
                         ? 1
                         : 0;
    }
    const auto has_no_output = [](const material_graph_node& node)
    {
        const auto* def = find_material_node_def(node.type);
        return def != nullptr && def->outputs.empty();
    };
    const auto without_value = size_t(std::count_if(every_node.nodes.begin(), every_node.nodes.end(), has_no_output));
    check(previewed + without_value >= every_node.nodes.size() - count_reroutes(every_node),
          "every node with a value has its swatch: the output and Discard have none");
    check(contains(preview.shader, "#if BGFX_SHADER_LANGUAGE_HLSL && !BGFX_SHADER_LANGUAGE_DXIL") &&
              contains(preview.shader, "return mg_preview;"),
          "fxc selects a swatch's colour, as it cannot return early before derivatives; the others return");
    // The translucency pass's main with every node, lit and unlit, in each blend: the textures past its limit read
    // their defaults (reported), and the shader compiles on every renderer.
    std::vector<std::pair<std::string, material_graph_compile_result>> forward_results;
    for(const auto& [mode, model] : {std::pair{material_blend_mode::translucent, material_shading_model::default_lit},
                                     std::pair{material_blend_mode::premultiplied, material_shading_model::default_lit},
                                     std::pair{material_blend_mode::additive, material_shading_model::unlit},
                                     std::pair{material_blend_mode::modulate, material_shading_model::unlit}})
    {
        auto forward_graph = every_node;
        set_material_graph_blend_mode(forward_graph, mode);
        auto& output = forward_graph.nodes[size_t(find_material_graph_output(forward_graph))];
        set_material_graph_setting(output, MATERIAL_SHADING_MODEL_SETTING, get_material_shading_model_key(model));
        auto forward = compile_material_graph(forward_graph);
        check(forward.is_forward() && contains(forward.shader, "material_graph/fs_material_graph_forward.sh") &&
                  forward.textures.size() <= get_material_graph_max_textures(mode, model),
              std::string("every node compiles into the translucency pass's main as ") + get_material_blend_mode_key(mode) +
                  ", within its texture limit");
        forward_results.emplace_back(std::string("every_node_forward_") + get_material_blend_mode_key(mode), std::move(forward));
    }
    // The scene reads of the translucency pass: Refraction, Scene Color, Scene Depth and Depth Fade, lit and unlit, and
    // the order-independent variant.
    for(const auto& [model, order_independent] : {std::pair{material_shading_model::default_lit, false},
                                                  std::pair{material_shading_model::unlit, false},
                                                  std::pair{material_shading_model::default_lit, true}})
    {
        auto reads = make_graph_with_output();
        set_material_graph_blend_mode(reads, material_blend_mode::translucent);
        auto& output = reads.nodes[size_t(find_material_graph_output(reads))];
        set_material_graph_setting(output, MATERIAL_SHADING_MODEL_SETTING, get_material_shading_model_key(model));
        set_material_graph_setting(output, MATERIAL_ORDER_INDEPENDENT_SETTING, order_independent ? "on" : "off");
        // The order-independent one casts a dithered shadow too: its shadow caster variants compile with the scene reads.
        set_material_graph_setting(output, MATERIAL_CAST_SHADOW_SETTING, order_independent ? MATERIAL_CAST_SHADOW_DITHERED : "off");
        get_or_add_material_graph_input(output, MATERIAL_REFRACTION_PIN, math::vec4(1.33f)).value = math::vec4(1.33f);
        add_node(reads, "behind", MATERIAL_SCENE_TEXTURE_TYPE);
        set_material_graph_setting(reads.nodes.back(), MATERIAL_SCENE_TEXTURE_SOURCE_SETTING, "scene_color");
        add_node(reads, "edge", MATERIAL_DEPTH_FADE_TYPE);
        add_node(reads, "deep", MATERIAL_SCENE_TEXTURE_TYPE);
        set_material_graph_setting(reads.nodes.back(), MATERIAL_SCENE_TEXTURE_SOURCE_SETTING, "scene_depth");
        link(reads, "output", "emissive", "behind.rgb");
        link(reads, "output", "opacity_mask", "edge");
        link(reads, "output", "roughness", "deep.r");
        auto compiled = compile_material_graph(reads);
        check(!compiled.has_errors() && compiled.order_independent == order_independent &&
                  compiled.casts_forward_shadow == order_independent &&
                  contains(compiled.shader, "#if SHADOW_CASTER") == order_independent,
              "a translucent surface reads and bends the scene behind it" + describe(compiled));
        forward_results.emplace_back(std::string("forward_scene_reads_") + get_material_shading_model_key(model) +
                                         (order_independent ? "_oit" : ""),
                                     std::move(compiled));
        if(model == material_shading_model::default_lit && !order_independent)
        {
            // The path tracer's hits of a see-through surface: its blend and Opacity, nothing of the scene behind it.
            material_graph_compile_options path_hit;
            path_hit.is_path_hit = true;
            auto traced = compile_material_graph(reads, path_hit);
            check(!traced.has_errors() && traced.scene_textures == 0 && contains(traced.shader, "#define MATERIAL_FORWARD 1") &&
                      !contains(traced.shader, "#define MATERIAL_REFRACTION") &&
                      contains(traced.shader, get_material_graph_path_hit_main_include()),
                  "a see-through surface's path hit shader keeps its blend and reads nothing behind it" + describe(traced));
            forward_results.emplace_back("forward_path_hit", std::move(traced));
        }
    }
    // Particle surfaces: the particle nodes lit and unlit, with their velocity variant; every node as a particle
    // surface; and the scene reads (Scene Color, Depth Fade, Refraction) of a lit and an unlit one.
    for(const auto model : {material_shading_model::default_lit, material_shading_model::unlit})
    {
        const std::string model_key = get_material_shading_model_key(model);
        auto sprite = make_particle_graph(material_blend_mode::translucent, model);
        set_material_graph_setting(sprite.nodes[size_t(find_material_graph_output(sprite))], MATERIAL_WRITE_VELOCITY_SETTING, MATERIAL_SETTING_ON);
        auto sprite_result = compile_material_graph(sprite);
        check(!sprite_result.has_errors() && sprite_result.particle_use && sprite_result.writes_velocity,
              "a particle surface with its velocity compiles without errors" + describe(sprite_result));
        forward_results.emplace_back("particle_nodes_" + model_key, std::move(sprite_result));

        auto every_particle_node = every_node;
        set_material_graph_blend_mode(every_particle_node, material_blend_mode::premultiplied);
        set_material_graph_setting(every_particle_node.nodes[size_t(find_material_graph_output(every_particle_node))],
                                   MATERIAL_SHADING_MODEL_SETTING,
                                   model_key);
        set_material_graph_particle_use(every_particle_node, true);
        auto every_particle_result = compile_material_graph(every_particle_node);
        check(every_particle_result.particle_use && every_particle_result.textures.size() <= get_material_graph_particle_max_textures(model),
              "every node compiles into the particle main, within a particle's texture limit");
        forward_results.emplace_back("every_node_particle_" + model_key, std::move(every_particle_result));

        auto bending = make_graph_with_output();
        set_material_graph_blend_mode(bending, material_blend_mode::translucent);
        auto& output = bending.nodes[size_t(find_material_graph_output(bending))];
        set_material_graph_setting(output, MATERIAL_SHADING_MODEL_SETTING, model_key);
        set_material_graph_particle_use(bending, true);
        get_or_add_material_graph_input(output, MATERIAL_REFRACTION_PIN, math::vec4(1.2f)).value = math::vec4(1.2f);
        add_node(bending, "behind", MATERIAL_SCENE_TEXTURE_TYPE);
        set_material_graph_setting(bending.nodes.back(), MATERIAL_SCENE_TEXTURE_SOURCE_SETTING, "scene_color");
        add_node(bending, "edge", MATERIAL_DEPTH_FADE_TYPE);
        add_node(bending, "tint", "vertex_color");
        add_node(bending, "soft", "multiply");
        link(bending, "soft", "a", "edge");
        link(bending, "soft", "b", "tint.a");
        link(bending, "output", "emissive", "behind.rgb");
        link(bending, "output", "opacity_mask", "soft");
        auto bending_result = compile_material_graph(bending);
        check(!bending_result.has_errors() && bending_result.particle_use &&
                  (bending_result.scene_textures & (material_scene_texture_color | material_scene_texture_depth)) ==
                      (material_scene_texture_color | material_scene_texture_depth),
              "a particle surface reads and bends the scene behind it" + describe(bending_result));
        forward_results.emplace_back("particle_scene_reads_" + model_key, std::move(bending_result));
    }
    if(am)
    {
        for(const auto& [name, forward] : forward_results)
        {
            batch.add(name, forward);
        }
        batch.add("every_node", result);
        batch.add("every_node_preview", preview);
        material_graph_compile_options path_hit;
        path_hit.is_path_hit = true;
        const auto every_node_path_hit = compile_material_graph(every_node, path_hit);
        const auto standard_path_hit = compile_material_graph(make_standard_material_graph({}), path_hit);
        for(const auto* path_hit_result : {&every_node_path_hit, &standard_path_hit})
        {
            check(!path_hit_result->has_errors() && path_hit_result->vertex_shader.empty() &&
                      contains(path_hit_result->shader, get_material_graph_path_hit_main_include()),
                  "a path hit shader includes its main and has no vertex shader" + describe(*path_hit_result));
        }
        check(has_same_parameters_and_textures(make_material_graph_binding(every_node_path_hit), make_material_graph_binding(result)),
              "a path hit shader reads the parameters and textures where the material binds them for its G-buffer shader");
        // The G-buffer's Discard nodes clip before the surface's channels are worked out; a path hit's mark the surface
        // they clip once the channels are there, as its coverage.
        const auto first_discard = [](const std::string& shader) { return shader.find("mg_discard_if("); };
        const auto last_surface_assignment = [](const std::string& shader) { return shader.rfind("\ts."); };
        check(first_discard(result.shader) != std::string::npos &&
                  first_discard(result.shader) < result.shader.find("\ts.") &&
                  first_discard(every_node_path_hit.shader) > last_surface_assignment(every_node_path_hit.shader),
              "a G-buffer shader clips before its surface, a path hit shader after it");
        batch.add("every_node_path_hit", every_node_path_hit);
        batch.add("standard_path_hit", standard_path_hit);
        const auto vertex_every_node = compile_material_graph(make_vertex_graph_of_every_node());
        check(!vertex_every_node.has_errors() && vertex_every_node.uses_world_position_offset,
              "a graph of every node a vertex runs moves the vertices without errors" + describe(vertex_every_node));
        batch.add("vertex_every_node", vertex_every_node);
        material_graph_compile_options low;
        low.quality = material_graph_quality::low;
        batch.add("every_node_low", compile_material_graph(every_node, low));
        batch.add("wave_offset", compile_material_graph(make_wave_offset_graph()));
        {
            // Lit particles that reflect light by values of their own: a Roughness and a Metallic, the specular
            // workflow's Glossiness, and a Premultiplied surface with a Normal: the particle main's reflected light.
            auto glossy_particle = make_matte_particle_graph();
            set_value(glossy_particle, "output", MATERIAL_ROUGHNESS_PIN, math::vec4(0.2f, 0.0f, 0.0f, 0.0f));
            set_value(glossy_particle, "output", MATERIAL_METALLIC_PIN, math::vec4(1.0f, 0.0f, 0.0f, 0.0f));
            batch.add("particle_glossy", compile_material_graph(glossy_particle));
            auto polished_particle = make_matte_particle_graph();
            set_material_graph_setting(polished_particle.nodes[size_t(find_material_graph_output(polished_particle))],
                                       MATERIAL_WORKFLOW_SETTING,
                                       MATERIAL_WORKFLOW_SPECULAR);
            set_value(polished_particle, "output", MATERIAL_GLOSSINESS_PIN, math::vec4(0.8f, 0.0f, 0.0f, 0.0f));
            const auto polished_result = compile_material_graph(polished_particle);
            check(contains(polished_result.shader, "#define MATERIAL_PARTICLE_SPECULAR 1") &&
                      contains(polished_result.shader, "MATERIAL_SPECULAR_WORKFLOW"),
                  "the specular workflow's Glossiness asks for the reflected light");
            batch.add("particle_polished", polished_result);
            auto bumped_particle = make_matte_particle_graph();
            set_material_graph_blend_mode(bumped_particle, material_blend_mode::premultiplied);
            set_value(bumped_particle, "output", MATERIAL_ROUGHNESS_PIN, math::vec4(0.3f, 0.0f, 0.0f, 0.0f));
            add_node(bumped_particle, "bump", "normal_map");
            link(bumped_particle, "output", "normal", "bump");
            batch.add("particle_bumped_premultiplied", compile_material_graph(bumped_particle));
        }
        auto vertex_attributes = make_vertex_attribute_graph();
        batch.add("vertex_attributes", compile_material_graph(vertex_attributes));
        link(vertex_attributes, "output", "world_position_offset", "");
        batch.add("vertex_attributes_unmoved", compile_material_graph(vertex_attributes));
        standard_surface painted;
        painted.multiply_vertex_color = true;
        batch.add("standard_vertex_color", compile_material_graph(make_standard_material_graph(painted)));
        batch.add("standard_mapped", compile_material_graph(make_mapped_standard_graph()));
        batch.add("standard_specular", compile_material_graph(make_specular_standard_graph()));
        standard_surface blended;
        blended.alpha = alpha_mode::blend;
        batch.add("standard_translucent", compile_material_graph(make_standard_material_graph(blended)));
        add_domain_shaders(batch);
    }
    test_shipped_particle_materials(am ? &batch : nullptr);
    test_shipped_strip_material(am ? &batch : nullptr);
    if(am)
    {
        batch.check_all(*am);
    }
}

/// A graph reading @p count nodes of @p type through a chain of Adds into the base color; the nodes are
/// "<prefix>0", "<prefix>1"... in the graph's order.
auto make_summed_graph(const std::string& type, const std::string& output, uint32_t count, const std::string& prefix)
    -> material_graph
{
    auto graph = make_graph_with_output();
    std::string previous;
    for(uint32_t i = 0; i < count; ++i)
    {
        const std::string id = prefix + std::to_string(i);
        add_node(graph, id, type);
        const std::string read = make_material_graph_link(id, output);
        if(previous.empty())
        {
            previous = read;
            continue;
        }
        const std::string sum = "sum_" + id;
        add_node(graph, sum, "add");
        link(graph, sum, "a", previous);
        link(graph, sum, "b", read);
        previous = sum;
    }
    link(graph, "output", "base_color", previous);
    return graph;
}

void test_binding_limits()
{
    std::printf("test_binding_limits\n");
    const auto textures = compile_material_graph(make_summed_graph("texture_sample", "rgb", MATERIAL_GRAPH_MAX_TEXTURES + 1, "tex_"));
    check(textures.textures.size() == MATERIAL_GRAPH_MAX_TEXTURES, "a material binds at most the most textures");
    check(has_diagnostic(textures, material_graph_severity::error, "tex_" + std::to_string(MATERIAL_GRAPH_MAX_TEXTURES)),
          "the texture past the limit is an error");
    bool is_bound_by_index = true;
    std::set<uint32_t> stages;
    for(uint32_t i = 0; i < uint32_t(textures.textures.size()); ++i)
    {
        const auto& texture = textures.textures[i];
        is_bound_by_index = is_bound_by_index && texture.sampler == get_material_graph_sampler_name(i) &&
                            texture.stage == get_material_graph_texture_stage(i);
        stages.insert(texture.stage);
    }
    check(is_bound_by_index, "each texture's sampler and stage follow its index");
    check(stages.size() == textures.textures.size() && stages.count(SKINNING_PALETTE_STAGE) == 0 &&
              *stages.rbegin() < 16,
          "the stages are distinct, within bgfx's 16 and clear of the skinning palette's");
    check(get_material_graph_texture_stage(SKINNING_PALETTE_STAGE - 1) == SKINNING_PALETTE_STAGE - 1 &&
              get_material_graph_texture_stage(SKINNING_PALETTE_STAGE) == SKINNING_PALETTE_STAGE + 1,
          "the stage after the palette's takes over from it");
    check(contains(textures.shader, "SAMPLER2D(s_mg_texture7, 8);"), "the shader declares the samplers at their stages");
    const auto parameters = compile_material_graph(
        make_summed_graph("vector_parameter", "xyzw", MATERIAL_GRAPH_MAX_PARAMETER_REGISTERS + 1, "vector_"));
    check(parameters.parameter_registers == MATERIAL_GRAPH_MAX_PARAMETER_REGISTERS, "the registers stop at the limit");
    check(parameters.parameters.size() == MATERIAL_GRAPH_MAX_PARAMETER_REGISTERS, "only the parameters within it are bound");
    check(has_diagnostic(parameters,
                         material_graph_severity::error,
                         "vector_" + std::to_string(MATERIAL_GRAPH_MAX_PARAMETER_REGISTERS)),
          "the parameter past the limit is an error");
}

/// A Vector Parameter into the base color and two Scalar Parameters into roughness and metallic.
auto make_binding_graph() -> material_graph
{
    auto graph = make_graph_with_output();
    add_node(graph, "tint", "vector_parameter");
    set_value(graph, "tint", "value", math::vec4(0.1f, 0.2f, 0.3f, 0.4f));
    add_node(graph, "shine", "scalar_parameter");
    set_value(graph, "shine", "value", math::vec4(0.75f));
    add_node(graph, "metal", "scalar_parameter");
    set_value(graph, "metal", "value", math::vec4(0.25f));
    link(graph, "output", "base_color", "tint.xyz");
    link(graph, "output", "roughness", "shine");
    link(graph, "output", "metallic", "metal");
    return graph;
}

/// A compiled material binds what the compile of its code laid out: loading one compiles nothing, and a material cooked
/// at Low loads with the Low binding, which a compile at High could not give. A copy (an instance) takes it too.
void test_compiled_quality_binding()
{
    std::printf("test_compiled_quality_binding\n");
    auto graph = make_binding_graph();
    add_node(graph, "detail", "scalar_parameter");
    set_value(graph, "detail", "value", math::vec4(0.5f));
    add_node(graph, "grain", "texture_sample");
    add_node(graph, "quality", "quality_switch");
    link(graph, "quality", "high", "grain.r");
    link(graph, "quality", "low", "detail");
    link(graph, "output", "ambient_occlusion", "quality");
    material_graph_compile_options low_options;
    low_options.quality = material_graph_quality::low;
    const auto low = compile_material_graph(graph, low_options);
    const auto high = compile_material_graph(graph);
    check(!low.has_errors() && !high.has_errors() && high.textures.size() == 1 && low.textures.empty() &&
              low.parameters.size() == high.parameters.size() + 1,
          "the Low branch reads a parameter and no texture, the High branch a texture" + describe(low));

    auto cooked = std::make_shared<graph_material>();
    cooked->set_graph(graph);
    cooked->set_compiled_code("low code", make_material_graph_binding(low));
    check(cooked->find_parameter("detail") != nullptr && cooked->get_textures().empty(), "the cooked material binds the Low layout");
    const fs::path file = temp_path("unravel_compiled_quality_binding.mat");
    std::shared_ptr<material> saved = cooked;
    save_to_file_bin(file.string(), saved);
    std::shared_ptr<material> loaded;
    load_from_file_bin(file.string(), loaded);
    fs::error_code ec;
    fs::remove(file, ec);
    const auto loaded_graph = safe_pointer_cast<graph_material>(loaded);
    check(loaded_graph && loaded_graph->get_shader_hash() == "low code" && loaded_graph->get_graph() == graph,
          "the compiled file keeps the graph and the hash of the code it was cooked with");
    check(loaded_graph && loaded_graph->find_parameter("detail") != nullptr && loaded_graph->get_textures().empty() &&
              loaded_graph->get_parameter_registers() == make_material_graph_parameter_registers(low),
          "loading it binds the Low layout it was saved with, not a compile of the graph at High");

    graph_material instance;
    instance.set_graph(make_graph_with_output());
    if(loaded_graph)
    {
        copy_material_values(*loaded_graph, instance);
    }
    check(instance.get_shader_hash() == "low code" && instance.find_parameter("detail") != nullptr && instance.get_textures().empty(),
          "a copy of it binds the same Low layout");
    check(instance.set_parameter("detail", math::vec4(0.9f)) && !instance.set_parameter("missing", math::vec4(0.0f)),
          "so values set by name reach the Low code's parameters");
}

void test_opacity_mask_shadows()
{
    std::printf("test_opacity_mask_shadows\n");
    const auto plain = compile_material_graph(make_binding_graph());
    check(!plain.uses_opacity_mask && !contains(plain.shader, "SHADOW_CASTER"), "a graph that does not clip has no shadow casters");
    auto textured = make_binding_graph();
    add_node(textured, "leaf", "texture_sample");
    link(textured, "output", "opacity_mask", "leaf.a");
    const auto masked = compile_material_graph(textured);
    check(masked.uses_opacity_mask && !masked.is_opacity_mask_animated, "a texture's alpha clips, and holds still");
    check(contains(masked.shader, "shadow_vsm_linear   SHADOW_CASTER PACK_VSM LINEAR") &&
              contains(masked.shader, "#if SHADOW_CASTER\n#include \"material_graph/fs_material_graph_shadow.sh\""),
          "a graph that clips has the four shadow casters, and their main");
    auto constant = make_graph_with_output();
    set_value(constant, "output", "opacity_mask", math::vec4(0.2f));
    check(compile_material_graph(constant).uses_opacity_mask, "a constant mask below one clips too");
    auto timed = textured;
    add_node(timed, "clock", "time");
    add_node(timed, "wave", "sine");
    link(timed, "wave", "in", "clock");
    add_node(timed, "fade", "multiply");
    link(timed, "fade", "a", "leaf.a");
    link(timed, "fade", "b", "wave");
    link(timed, "output", "opacity_mask", "fade");
    check(compile_material_graph(timed).is_opacity_mask_animated, "a mask that reads the time changes by itself");
    auto rim = make_graph_with_output();
    add_node(rim, "rim", "fresnel");
    link(rim, "output", "opacity_mask", "rim");
    check(compile_material_graph(rim).is_opacity_mask_animated, "so does one that reads the view");
    auto timed_color = textured;
    add_node(timed_color, "clock", "time");
    link(timed_color, "output", "emissive", "clock");
    check(!compile_material_graph(timed_color).is_opacity_mask_animated, "time read only by other channels leaves the mask still");
    graph_material mat;
    mat.set_graph(timed);
    check(mat.uses_opacity_mask() && mat.is_opacity_mask_animated(), "a graph material keeps both");
}

void test_world_position_offset()
{
    std::printf("test_world_position_offset\n");
    const auto plain = compile_material_graph(make_binding_graph());
    check(!plain.uses_world_position_offset && plain.vertex_shader.empty(), "a graph without an offset has no vertex shader");
    const auto graph = make_wave_offset_graph();
    const auto result = compile_material_graph(graph);
    check(!result.has_errors() && result.uses_world_position_offset && result.is_world_position_offset_animated,
          "an offset reading the time moves the vertices, and animates" + describe(result));
    check(contains(result.vertex_shader, "void evaluate_vertex(MaterialInputs i, inout MaterialVertex s)") &&
              contains(result.vertex_shader, "\ts.world_position_offset = ") &&
              contains(result.vertex_shader, "#include \"material_graph/vs_material_graph.sh\"") &&
              contains(result.vertex_shader, "velocity_skinned_baked_instanced_textures"),
          "its vertex shader computes the offset, with the G-buffer and velocity variants");
    check(!contains(result.vertex_shader, "\nclustered"), "but none for clusters, whose bounds a moved vertex may leave");
    check(contains(result.vertex_shader, "velocity_morph ") && contains(result.vertex_shader, "velocity_skinned_morph ") &&
              contains(result.vertex_shader, "velocity_skinned_morph_textures") && contains(result.vertex_shader, "vec3 a_texcoord7"),
          "a morphed model's velocity variants read last frame's deformed positions");
    check(contains(result.vertex_shader, "velocity_foliage                          VELOCITY FOLIAGE") &&
              contains(result.vertex_shader, "velocity_foliage_textures                 VELOCITY FOLIAGE SHADER_BUFFER_TEXTURES") &&
              graph_material_programs::get_velocity_variant("foliage") == "velocity_foliage",
          "a plant drawn with it writes its motion through the foliage velocity variants");
    check(!contains(result.shader, "world_position_offset") && contains(result.shader, "shadow_vsm_linear   SHADOW_CASTER PACK_VSM LINEAR"),
          "the fragment shader has nothing of it, and the shadow casters, as the shadow moves too");
    check(contains(result.vertex_shader, "mg_texture2D(") && contains(result.vertex_shader, "mg_custom_n_shape") &&
              !contains(result.vertex_shader, "dFdx") && !contains(result.vertex_shader, "mg_custom_n_tint"),
          "the vertex shader reads the texture and the Custom function the offset reads, and no other");
    check(contains(result.shader, "n_spread") && contains(result.vertex_shader, "n_spread") && !contains(result.shader, "n_lift"),
          "a node feeding both stages is computed in each, one feeding the offset alone in the vertex shader alone");
    const auto warnings = std::count_if(result.diagnostics.begin(),
                                        result.diagnostics.end(),
                                        [](const material_graph_diagnostic& diagnostic)
                                        {
                                            return diagnostic.node_id == "spread";
                                        });
    check(warnings == 1, "a node's problem is told once though both stages read it" + describe(result));
    check(std::abs(result.max_world_position_offset - 0.4f) < 0.0001f, "Max Offset is what the bounds grow by");
    auto still = make_graph_with_output();
    set_value(still, "output", "world_position_offset", math::vec4(0.0f, 0.0f, 0.5f, 0.0f));
    set_material_graph_setting(still.nodes[size_t(find_material_graph_output(still))], "max_world_position_offset", "-2");
    const auto lifted = compile_material_graph(still);
    check(lifted.uses_world_position_offset && !lifted.is_world_position_offset_animated && lifted.max_world_position_offset == 0.0f,
          "a constant offset moves the vertices and holds still; Max Offset is never below zero");
    auto flat = make_graph_with_output();
    add_node(flat, "bump", "normal_map");
    link(flat, "output", "world_position_offset", "bump");
    const auto bumped = compile_material_graph(flat);
    check(has_diagnostic(bumped, material_graph_severity::error, "bump") && !bumped.uses_world_position_offset && bumped.vertex_shader.empty(),
          "a Normal Map cannot feed the offset: an error, and nothing moves");
    auto screen = make_graph_with_output();
    add_node(screen, "spot", "screen_position");
    add_node(screen, "rise", "append");
    link(screen, "rise", "a", "spot");
    link(screen, "output", "world_position_offset", "rise");
    const auto screened = compile_material_graph(screen);
    check(has_diagnostic(screened, material_graph_severity::warning, "spot") && screened.uses_world_position_offset,
          "a Screen Position in the offset reads the middle of the view, with a warning");
    graph_material mat;
    mat.set_graph(graph);
    check(mat.uses_world_position_offset() && mat.is_world_position_offset_animated() && mat.draws_own_shadow() &&
              mat.is_shadow_animated() && std::abs(mat.get_max_world_position_offset() - 0.4f) < 0.0001f,
          "a graph material keeps it all, and draws its own shadow");
    check(graph_material::has_offset_bounds() && graph_material::has_animated_shadows(),
          "it counts among the materials growing bounds, and those whose shadow animates");
    auto copy = std::make_unique<graph_material>(mat);
    check(!mat.has_unbounded_shadow() && !graph_material::has_unbounded_shadows(), "its shadow stays within the grown bounds");
    auto unbounded = graph;
    set_material_graph_setting(unbounded.nodes[size_t(find_material_graph_output(unbounded))], "max_world_position_offset", "0");
    mat.set_graph(unbounded);
    check(mat.has_unbounded_shadow() && graph_material::has_unbounded_shadows() && !copy->has_unbounded_shadow(),
          "without a Max Offset its shadow may lie anywhere");
    mat.set_graph(make_binding_graph());
    check(graph_material::has_offset_bounds() && copy->uses_world_position_offset(), "and so does a copy, once the original moves nothing");
}

void test_graph_material_binding()
{
    std::printf("test_graph_material_binding\n");
    graph_material mat;
    check(find_material_graph_output(mat.get_graph()) >= 0, "a new graph material has a surface output");
    const auto revision = mat.get_revision();
    mat.set_graph(make_binding_graph());
    check(mat.get_revision() != revision, "a new graph counts as an edit of the material");
    const auto& registers = mat.get_parameter_registers();
    check(registers.size() == 2, "a vector and two scalars take two registers");
    check(registers.size() == 2 && registers[0] == math::vec4(0.1f, 0.2f, 0.3f, 0.4f), "the vector's default fills its register");
    check(registers.size() == 2 && registers[1].x == 0.75f && registers[1].y == 0.25f,
          "the scalars' defaults share the next register in the graph's order");
    check(mat.get_textures().empty(), "a graph without texture nodes binds none");
    check(mat.get_cull_type() == cull_type::counter_clockwise, "a graph material draws one side by default");
    auto two_sided = make_binding_graph();
    set_material_graph_setting(two_sided.nodes[size_t(find_material_graph_output(two_sided))], "two_sided", "on");
    mat.set_graph(two_sided);
    check(mat.get_cull_type() == cull_type::none, "Two Sided draws both faces");
}

void test_flow_nodes()
{
    std::printf("test_flow_nodes\n");
    auto graph = make_graph_with_output();
    add_node(graph, "red", "vector3");
    set_value(graph, "red", "value", math::vec4(1.0f, 0.0f, 0.0f, 0.0f));
    add_node(graph, "blue", "vector3");
    set_value(graph, "blue", "value", math::vec4(0.0f, 0.0f, 1.0f, 0.0f));
    add_node(graph, "pick", "static_switch");
    link(graph, "pick", "true", "red");
    link(graph, "pick", "false", "blue");
    link(graph, "output", "base_color", "pick");
    auto result = compile_material_graph(graph);
    const int blue = find_material_graph_node(graph, "blue");
    check(!result.has_errors() && contains(result.shader, "s.base_color = vec3(1.0, 0.0, 0.0);"), "a Static Switch passes True on by default");
    check(!result.nodes[size_t(blue)].is_used, "its other branch is not in the code");
    set_material_graph_setting(graph.nodes[size_t(find_material_graph_node(graph, "pick"))], "value", "false");
    result = compile_material_graph(graph);
    check(contains(result.shader, "s.base_color = vec3(0.0, 0.0, 1.0);"), "and False when Value says so");
    auto reroutes = make_graph_with_output();
    add_node(reroutes, "tint", "vector3");
    set_value(reroutes, "tint", "value", math::vec4(0.25f, 0.5f, 0.75f, 0.0f));
    add_node(reroutes, "declare", "named_reroute_declaration");
    set_material_graph_setting(reroutes.nodes.back(), "name", "Tint");
    link(reroutes, "declare", "in", "tint");
    add_node(reroutes, "use", "named_reroute");
    set_material_graph_setting(reroutes.nodes.back(), "name", "Tint");
    link(reroutes, "output", "base_color", "use");
    result = compile_material_graph(reroutes);
    check(!result.has_errors() && contains(result.shader, "s.base_color = vec3(0.25, 0.5, 0.75);"), "a Named Reroute Usage reads its declaration");
    check(!check_material_graph_link(reroutes, "tint", "xyz", "use", "in").empty(), "a usage's hidden input takes no link");
    set_material_graph_setting(reroutes.nodes.back(), "name", "Nothing");
    check(has_diagnostic(compile_material_graph(reroutes), material_graph_severity::error, "use"), "a usage naming no declaration is an error");
    set_material_graph_setting(reroutes.nodes.back(), "name", "Tint");
    add_node(reroutes, "declare_again", "named_reroute_declaration");
    set_material_graph_setting(reroutes.nodes.back(), "name", "Tint");
    check(has_diagnostic(compile_material_graph(reroutes), material_graph_severity::error, "declare_again"), "two declarations of one name are an error");
    auto custom = make_graph_with_output();
    add_node(custom, "uv", "texcoord");
    add_node(custom, "wave", "custom");
    set_material_graph_setting(custom.nodes.back(), "output", "float");
    set_material_graph_setting(custom.nodes.back(), "code", "float w = sin(a.x * 10.0 + i.time);\nreturn w * 0.5 + 0.5;");
    link(custom, "wave", "a", "uv.uv");
    link(custom, "output", "opacity_mask", "wave");
    result = compile_material_graph(custom);
    check(!result.has_errors() && contains(result.shader, "float mg_custom_") && contains(result.shader, "(MaterialInputs i, vec2 a, float b, float c, float d)") &&
              contains(result.shader, "\tfloat w = sin(a.x * 10.0 + i.time);"),
          "a Custom node is a function of its inputs, each as wide as its link, returning its Output type");
    check(result.uses_opacity_mask && result.is_opacity_mask_animated, "reading the time in it makes a mask animated");
    auto triplanar = make_graph_with_output();
    add_node(triplanar, "rock", "triplanar_sample");
    link(triplanar, "output", "base_color", "rock.rgb");
    result = compile_material_graph(triplanar);
    check(result.textures.size() == 1 && contains(result.shader, "mg_triplanar(s_mg_texture0, i.world_position * 1.0, i.vertex_normal, 4.0, i.mip_bias)"),
          "a Triplanar Sample reads a texture of the material along the world axes");
}

/// A function scaling its Value input by its own Gain parameter, with a Named Reroute inside.
auto make_gain_function() -> material_graph
{
    material_graph function;
    add_node(function, "value", "function_input");
    set_material_graph_setting(function.nodes.back(), "name", "Value");
    set_material_graph_setting(function.nodes.back(), "type", "vec3");
    set_value(function, "value", "default", math::vec4(0.5f));
    add_node(function, "gain", "scalar_parameter");
    set_material_graph_setting(function.nodes.back(), "name", "Gain");
    set_value(function, "gain", "value", math::vec4(2.0f));
    add_node(function, "scaled", "multiply");
    link(function, "scaled", "a", "value");
    link(function, "scaled", "b", "gain");
    add_node(function, "keep", "named_reroute_declaration");
    set_material_graph_setting(function.nodes.back(), "name", "Scaled");
    link(function, "keep", "in", "scaled");
    add_node(function, "use", "named_reroute");
    set_material_graph_setting(function.nodes.back(), "name", "Scaled");
    add_node(function, "result", "function_output");
    set_material_graph_setting(function.nodes.back(), "name", "Result");
    link(function, "result", "in", "use");
    return function;
}

void test_material_functions()
{
    std::printf("test_material_functions\n");
    const auto gain = std::make_shared<material_graph>(make_gain_function());
    material_graph_compile_options options;
    options.resolve_function = [&gain](const std::string& key) -> std::shared_ptr<const material_graph>
    {
        return key == "app:/data/gain.mgraph" ? gain : nullptr;
    };
    check(is_material_function_graph(*gain) && get_material_function_interface(*gain).inputs.size() == 1,
          "a graph of Function Inputs and Outputs is a function with its pins");
    auto graph = make_graph_with_output();
    add_node(graph, "red", "vector3");
    set_value(graph, "red", "value", math::vec4(1.0f, 0.0f, 0.0f, 0.0f));
    add_node(graph, "first", "material_function");
    set_material_graph_setting(graph.nodes.back(), "function", "app:/data/gain.mgraph");
    link(graph, "first", "in0", "red");
    add_node(graph, "second", "material_function");
    set_material_graph_setting(graph.nodes.back(), "function", "app:/data/gain.mgraph");
    set_value(graph, "second", "in0", math::vec4(0.25f));
    link(graph, "output", "base_color", "first.out0");
    link(graph, "output", "emissive", "second.out0");
    auto result = compile_material_graph(graph, options);
    check(!result.has_errors(), "two calls of a function compile" + describe(result));
    check(result.functions.size() == 1 && result.functions.front() == "app:/data/gain.mgraph", "the result names the function once");
    check(result.parameters.size() == 1 && result.parameters.front().name == "Gain", "the calls share the parameter of one name");
    check(contains(result.shader, "vec3(1.0, 0.0, 0.0)") && contains(result.shader, "vec3_splat(0.25)"),
          "a linked pin feeds the function's input, a value its default");
    check(result.nodes.size() == graph.nodes.size() && result.nodes[size_t(find_material_graph_node(graph, "first"))].type == material_value_type::float3,
          "the result describes the graph's own nodes; a call is as wide as its first output");
    auto missing = graph;
    set_material_graph_setting(missing.nodes[size_t(find_material_graph_node(missing, "second"))], "function", "app:/data/none.mgraph");
    check(has_diagnostic(compile_material_graph(missing, options), material_graph_severity::error, "second"), "a missing function is an error on its call");
    auto broken = std::make_shared<material_graph>(make_gain_function());
    link(*broken, "scaled", "b", "nothing");
    material_graph_compile_options broken_options;
    broken_options.resolve_function = [&broken](const std::string&) -> std::shared_ptr<const material_graph>
    {
        return broken;
    };
    const auto broken_result = compile_material_graph(graph, broken_options);
    const bool names_inner = std::any_of(broken_result.diagnostics.begin(),
                                         broken_result.diagnostics.end(),
                                         [](const material_graph_diagnostic& diagnostic)
                                         {
                                             return diagnostic.node_id == "first" && contains(diagnostic.message, "scaled");
                                         });
    check(names_inner, "a problem inside a function is told on the call, naming the function's node");
    auto loop = std::make_shared<material_graph>(make_gain_function());
    add_node(*loop, "again", "material_function");
    set_material_graph_setting(loop->nodes.back(), "function", "app:/data/loop.mgraph");
    material_graph_compile_options loop_options;
    loop_options.resolve_function = [&loop](const std::string&) -> std::shared_ptr<const material_graph>
    {
        return loop;
    };
    auto calls_loop = make_graph_with_output();
    add_node(calls_loop, "outer", "material_function");
    set_material_graph_setting(calls_loop.nodes.back(), "function", "app:/data/loop.mgraph");
    link(calls_loop, "output", "base_color", "outer.out0");
    check(has_diagnostic(compile_material_graph(calls_loop, loop_options), material_graph_severity::error, "outer"), "a function calling itself is an error");
    auto nesting = std::make_shared<material_graph>();
    add_node(*nesting, "value", "function_input");
    add_node(*nesting, "inner", "material_function");
    set_material_graph_setting(nesting->nodes.back(), "function", "app:/data/gain.mgraph");
    link(*nesting, "inner", "in0", "value");
    add_node(*nesting, "result", "function_output");
    link(*nesting, "result", "in", "inner.out0");
    material_graph_compile_options nested_options;
    nested_options.resolve_function = [&](const std::string& key) -> std::shared_ptr<const material_graph>
    {
        return key == "app:/data/nest.mgraph" ? nesting : gain;
    };
    auto nested = make_graph_with_output();
    add_node(nested, "outer", "material_function");
    set_material_graph_setting(nested.nodes.back(), "function", "app:/data/nest.mgraph");
    link(nested, "output", "base_color", "outer.out0");
    result = compile_material_graph(nested, nested_options);
    check(!result.has_errors() && result.functions.size() == 2, "a function calls a function" + describe(result));
    const auto alone = compile_material_graph(*gain, options);
    check(!alone.has_errors() && contains(alone.shader, "s.base_color = "), "a function compiled alone shows its first output");
    // Copies in the graph material: the file at first, the copy once it is gone.
    const fs::path folder = fs::resolve_protocol("app:/data/material_graph_tests");
    fs::error_code ec;
    fs::create_directories(folder, ec);
    const std::string key = "app:/data/material_graph_tests/gain.mgraph";
    save_to_file(fs::resolve_protocol(key).string(), *gain);
    auto calls = make_graph_with_output();
    add_node(calls, "call", "material_function");
    set_material_graph_setting(calls.nodes.back(), "function", key);
    link(calls, "output", "base_color", "call.out0");
    graph_material mat;
    mat.set_graph(calls);
    check(mat.copy_functions() && mat.get_functions().count(key) == 1 && mat.find_parameter("Gain"), "a graph material copies the functions it calls");
    // Written as the compiler writes a compiled material.
    std::stringstream stream(std::ios::in | std::ios::out | std::ios::binary);
    serialization::write_binary(stream, [&](auto& ar) { try_save(ar, ser20::make_nvp("material", mat)); });
    fs::remove(fs::resolve_protocol(key), ec);
    graph_material loaded;
    serialization::read_binary(stream, [&](auto& ar) { return try_load(ar, ser20::make_nvp("material", loaded)); });
    check(loaded.get_functions().count(key) == 1 && loaded.find_parameter("Gain") != nullptr,
          "the compiled material keeps the copies, and binds with them once the file is gone");
}

void test_graph_material_values()
{
    std::printf("test_graph_material_values\n");
    graph_material mat;
    mat.set_graph(make_binding_graph());
    check(mat.get_parameters().size() == 3 && mat.find_parameter("shine") != nullptr, "the parameters are listed by name");
    check(!mat.set_parameter("nothing", math::vec4(1.0f)), "a name the graph lacks is refused");
    const auto revision = mat.get_instance_values_revision();
    check(mat.set_parameter("shine", math::vec4(0.5f, 9.0f, 9.0f, 9.0f)), "a scalar parameter takes a value");
    check(mat.get_parameter_registers()[1].x == 0.5f && mat.get_parameter_registers()[1].y == 0.25f,
          "a scalar writes its own component alone");
    check(mat.get_instance_values_revision() != revision, "a parameter value counts as a per-instance edit");
    check(mat.set_parameter("tint", math::vec4(1.0f, 0.0f, 0.0f, 1.0f)) &&
              mat.get_parameter_registers()[0] == math::vec4(1.0f, 0.0f, 0.0f, 1.0f),
          "a vector parameter takes its register");
    check(mat.get_parameter("shine") && mat.get_parameter("shine")->x == 0.5f, "a parameter reads the value it was given");
    check(mat.get_parameter("metal") && mat.get_parameter("metal")->x == 0.25f, "and its default otherwise");
    auto edited = make_binding_graph();
    set_value(edited, "metal", "value", math::vec4(0.6f));
    mat.set_graph(edited);
    check(mat.get_parameter_registers()[1].x == 0.5f && mat.get_parameter_registers()[1].y == 0.6f,
          "a new graph keeps the values given, and takes its new defaults");
    std::array<math::vec4, material::MAX_INSTANCE_CONSTANTS> constants{};
    check(mat.write_instance_constants(constants.data()) == 2 && constants[0] == math::vec4(1.0f, 0.0f, 0.0f, 1.0f),
          "the instance constants are the first registers");
    auto textured = make_binding_graph();
    add_node(textured, "leaf", "texture_sample");
    link(textured, "output", "emissive", "leaf.rgb");
    mat.set_graph(textured);
    asset_handle<gfx::texture> texture;
    texture.set_internal_ids({}, "engine:/data/textures/default_normal.dds");
    check(!mat.set_texture("nothing", texture), "a texture node the graph lacks is refused");
    check(mat.set_texture("leaf", texture) && mat.get_textures().size() == 1 && mat.get_textures()[0].texture == texture,
          "a texture node takes a texture by its id");
    mat.set_graph(textured);
    check(mat.get_texture("leaf") == texture, "and keeps it across a new graph");
    const auto shader = compile_material_graph(make_binding_graph()).shader;
    check(contains(shader, "instance_material   MATERIAL_GRAPH_INSTANCE_MATERIAL") &&
              contains(shader, "#define MG_PARAM1 i.instance_register1") && contains(shader, "#define MG_PARAM1 u_mg_params[1]") &&
              contains(shader, "MG_PARAM1.x"),
          "the generated shader reads the first registers per instance in its instance_material variant");
}

void test_graph_material_copy()
{
    std::printf("test_graph_material_copy\n");
    graph_material source;
    source.set_graph(make_binding_graph());
    source.set_parameter("shine", math::vec4(0.1f));
    asset_handle<gfx::shader> shader;
    shader.set_internal_ids({}, "Graph Material Copy Test");
    source.set_shader(shader);
    source.set_shader_hash("hash");
    graph_material target;
    const auto revision = target.get_revision();
    copy_material_values(source, target);
    check(target.get_graph() == source.get_graph() && target.get_parameter_registers() == source.get_parameter_registers(),
          "the graph and the values given are copied");
    check(target.get_shader() == shader && target.get_shader_hash() == "hash", "so are the shader and its hash");
    check(target.get_revision() != revision, "and count as edits of the copy");
    const auto copied = target.get_revision();
    copy_material_values(source, target);
    check(target.get_revision() == copied, "copying the same values again changes nothing");
    const auto defaults = compile_material_graph(make_binding_graph());
    graph_material plain;
    plain.set_graph(make_binding_graph());
    copy_material_values(plain, target);
    check(target.get_parameter_registers() == make_material_graph_parameter_registers(defaults) &&
              target.get_parameter_values().empty(),
          "a value the source no longer sets goes back to the graph's default on the copy");
}

/// A graph material registered under @p name, replacing an earlier one of that name.
auto make_shared_graph_material(asset_manager& am, const std::string& name, const material_graph& graph)
    -> asset_handle<material>
{
    const std::string key = "engine:/embedded/material_graph_test/" + name;
    am.unload_asset<material>(key);
    auto mat = std::make_shared<graph_material>();
    mat->set_graph(graph);
    return am.get_asset_from_instance<material>(key, mat);
}

template<typename OutputArchive, typename InputArchive>
auto round_trip_instance(const material_instance& saved, const asset_handle<material>& shared, std::ios::openmode mode)
    -> material_instance
{
    std::stringstream stream(std::ios::in | std::ios::out | mode);
    {
        OutputArchive ar(stream);
        try_save(ar, ser20::make_nvp("instance", saved));
    }
    material_instance loaded;
    {
        InputArchive ar(stream);
        try_load(ar, ser20::make_nvp("instance", loaded));
    }
    loaded.set_shared_material(shared);
    return loaded;
}

void test_graph_material_instances(asset_manager& am)
{
    std::printf("test_graph_material_instances\n");
    const auto shared = make_shared_graph_material(am, "instances", make_binding_graph());
    auto shared_graph = std::static_pointer_cast<graph_material>(shared.get());
    material_instance instance;
    instance.set_shared_material(shared);
    check(!instance.set_graph_parameter("nothing", math::vec4(1.0f)), "a parameter the graph lacks is refused");
    check(instance.get_graph_parameter("shine") && instance.get_graph_parameter("shine")->x == 0.75f,
          "a parameter reads the shared material's value");
    check(instance.set_graph_parameter("shine", math::vec4(0.3f)) && instance.has_overrides(), "a parameter is overridden");
    check(instance.shares_draw(), "a parameter in the first registers shares the draw");
    instance.update_resolved();
    auto resolved = safe_pointer_cast<graph_material>(instance.get_resolved());
    check(resolved && resolved->get_parameter_registers()[1].x == 0.3f, "the resolved material has the override");
    check(shared_graph->get_parameter_registers()[1].x == 0.75f, "the shared material keeps its own");
    auto edited = make_binding_graph();
    set_value(edited, "tint", "value", math::vec4(0.9f, 0.8f, 0.7f, 1.0f));
    shared_graph->set_graph(edited);
    asset_handle<gfx::shader> shader;
    shader.set_internal_ids({}, "Graph Material Instance Test");
    shared_graph->set_shader(shader);
    instance.update_resolved();
    check(instance.get_resolved() == resolved, "a shared material edit keeps the resolved material's identity");
    check(resolved && resolved->get_graph() == edited && resolved->get_parameter_registers()[0] == math::vec4(0.9f, 0.8f, 0.7f, 1.0f),
          "the shared material's new graph reaches the resolved material");
    check(resolved && resolved->get_shader() == shader, "and its new shader");
    check(resolved && resolved->get_parameter_registers()[1].x == 0.3f, "the override stays on top");
    const auto json = round_trip_instance<ser20::oarchive_associative_t, ser20::iarchive_associative_t>(instance, shared, {});
    check(json == instance, "the JSON round trip keeps the graph overrides");
    const auto binary = round_trip_instance<ser20::oarchive_binary_t, ser20::iarchive_binary_t>(instance, shared, std::ios::binary);
    check(binary == instance, "the binary round trip keeps them too");
    instance.revert_graph_parameter("shine");
    instance.update_resolved();
    check(!instance.has_overrides() && instance.get_resolved() == nullptr, "no overrides, no resolved material");
    auto textured = make_binding_graph();
    add_node(textured, "leaf", "texture_sample");
    link(textured, "output", "emissive", "leaf.rgb");
    shared_graph->set_graph(textured);
    const auto texture = am.get_asset<gfx::texture>("engine:/data/textures/default_normal.dds", load_flags::standard, load_mode::deferred);
    check(instance.set_graph_texture("leaf", texture) && instance.get_graph_texture("leaf") == texture, "a texture node is overridden");
    check(!instance.shares_draw(), "a texture override gives the slot a draw of its own");
    instance.update_resolved();
    resolved = safe_pointer_cast<graph_material>(instance.get_resolved());
    check(resolved && resolved->get_texture("leaf") == texture && !shared_graph->get_texture("leaf"),
          "the resolved material samples the override, the shared one its own");
    const auto textured_json = round_trip_instance<ser20::oarchive_associative_t, ser20::iarchive_associative_t>(instance, shared, {});
    check(textured_json == instance, "a texture override survives the JSON round trip");
    instance.revert_all();
    auto many = make_graph_with_output();
    std::string sum;
    for(int i = 0; i < 5; ++i)
    {
        const std::string id = "v" + std::to_string(i);
        add_node(many, id, "vector_parameter");
        if(sum.empty())
        {
            sum = make_material_graph_link(id, "xyz");
            continue;
        }
        add_node(many, "sum" + id, "add");
        link(many, "sum" + id, "a", sum);
        link(many, "sum" + id, "b", make_material_graph_link(id, "xyz"));
        sum = make_material_graph_link("sum" + id, "out");
    }
    link(many, "output", "emissive", sum);
    shared_graph->set_graph(many);
    check(instance.set_graph_parameter("v4", math::vec4(1.0f)) && !instance.shares_draw(),
          "a parameter past the first four registers gives the slot a draw of its own");
    instance.revert_all();
    auto masked = make_binding_graph();
    link(masked, "output", "opacity_mask", "shine");
    shared_graph->set_graph(masked);
    check(instance.set_graph_parameter("shine", math::vec4(0.3f)) && instance.shares_draw(),
          "a parameter of a graph whose mask clips keeps the shared draw: its shadow casters draw the resolved material");
    instance.revert_all();
    auto moving = make_binding_graph();
    set_value(moving, "output", "world_position_offset", math::vec4(0.0f, 0.1f, 0.0f, 0.0f));
    shared_graph->set_graph(moving);
    check(instance.set_graph_parameter("shine", math::vec4(0.3f)) && !instance.shares_draw(),
          "a parameter of a graph whose World Position Offset moves the vertices draws on its own: the vertex shader "
          "reads the shared values");
    am.unload_asset<material>(shared.id());
}

/// Registers @p path, a material, as the editor does when it finds the file.
void register_material(asset_manager& am, const fs::path& path)
{
    asset_meta meta;
    meta.uid = generate_uuid();
    meta.type = path.extension().string();
    save_to_file(path.string() + ".meta", meta);
    am.add_asset_info_for_path(path, meta, true);
}

/// Where the test compiles the material at @p path.
auto get_compiled_material_path(const fs::path& path) -> fs::path
{
    return path.parent_path() / "compiled" / (path.filename().string() + ".asset");
}

auto compile_material_file(asset_manager& am, const fs::path& path) -> std::shared_ptr<graph_material>
{
    const fs::path output = get_compiled_material_path(path);
    fs::error_code ec;
    fs::create_directories(output.parent_path(), ec);
    std::shared_ptr<material> compiled;
    if(ac::compile<material>(am, fs::path(path.string() + ".meta"), output))
    {
        load_from_file_bin(output.string(), compiled);
    }
    return safe_pointer_cast<graph_material>(compiled);
}

void save_graph_material(const fs::path& path, const material_graph& graph)
{
    auto mat = std::make_shared<graph_material>();
    mat->set_graph(graph);
    save_to_file(path.string(), std::shared_ptr<material>(mat));
}

/// The files directly in @p folder, by name.
auto list_file_names(const fs::path& folder) -> std::set<std::string>
{
    std::set<std::string> names;
    fs::error_code ec;
    for(const auto& entry : fs::directory_iterator(folder, ec))
    {
        if(entry.is_regular_file(ec))
        {
            names.insert(entry.path().filename().string());
        }
    }
    return names;
}

/// Set to make the suite write the engine's Standard particle materials from their generator instead of checking the
/// files against it: after a change of make_particle_material_graph.
constexpr const char* WRITE_PARTICLE_MATERIALS_VARIABLE = "UNRAVEL_WRITE_PARTICLE_MATERIALS";

/// The engine's Standard particle materials: one file for each surface the generator makes, holding its graph, under the
/// id its key gives; each compiles for particles without a warning, within a lit particle's textures; an emitter's own
/// texture and normal map go by the names a material instance sets.
void test_shipped_particle_materials(shader_compile_batch* batch)
{
    std::printf("test_shipped_particle_materials\n");
    const auto surfaces = get_shipped_particle_surfaces();
    check(surfaces.size() == 12, "the engine ships twelve Standard particle materials");
    check(get_particle_material_key({}) == DEFAULT_PARTICLE_MATERIAL_KEY, "the plain one is what a new emitter draws");
    particle_surface translucent_mask;
    translucent_mask.is_mask = true;
    particle_surface premultiplied_mask = translucent_mask;
    premultiplied_mask.blend = material_blend_mode::premultiplied;
    particle_surface mapped_filter;
    mapped_filter.blend = material_blend_mode::modulate;
    mapped_filter.has_normal_map = true;
    check(get_particle_material_key(translucent_mask) == get_particle_material_key(premultiplied_mask) &&
              get_material_graph_blend_mode(make_particle_material_graph(translucent_mask)) == material_blend_mode::premultiplied,
          "a mask blends in one way, premultiplied: its colour carries its opacity");
    check(get_particle_material_key(mapped_filter) == std::string(PARTICLE_MATERIAL_KEY_PREFIX) + "_modulate.mat" &&
              get_material_graph_shading_model(make_particle_material_graph(mapped_filter)) == material_shading_model::unlit &&
              get_material_graph_shading_model(make_particle_material_graph({})) == material_shading_model::default_lit,
          "a Modulate surface is never lit and has no normal map; the others are lit as the emitter's Lighting says");
    const bool writes_files = std::getenv(WRITE_PARTICLE_MATERIALS_VARIABLE) != nullptr;
    const std::string engine_protocol = "engine:/";
    std::set<std::string> shipped_names;
    fs::path folder;
    for(const auto& surface : surfaces)
    {
        const std::string key = get_particle_material_key(surface);
        const fs::path path = fs::path(ENGINE_DATA_DIR) / key.substr(engine_protocol.size());
        const std::string name = path.filename().string();
        folder = path.parent_path();
        shipped_names.insert(name);
        shipped_names.insert(name + ".meta");
        const auto graph = make_particle_material_graph(surface);
        if(writes_files)
        {
            fs::error_code ec;
            fs::create_directories(folder, ec);
            save_graph_material(path, graph);
            asset_meta meta;
            meta.uid = generate_uuid(key);
            meta.type = path.extension().string();
            save_to_file(path.string() + ".meta", meta);
        }
        std::shared_ptr<material> loaded;
        load_from_file(path.string(), loaded);
        const auto loaded_graph = safe_pointer_cast<graph_material>(loaded);
        check(loaded_graph && save_to_string(loaded_graph->get_graph()) == save_to_string(graph),
              name + " holds the graph its generator makes (set " + WRITE_PARTICLE_MATERIALS_VARIABLE + " to write the files)");
        asset_meta meta;
        load_from_file(path.string() + ".meta", meta);
        check(meta.uid == generate_uuid(key) && meta.type == ".mat", name + " has the id its key gives");

        const auto result = compile_material_graph(graph);
        const bool every_node_used = std::all_of(result.nodes.begin(),
                                                 result.nodes.end(),
                                                 [](const material_graph_node_info& info)
                                                 {
                                                     return info.is_used;
                                                 });
        // A node without a texture says what it reads: the emitter's material instance gives it one.
        check(!result.has_errors() && !has_warning(result) && every_node_used && result.particle_use && result.writes_velocity &&
                  result.reads_vertex_color,
              name + " compiles for particles without a warning, every node used" + describe(result));
        const auto shipped = get_shipped_particle_surface(surface);
        const auto found = find_shipped_particle_surface(key);
        check(found && get_shipped_particle_surface(*found) == shipped, name + " is found by its key");
        const bool is_filter = shipped.blend == material_blend_mode::modulate;
        check(result.blend_mode == shipped.blend && (result.shading_model == material_shading_model::unlit) == is_filter &&
                  contains(result.shader, "\nparticle_unlit      MATERIAL_PARTICLE PARTICLE_UNLIT\n") == !is_filter &&
                  result.textures.size() == (shipped.has_normal_map ? 2u : 1u) && find_texture(result, PARTICLE_TEXTURE_NAME) != nullptr &&
                  (find_texture(result, PARTICLE_NORMAL_MAP_NAME) != nullptr) == shipped.has_normal_map &&
                  contains(result.shader, "MATERIAL_NORMAL_LINKED") == shipped.has_normal_map,
              name + " blends and lights as its surface says, and reads the textures an emitter sets by name");
        check(contains(result.shader, "mg_flipbook(") && contains(result.shader, "mg_particle_erosion("),
              name + " reads its sheet through one Flipbook Sample and dissolves by the emitter's erosion");
        if(batch != nullptr)
        {
            batch->add("shipped_" + path.stem().string(), result);
        }
    }
    check(list_file_names(folder) == shipped_names, "the particle materials folder holds those files alone");
}

/// The material a Line or a Trail draws without one of its own is the output of its generator, written with the
/// variable that writes the particle materials. It draws in the G-buffer, on both sides, and shows the colour the
/// component writes to its vertices.
void test_shipped_strip_material(shader_compile_batch* batch)
{
    std::printf("test_shipped_strip_material\n");
    const std::string key = STRIP_MATERIAL_KEY;
    const material_graph graph = make_strip_material_graph();
    const std::string engine_protocol = "engine:/";
    const fs::path path = fs::path(ENGINE_DATA_DIR) / key.substr(engine_protocol.size());
    const std::string name = path.filename().string();
    if(std::getenv(WRITE_PARTICLE_MATERIALS_VARIABLE) != nullptr)
    {
        save_graph_material(path, graph);
        asset_meta meta;
        meta.uid = generate_uuid(key);
        meta.type = path.extension().string();
        save_to_file(path.string() + ".meta", meta);
    }
    std::shared_ptr<material> loaded;
    load_from_file(path.string(), loaded);
    const auto loaded_graph = safe_pointer_cast<graph_material>(loaded);
    check(loaded_graph && save_to_string(loaded_graph->get_graph()) == save_to_string(graph),
          name + " holds the graph its generator makes (set " + WRITE_PARTICLE_MATERIALS_VARIABLE + " to write the files)");
    asset_meta meta;
    load_from_file(path.string() + ".meta", meta);
    check(meta.uid == generate_uuid(key) && meta.type == ".mat", name + " has the id its key gives");
    const auto result = compile_material_graph(graph);
    const bool every_node_used = std::all_of(result.nodes.begin(),
                                             result.nodes.end(),
                                             [](const material_graph_node_info& info)
                                             {
                                                 return info.is_used;
                                             });
    check(!result.has_errors() && !has_warning(result) && every_node_used, name + " compiles without a warning, every node used" + describe(result));
    check(result.domain == material_domain::surface && result.blend_mode == material_blend_mode::dithered && !result.is_forward() &&
              result.reads_vertex_color && result.textures.empty(),
          name + " draws in the G-buffer with its opacity dithered and shows the colour its vertices carry");
    if(batch != nullptr)
    {
        batch->add("shipped_" + path.stem().string(), result);
    }
}

void test_graph_material_asset(asset_manager& am, bool can_compile)
{
    std::printf("test_graph_material_asset\n");
    const fs::path folder = fs::resolve_protocol("app:/") / SHADER_FOLDER / "materials";
    fs::error_code ec;
    fs::create_directories(folder, ec);
    const fs::path path = folder / "Glow.mat";
    save_graph_material(path, make_binding_graph());
    const std::string source = read_text(path);
    check(contains(source, "\"polymorphic_name\": \"graph_material\"") && !contains(source, "shader"),
          "a graph material's source holds its graph alone");
    std::shared_ptr<material> loaded;
    load_from_file(path.string(), loaded);
    const auto* loaded_graph = loaded ? loaded->safe_cast<graph_material>() : nullptr;
    check(loaded_graph && save_to_string(loaded_graph->get_graph()) == save_to_string(make_binding_graph()),
          "and reads back as the same graph");
    register_material(am, path);
    const auto compiled = compile_material_file(am, path);
    check(compiled && !compiled->get_shader_hash().empty(), "the compiled material holds the hash of its code");
    check(bgfx::getRendererType() != bgfx::RendererType::Noop || !ac::compiles_shaders_for_current_renderer(),
          "and no shader is compiled for the renderer of a run without a graphics device");
    check(list_file_names(folder) == std::set<std::string>{"Glow.mat", "Glow.mat.meta"},
          "compiling writes nothing beside the material");
    auto valued = make_binding_graph();
    set_value(valued, "shine", "value", math::vec4(0.1f));
    save_graph_material(path, valued);
    const auto revalued = compile_material_file(am, path);
    check(compiled && revalued && revalued->get_shader_hash() == compiled->get_shader_hash(), "a value edit keeps the hash");
    auto changed = make_binding_graph();
    add_node(changed, "pulse", "sine");
    link(changed, "pulse", "in", "shine");
    link(changed, "output", "emissive", "pulse");
    save_graph_material(path, changed);
    const auto recoded = compile_material_file(am, path);
    check(compiled && recoded && recoded->get_shader_hash() != compiled->get_shader_hash(), "a code edit changes it");
    if(!can_compile)
    {
        return;
    }
    const auto compiled_path = get_compiled_material_path(path).string();
    for(const auto& renderer : get_tested_renderers())
    {
        const fs::path output = get_graph_material_shader_file(compiled_path, renderer);
        check(ac::compile_graph_material_shader(path, output), "its shader compiles for " + renderer);
        compiled_graph_material_shader shader;
        const bool is_read = load_from_file_bin(output.string(), shader);
        const bool is_webgl2 = renderer == gfx::get_renderer_filename_extension(bgfx::RendererType::OpenGLES);
        const bool has_code = std::all_of(shader.variants.begin(),
                                          shader.variants.end(),
                                          [&](const compiled_shader_variant& variant)
                                          {
                                              return !variant.bytes.empty() || (is_webgl2 && is_storage_buffer_variant(variant.name, false));
                                          });
        check(is_read && recoded && shader.code_hash == recoded->get_shader_hash() &&
                  shader.variants.size() == PLAIN_VARIANT_COUNT + FOLIAGE_GROUND_VARIANT_COUNT + CLUSTER_SURFACE_VARIANT_COUNT && has_code,
              "beside the compiled material, marked with its hash, every variant (" + renderer + ")");
        check(ac::is_graph_material_shader_compiled(path, output), "and reads as current (" + renderer + ")");
    }
    const auto first = get_graph_material_shader_file(compiled_path, *get_shaderc_renderer_extensions().begin());
    // In a folder of its own: the check above lists this one's files.
    const fs::path twin_folder = folder.parent_path() / "materials_twin";
    fs::create_directories(twin_folder, ec);
    const fs::path twin_path = twin_folder / "GlowTwin.mat";
    auto twin = changed;
    set_value(twin, "shine", "value", math::vec4(0.7f));
    save_graph_material(twin_path, twin);
    const fs::path twin_output = get_graph_material_shader_file(get_compiled_material_path(twin_path).string(), fs::path(first).extension().string());
    fs::create_directories(twin_output.parent_path(), ec);
    compiled_graph_material_shader original_shader;
    compiled_graph_material_shader twin_shader;
    check(ac::compile_graph_material_shader(twin_path, twin_output) && ac::is_graph_material_shader_compiled(twin_path, twin_output) &&
              load_from_file_bin(first, original_shader) && load_from_file_bin(twin_output.string(), twin_shader) &&
              twin_shader.code_hash == original_shader.code_hash && twin_shader.variants.size() == original_shader.variants.size() &&
              std::equal(twin_shader.variants.begin(),
                         twin_shader.variants.end(),
                         original_shader.variants.begin(),
                         [](const compiled_shader_variant& a, const compiled_shader_variant& b)
                         {
                             return a.name == b.name && a.bytes == b.bytes;
                         }),
          "a material of the same code, other values, takes the shader compiled for another");
    auto revalued_changed = changed;
    set_value(revalued_changed, "shine", "value", math::vec4(0.9f));
    save_graph_material(path, revalued_changed);
    check(ac::is_graph_material_shader_compiled(path, first), "a value edit leaves the compiled shaders current");
    save_graph_material(path, make_binding_graph());
    check(!ac::is_graph_material_shader_compiled(path, first), "a code edit does not");
    save_graph_material(path, make_wave_offset_graph());
    const auto waving = compile_material_file(am, path);
    check(ac::compile_graph_material_shader(path, first), "a graph whose offset moves the vertices compiles");
    compiled_graph_material_shader shader;
    check(load_from_file_bin(first, shader) && waving && shader.code_hash == waving->get_shader_hash() &&
              shader.variants.size() == MASKED_VARIANT_COUNT + FOLIAGE_GROUND_VARIANT_COUNT &&
                  shader.vertex_variants.size() == VERTEX_VARIANT_COUNT,
          "its vertex shader is in the same file, every variant");
}

void run_material_graph_suite(rtti::context& ctx)
{
    RUN_CASE(test_links_and_ids());
    RUN_CASE(test_copy_and_paste());
    RUN_CASE(test_library());
    RUN_CASE(test_round_trip());
    RUN_CASE(test_types());
    RUN_CASE(test_components());
    RUN_CASE(test_vector_into_float());
    RUN_CASE(test_terrain_layers());
    RUN_CASE(test_terrain_layer_nodes());
    RUN_CASE(test_terrain_blend());
    RUN_CASE(test_foliage_ground_variant());
    RUN_CASE(test_cluster_surface_variant());
    RUN_CASE(test_textures());
    RUN_CASE(test_conversions());
    RUN_CASE(test_errors());
    RUN_CASE(test_used_nodes_and_lines());
    RUN_CASE(test_parameters());
    RUN_CASE(test_graph_defaults());
    RUN_CASE(test_standard_material());
    RUN_CASE(test_specular_workflow());
    RUN_CASE(test_blend_mode_keeps_opacity());
    RUN_CASE(test_standard_fade());
    RUN_CASE(test_standard_property_resolution());
    RUN_CASE(test_graph_naming_and_estimates());
    RUN_CASE(test_legacy_pbr_material());
    RUN_CASE(test_conditions_and_discard());
    RUN_CASE(test_graph_upgrade());
    RUN_CASE(test_blend_modes_and_shading_models());
    RUN_CASE(test_forward_stages());
    RUN_CASE(test_gi_variant());
    RUN_CASE(test_gi_reflection_variants());
    RUN_CASE(test_particle_use());
    RUN_CASE(test_particle_draw_identity());
    RUN_CASE(test_mesh_varyings());
    RUN_CASE(test_binding_limits());
    RUN_CASE(test_opacity_mask_shadows());
    RUN_CASE(test_world_position_offset());
    RUN_CASE(test_graph_material_binding());
    RUN_CASE(test_flow_nodes());
    RUN_CASE(test_material_functions());
    RUN_CASE(test_graph_material_values());
    RUN_CASE(test_graph_material_copy());
    RUN_CASE(test_graph_material_instances(ctx.get_cached<asset_manager>()));
    RUN_CASE(test_node_code_choices());
    RUN_CASE(test_vertex_stage_outputs());
    RUN_CASE(test_vertex_attribute_inputs());
    RUN_CASE(test_path_hit_record_layout());
    RUN_CASE(test_texture_objects());
    RUN_CASE(test_material_attributes());
    RUN_CASE(test_quality_switch());
    RUN_CASE(test_compiled_quality_binding());
    RUN_CASE(test_material_domains());
    RUN_CASE(test_dynamic_input_vector_values());
    const fs::path output_folder = temp_path("material-graphs");
    fs::error_code ec;
    fs::create_directories(output_folder, ec);
    const bool can_compile = use_tool("shaderc");
    RUN_CASE(test_examples(can_compile ? &ctx.get_cached<asset_manager>() : nullptr, output_folder));
    RUN_CASE(test_graph_material_asset(ctx.get_cached<asset_manager>(), can_compile));
    fs::remove_all(output_folder, ec);
    fs::remove_all(fs::resolve_protocol("app:/") / SHADER_FOLDER, ec);
}
} // namespace

REGISTER_TEST_SUITE("material graphs", run_material_graph_suite, {.lane = ::unravel::suite_lane::tools})
