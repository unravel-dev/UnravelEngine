#include "batch_key.h"
#include "mesh.h"
#include "material.h"
#include "material_graph/graph_material.h"
#include <cmath>
#include <compare>
#include <sstream>

namespace unravel
{

batch_key::batch_key(std::shared_ptr<mesh> mesh_ptr,
                    std::shared_ptr<material> material_ptr,
                    uint32_t lod_index,
                    uint32_t submesh_index,
                    bool is_mirrored)
    : mesh_ptr(std::move(mesh_ptr))
    , material_ptr(std::move(material_ptr))
    , lod_index(static_cast<uint16_t>(lod_index))
    , is_mirrored(this->material_ptr && is_mirrored_batch(*this->material_ptr, is_mirrored))
    , submesh_index(submesh_index)
{
}

auto batch_key::is_valid() const -> bool
{
    return mesh_ptr && material_ptr;
}

auto batch_key::to_string() const -> std::string
{
    std::ostringstream oss;
    oss << "batch_key{";
    oss << "mesh=" << static_cast<const void*>(mesh_ptr.get());
    oss << ", material=" << static_cast<const void*>(material_ptr.get());
    oss << ", lod=" << lod_index;
    oss << ", submesh=" << submesh_index;
    oss << ", mirrored=" << (is_mirrored ? "yes" : "no");
    oss << "}";
    return oss.str();
}

auto is_mirrored_batch(const material& mat, bool is_mirrored) -> bool
{
    return is_mirrored && mat.get_cull_type() != cull_type::none;
}

shadow_batch_key::shadow_batch_key(std::shared_ptr<mesh> mesh, uint32_t lod, uint32_t submesh, cull_type cull_type)
    : mesh_ptr(std::move(mesh))
    , lod_index(lod)
    , submesh_index(submesh)
    , cull(cull_type)
{
}

auto shadow_batch_key::operator<=>(const shadow_batch_key& other) const -> std::strong_ordering
{
    if(mesh_ptr.get() != other.mesh_ptr.get())
    {
        return mesh_ptr.get() < other.mesh_ptr.get() ? std::strong_ordering::less : std::strong_ordering::greater;
    }
    if(lod_index != other.lod_index)
    {
        return lod_index < other.lod_index ? std::strong_ordering::less : std::strong_ordering::greater;
    }
    if(submesh_index != other.submesh_index)
    {
        return submesh_index < other.submesh_index ? std::strong_ordering::less : std::strong_ordering::greater;
    }
    if(cull != other.cull)
    {
        return cull < other.cull ? std::strong_ordering::less : std::strong_ordering::greater;
    }
    if(masked_graph.get() != other.masked_graph.get())
    {
        return masked_graph.get() < other.masked_graph.get() ? std::strong_ordering::less : std::strong_ordering::greater;
    }
    return std::strong_ordering::equal;
}

auto shadow_batch_key::operator==(const shadow_batch_key& other) const -> bool
{
    return (*this <=> other) == 0;
}

auto shadow_batch_key::is_valid() const -> bool
{
    return static_cast<bool>(mesh_ptr);
}

auto shadow_batch_key::uses_graph_mask() const -> bool
{
    return masked_graph != nullptr;
}

auto shadow_batch_key::to_string() const -> std::string
{
    std::ostringstream oss;
    oss << "shadow_batch_key{mesh=" << static_cast<const void*>(mesh_ptr.get());
    oss << ", lod=" << lod_index << ", submesh=" << submesh_index;
    oss << ", masked_graph=" << (masked_graph ? "yes" : "no") << "}";
    return oss.str();
}

auto get_shadow_batch_traits(const material* mat, bool is_mirrored) -> shadow_batch_traits
{
    return get_shadow_batch_traits(mat, mat != nullptr ? mat->safe_cast<graph_material>() : nullptr, is_mirrored);
}

auto get_shadow_batch_traits(const material* mat, const graph_material* graph, bool is_mirrored) -> shadow_batch_traits
{
    shadow_batch_traits traits;
    traits.casts_shadow = graph == nullptr || graph->casts_shadow();
    traits.draws_own_shadow = traits.casts_shadow && graph != nullptr && graph->draws_own_shadow();
    traits.cull = get_drawn_cull(mat != nullptr ? mat->get_cull_type() : cull_type::counter_clockwise, is_mirrored);
    return traits;
}

auto make_shadow_batch_key(const std::shared_ptr<mesh>& mesh_ptr,
                           uint32_t lod_index,
                           uint32_t submesh_index,
                           const std::shared_ptr<material>& material_ptr,
                           bool is_mirrored) -> shadow_batch_key
{
    const auto traits = get_shadow_batch_traits(material_ptr.get(), is_mirrored);
    if(!traits.casts_shadow)
    {
        return {};
    }
    shadow_batch_key key(mesh_ptr, lod_index, submesh_index, traits.cull);
    if(traits.draws_own_shadow)
    {
        key.masked_graph = material_ptr;
    }
    return key;
}

} // namespace unravel
