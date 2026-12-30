#pragma once
#include "inspectors.h"

#include <engine/assets/asset_handle.h>
#include <engine/rendering/lod_screen_sizes.h>

#include <string>
#include <vector>

namespace unravel
{
class mesh;

/// One stretch of a LOD size bar: what draws from its own size on screen down to the size of the step after it.
struct lod_size_step
{
    /// "LOD 2" or "Impostor", and what the bar writes where the name does not fit.
    std::string name;
    std::string short_name;
    /// Full sentences on what draws, for the tooltip; empty for none.
    std::string details;
    /// The share of the view's height at which the step takes over from the one before.
    float size{};
    /// The property of the drawn object that holds the size. Empty for a level of the mesh, whose size is an element of
    /// the row's list.
    std::string property;
    /// Nothing draws in this step, so its size may be 0: the object is then never hidden for its size.
    bool is_hidden{};
};

/**
 * @brief The levels of detail of @p lods (one mesh with the levels its import made, or a mesh per level), as they take
 * over by @p own_sizes and @p unseen_sizes (get_lod_screen_size). Empty until the first mesh is loaded.
 */
auto make_lod_level_steps(const std::vector<float>& own_sizes,
                          const lod_unseen_sizes& unseen_sizes,
                          const std::vector<asset_handle<mesh>>& lods) -> std::vector<lod_size_step>;

/// The step below an object's Cull Screen Size, @p cull_screen_size, where it is hidden.
auto make_hidden_lod_step(float cull_screen_size) -> lod_size_step;

/**
 * @brief The row of @p prop of @p object, a list of the screen sizes at which levels of detail take over (level 0
 * first, empty for the default sizes): a bar from the whole view down to a thousandth of it, where each halving takes
 * the same room, split into @p steps. Dragging a boundary moves it between its neighbours, a right-click on it types
 * its size, and the button beside the bar takes the default sizes again.
 * @param steps The levels of the mesh, then the steps whose size is a property of their own, in the order they take
 *              over. A step of the second kind leaves out every one before it that would start below it.
 * @param shown_size The share of the Scene view's height the object covers now, which the bar marks; empty for none.
 */
auto inspect_lod_screen_sizes(rtti::context& ctx,
                              entt::meta_any& object,
                              const meta_any_proxy& object_proxy,
                              const entt::meta_data& prop,
                              const std::vector<lod_size_step>& steps,
                              hpp::optional<float> shown_size) -> inspect_result;

} // namespace unravel
