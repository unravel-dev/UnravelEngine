#include "inspector_terrain.h"
#include "inspectors.h"

#include <editor/editing/editing_manager.h>
#include <editor/terrain/terrain_brush.h>

#include <engine/terrain/ecs/systems/terrain_system.h>

#include <logging/logging.h>

#include <memory>
#include <utility>

namespace unravel
{

namespace
{
/// The terrain whose Layers are being drawn: its layers and their arrays, while its inspector draws its rows.
struct inspected_terrain_layers
{
    const std::vector<terrain_layer>* layers{};
    std::shared_ptr<terrain_layer_arrays> arrays;
};
inspected_terrain_layers g_inspected_terrain_layers;

/// Makes @p layers the ones the layers' rows ask about while it lives, and those drawn before it again after.
class inspected_terrain_layers_scope
{
public:
    explicit inspected_terrain_layers_scope(inspected_terrain_layers layers)
        : previous_(std::exchange(g_inspected_terrain_layers, std::move(layers)))
    {
    }
    ~inspected_terrain_layers_scope()
    {
        g_inspected_terrain_layers = std::move(previous_);
    }
    inspected_terrain_layers_scope(const inspected_terrain_layers_scope&) = delete;
    auto operator=(const inspected_terrain_layers_scope&) -> inspected_terrain_layers_scope& = delete;

private:
    inspected_terrain_layers previous_;
};

/// The problem of the texture of @p which that @p layer draws, from the layer of the inspected terrain with the same
/// texture: whether a layer's texture fits its array depends on that texture alone and the arrays' first one.
auto find_layer_problem(const terrain_layer& layer, terrain_layer_arrays::kind which) -> const std::string*
{
    const auto& inspected = g_inspected_terrain_layers;
    if(inspected.layers == nullptr || !inspected.arrays)
    {
        return nullptr;
    }
    const auto texture_of = [which](const terrain_layer& of) -> const asset_handle<gfx::texture>&
    {
        return which == terrain_layer_arrays::kind::albedo ? of.albedo : of.normal;
    };
    const std::string key = texture_of(layer).id();
    if(key.empty())
    {
        return nullptr;
    }
    const auto& layers = *inspected.layers;
    for(size_t index = 0; index < layers.size(); ++index)
    {
        if(texture_of(layers[index]).id() == key)
        {
            const std::string& problem = inspected.arrays->get_problem(index, which);
            return problem.empty() ? nullptr : &problem;
        }
    }
    return nullptr;
}

/// The button that turns the Scene view's terrain brushes on and off.
void draw_tool_button(rtti::context& ctx)
{
    auto& brushes = ctx.get_cached<terrain_brush_service>();
    const char* label = brushes.is_tool_active ? "Stop Sculpting" : "Sculpt and Paint";
    if(ImGui::Button(label, ImVec2(-1.0f, 0.0f)))
    {
        brushes.is_tool_active = !brushes.is_tool_active;
    }
    ImGui::SetItemTooltip("%s",
                          brushes.is_tool_active
                              ? "Turns the terrain brushes off, so clicks in the Scene view select again."
                              : "Turns the terrain brushes on: drag on the terrain in the Scene view to sculpt it, and pick "
                                "Paint in the panel there to paint its layers.");
}

/// The Layers row's note naming the layers of @p layers that draw a flat stand-in, which the summary at the top links
/// to; their own rows say why.
void add_layers_note(const std::vector<terrain_layer>& layers, const terrain_layer_arrays& arrays, row_notes& notes)
{
    std::vector<std::string> flat;
    for(size_t index = 0; index < layers.size(); ++index)
    {
        const bool has_problem = !arrays.get_problem(index, terrain_layer_arrays::kind::albedo).empty() ||
                                 !arrays.get_problem(index, terrain_layer_arrays::kind::normal).empty();
        if(has_problem)
        {
            flat.push_back(layers[index].name.empty() ? fmt::format("Layer {}", index)
                                                      : fmt::format("Layer {} ({})", index, layers[index].name));
        }
    }
    if(flat.empty())
    {
        return;
    }
    std::string names;
    for(size_t index = 0; index < flat.size(); ++index)
    {
        names += (index == 0 ? "" : index + 1 == flat.size() ? " and " : ", ") + flat[index];
    }
    notes.add("layers",
              {true,
               flat.size() == 1 ? fmt::format("{} draws flat for a texture that does not fit. Its row says why.", names)
                                : fmt::format("{} draw flat for textures that do not fit. Their rows say why.", names)});
}
} // namespace

auto inspector_terrain_component::inspect(rtti::context& ctx,
                                          entt::meta_any& var,
                                          const meta_any_proxy& var_proxy,
                                          const var_info& info,
                                          const entt::meta_custom& custom) -> inspect_result
{
    const auto& data = var.cast<const terrain_component&>();
    // The layers' textures are read as a terrain draws them, whether its material reads them or not yet, so a layer
    // set up before the material says what is wrong with it; until they are read, the layers' rows say nothing.
    auto arrays = ctx.get_cached<terrain_system>().get_layer_arrays(data.get_layers());
    const bool is_read = arrays->prepare();
    row_notes notes(var.base().data());
    if(is_read)
    {
        add_layers_note(data.get_layers(), *arrays, notes);
    }
    notes.draw_summary(var.type());
    draw_tool_button(ctx);
    const inspected_terrain_layers_scope scope({&data.get_layers(), is_read ? std::move(arrays) : nullptr});
    return inspect_var_properties(ctx, var, var_proxy, info, custom);
}

auto inspector_terrain_layer::inspect(rtti::context& ctx,
                                      entt::meta_any& var,
                                      const meta_any_proxy& var_proxy,
                                      const var_info& info,
                                      const entt::meta_custom& custom) -> inspect_result
{
    const auto& layer = var.cast<const terrain_layer&>();
    row_notes notes(var.base().data());
    if(const std::string* problem = find_layer_problem(layer, terrain_layer_arrays::kind::albedo))
    {
        notes.add("albedo", {true, *problem});
    }
    if(const std::string* problem = find_layer_problem(layer, terrain_layer_arrays::kind::normal))
    {
        notes.add("normal", {true, *problem});
    }
    return inspect_var_properties(ctx, var, var_proxy, info, custom);
}

} // namespace unravel
