#pragma once
#include <engine/engine_export.h>

#include "material_graph.h"

#include <string>
#include <vector>

namespace unravel
{

/**
 * @brief The nodes of @p graph that hold a texture the surface shows as a color: one whose RGB reaches a color input of
 * an output node or of Make Material Attributes (Base Color, Emissive, ...) as it is, or tinted, blended and clamped on
 * the way. An image in such a place holds sRGB values, so its Color Space should be sRGB.
 *
 * Left out is what cannot be told from the links alone: a single channel or the alpha, which are masks, a cubemap, a
 * texture converted by a Color Space Conversion node, one that passes through any other math, a Custom node or a
 * material function, and the textures of the functions the graph calls.
 * @return The nodes' ids (material_graph_texture::node_id), each once.
 */
ENGINE_EXPORT auto find_material_graph_color_textures(const material_graph& graph) -> std::vector<std::string>;

} // namespace unravel
