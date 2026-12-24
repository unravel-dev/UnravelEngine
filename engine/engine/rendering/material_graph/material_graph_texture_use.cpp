#include "material_graph_texture_use.h"

#include "material_graph_library.h"

#include <algorithm>
#include <set>

namespace unravel
{

namespace
{
constexpr const char* COLOR_CONVERSION_TYPE = "color_space";

/// The inputs of node type @p def whose color its value shows: a color node's color inputs, or a math node's operands.
auto get_color_inputs(const material_node_def& def) -> std::vector<std::string>
{
    std::vector<std::string> inputs;
    if(def.type == COLOR_CONVERSION_TYPE)
    {
        return inputs;
    }
    for(const auto& pin : def.inputs)
    {
        if(pin.passes_color || (pin.is_color && !pin.is_value_only))
        {
            inputs.push_back(pin.name);
        }
    }
    return inputs;
}

/// Whether a link that reads @p components of a value takes a color: the whole value, or three or four of its channels.
auto reads_color(const std::string& components) -> bool
{
    return components.empty() || components.size() >= 3;
}

/// Whether output @p pin of a texture node is its color (RGBA or RGB), not one channel.
auto is_color_output(const material_node_def& def, const std::string& pin) -> bool
{
    const auto* output = pin.empty() ? (def.outputs.empty() ? nullptr : &def.outputs.front()) : find_material_pin_def(def.outputs, pin);
    return output != nullptr && (output->swizzle.empty() || output->swizzle == ".rgb");
}

/// Walks a graph's links back from its color inputs to the textures whose colors reach them.
class color_texture_walk
{
public:
    explicit color_texture_walk(const material_graph& graph) : graph_(graph)
    {
    }

    auto run() -> std::vector<std::string>
    {
        for(const auto& node : graph_.nodes)
        {
            const auto* def = find_material_node_def(node.type);
            const bool is_surface = def != nullptr && (def->code == material_node_code::surface_output || def->type == MATERIAL_MAKE_ATTRIBUTES_TYPE);
            if(is_surface)
            {
                follow_inputs(node, get_color_inputs(*def));
            }
        }
        return std::move(found_);
    }

private:
    void follow_inputs(const material_graph_node& node, const std::vector<std::string>& pins)
    {
        for(const auto& pin : pins)
        {
            follow(node, pin);
        }
    }

    void follow(const material_graph_node& node, const std::string& pin)
    {
        const auto* input = find_material_graph_input(node, pin);
        if(input == nullptr || input->link.empty())
        {
            return;
        }
        const auto end = parse_material_graph_link(input->link);
        const auto* source = find_node(end.node);
        const auto* def = source != nullptr ? find_material_node_def(source->type) : nullptr;
        if(def == nullptr || !reads_color(end.components))
        {
            return;
        }
        if(def->code == material_node_code::texture_object)
        {
            add_holder(*source);
            return;
        }
        if(is_texture_node(*def))
        {
            if(is_color_output(*def, end.pin))
            {
                add_texture(*source);
            }
            return;
        }
        if(visited_.insert(source->id).second)
        {
            follow_sources(*source, *def);
        }
    }

    /// Goes on from a node that passes colors on.
    void follow_sources(const material_graph_node& node, const material_node_def& def)
    {
        switch(def.code)
        {
            case material_node_code::reroute:
            case material_node_code::named_reroute_declaration:
            case material_node_code::static_switch:
                for(const auto& pin : def.inputs)
                {
                    follow(node, pin.name);
                }
                break;
            case material_node_code::named_reroute:
                if(const auto* declaration = find_declaration(node))
                {
                    follow_sources(*declaration, *find_material_node_def(declaration->type));
                }
                break;
            case material_node_code::expression:
                follow_inputs(node, get_color_inputs(def));
                break;
            default:
                break;
        }
    }

    /// Adds the node that holds the texture @p sampler reads: itself, or the Texture Object its Texture input leads to.
    void add_texture(const material_graph_node& sampler)
    {
        const auto* linked = find_material_graph_input(sampler, MATERIAL_TEXTURE_PIN);
        if(linked != nullptr && !linked->link.empty())
        {
            follow(sampler, MATERIAL_TEXTURE_PIN);
            return;
        }
        add_holder(sampler);
    }

    void add_holder(const material_graph_node& node)
    {
        if(holds_material_graph_texture(node) && std::find(found_.begin(), found_.end(), node.id) == found_.end())
        {
            found_.push_back(node.id);
        }
    }

    /// Whether @p def reads a two-dimensional image; a normal map and a height map hold no color.
    static auto is_texture_node(const material_node_def& def) -> bool
    {
        const bool is_sampler = def.code == material_node_code::texture_sample || def.code == material_node_code::triplanar_sample ||
                                def.code == material_node_code::flipbook_sample;
        return is_sampler && get_material_texture_node_kind(def) == material_value_type::texture2d;
    }

    auto find_node(const std::string& id) const -> const material_graph_node*
    {
        const int index = find_material_graph_node(graph_, id);
        return index >= 0 ? &graph_.nodes[size_t(index)] : nullptr;
    }

    /// The Named Reroute whose name @p usage reads; null when none has it.
    auto find_declaration(const material_graph_node& usage) const -> const material_graph_node*
    {
        const auto* name = find_material_graph_setting(usage, MATERIAL_REROUTE_NAME_SETTING);
        if(name == nullptr)
        {
            return nullptr;
        }
        const auto found = std::find_if(graph_.nodes.begin(),
                                        graph_.nodes.end(),
                                        [name](const material_graph_node& node)
                                        {
                                            const auto* def = find_material_node_def(node.type);
                                            return def != nullptr && def->code == material_node_code::named_reroute_declaration &&
                                                   get_material_named_reroute_name(node) == *name;
                                        });
        return found != graph_.nodes.end() ? &*found : nullptr;
    }

    const material_graph& graph_;
    std::set<std::string> visited_;
    std::vector<std::string> found_;
};
} // namespace

auto find_material_graph_color_textures(const material_graph& graph) -> std::vector<std::string>
{
    return color_texture_walk(graph).run();
}

} // namespace unravel
