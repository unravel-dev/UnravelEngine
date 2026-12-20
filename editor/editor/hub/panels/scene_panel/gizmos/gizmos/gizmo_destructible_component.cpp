#include "gizmo_destructible_component.h"

#include <engine/physics/destruction/destruction_system.h>
#include <engine/play_mode.h>
#include <engine/rendering/ecs/components/model_component.h>
#include <math/bbox.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>

namespace unravel
{
// Named, not anonymous: the unity build joins sources and their anonymous namespaces.
namespace destructible_gizmo_detail
{
// Colours are ABGR.
constexpr uint32_t ANCHOR_BAND_COLOR = 0xff2090ff;
constexpr uint32_t EDIT_BOND_COLOR = 0xc0e0c040;
/// Alpha and blue of the bond lines while playing; red and green follow the bond's health.
constexpr uint32_t PLAY_BOND_ALPHA = 0xc0;
constexpr uint32_t PLAY_BOND_BLUE = 0x30;
/// Bonds past this many are not drawn: the lines of a larger object cost more than they show.
constexpr std::size_t MAX_DRAWN_BONDS = 4096;

/// Whether the Inspector's Explode preview draws the pieces of @p owner pushed apart, in edit mode: bonds drawn where
/// the pieces stood would hang between them.
auto is_explode_preview_shown(entt::handle owner) -> bool
{
    const auto* model_comp = owner.try_get<model_component>();
    return model_comp != nullptr && model_comp->has_pose_override();
}

/// Whether @p a and @p b place an object alike, to the bit.
auto is_same_frame(const destructible_frame& a, const destructible_frame& b) -> bool
{
    return a.position == b.position && a.rotation == b.rotation && a.scale == b.scale;
}

/// Green for a whole bond, through yellow, to red for one about to break; @p health from 0 to 1.
auto get_health_color(float health) -> uint32_t
{
    const float t = math::clamp(health, 0.0f, 1.0f);
    const auto red = uint32_t(std::lround(255.0f * std::min(1.0f, 2.0f * (1.0f - t))));
    const auto green = uint32_t(std::lround(255.0f * std::min(1.0f, 2.0f * t)));
    return (PLAY_BOND_ALPHA << 24) | (PLAY_BOND_BLUE << 16) | (green << 8) | red;
}

void draw_level_rectangle(gfx::dd_raii& dd, float y, const math::vec3& box_min, const math::vec3& box_max)
{
    dd.encoder.moveTo(box_min.x, y, box_min.z);
    dd.encoder.lineTo(box_max.x, y, box_min.z);
    dd.encoder.lineTo(box_max.x, y, box_max.z);
    dd.encoder.lineTo(box_min.x, y, box_max.z);
    dd.encoder.lineTo(box_min.x, y, box_min.z);
}

/// The band of a Bottom-anchored object within which its pieces hold: level in the world, from the object's lowest
/// point @p bottom up by @p height meters, across its bounds.
void draw_anchor_band(gfx::dd_raii& dd,
                      const destructible& asset,
                      const destructible_frame& frame,
                      float bottom,
                      float height)
{
    math::bbox world_bounds;
    for(const auto& corner : math::bbox(asset.bounds_min, asset.bounds_max).get_corners())
    {
        world_bounds.add_point(frame.to_world(corner));
    }
    const math::vec3& box_min = world_bounds.min;
    const math::vec3& box_max = world_bounds.max;
    const float top = std::min(bottom + std::max(height, 0.0f), box_max.y);
    dd.encoder.setColor(ANCHOR_BAND_COLOR);
    draw_level_rectangle(dd, bottom, box_min, box_max);
    draw_level_rectangle(dd, top, box_min, box_max);
    const float corners_x[] = {box_min.x, box_max.x};
    const float corners_z[] = {box_min.z, box_max.z};
    for(const float x : corners_x)
    {
        for(const float z : corners_z)
        {
            dd.encoder.moveTo(x, bottom, z);
            dd.encoder.lineTo(x, top, z);
        }
    }
}

/// The bonds of an object with no run-time state: where the pieces stand in the object, in one color.
void draw_whole_bonds(gfx::dd_raii& dd, const destructible& asset, const destructible_frame& object, uint32_t color)
{
    const std::size_t count = std::min(asset.bonds.size(), MAX_DRAWN_BONDS);
    dd.encoder.setColor(color);
    for(std::size_t b = 0; b < count; ++b)
    {
        const auto& bond = asset.bonds[b];
        if(bond.a >= asset.pieces.size() || bond.b >= asset.pieces.size())
        {
            continue;
        }
        const math::vec3 from = object.to_world(asset.pieces[bond.a].center_of_mass);
        const math::vec3 to = object.to_world(asset.pieces[bond.b].center_of_mass);
        dd.encoder.moveTo(from.x, from.y, from.z);
        dd.encoder.lineTo(to.x, to.y, to.z);
    }
}

/// The bonds of a damaged object: each with the part its pieces are in, colored by its health. Broken bonds and the
/// bonds of parts that are cleared away are not drawn.
void draw_damaged_bonds(gfx::dd_raii& dd, const destructible_runtime& runtime, const destructible_frame& object)
{
    const auto& asset = *runtime.asset;
    const auto& graph = runtime.graph;
    const std::size_t count = std::min({asset.bonds.size(), std::size_t(graph.get_bond_count()), MAX_DRAWN_BONDS});
    const float strength = graph.get_strength();
    for(std::size_t b = 0; b < count; ++b)
    {
        const auto bond_index = std::uint32_t(b);
        if(graph.is_bond_broken(bond_index))
        {
            continue;
        }
        const auto& bond = asset.bonds[b];
        if(bond.a >= asset.pieces.size() || bond.b >= asset.pieces.size())
        {
            continue;
        }
        const std::uint32_t island_a = graph.get_island_of(bond.a);
        const std::uint32_t island_b = graph.get_island_of(bond.b);
        if(!runtime.is_live(island_a) || !runtime.is_live(island_b))
        {
            continue;
        }
        const auto frame_a = runtime.get_island_frame(island_a, object);
        const auto frame_b = runtime.get_island_frame(island_b, object);
        const math::vec3 from = frame_a.to_world(asset.pieces[bond.a].center_of_mass);
        const math::vec3 to = frame_b.to_world(asset.pieces[bond.b].center_of_mass);
        const float health = strength > 0.0f ? graph.get_bond_health(bond_index) / strength : 1.0f;
        dd.encoder.setColor(get_health_color(health));
        dd.encoder.moveTo(from.x, from.y, from.z);
        dd.encoder.lineTo(to.x, to.y, to.z);
    }
}
} // namespace destructible_gizmo_detail

void gizmo_destructible_component::draw(rtti::context& ctx,
                                        entt::meta_any& var,
                                        const camera& cam,
                                        gfx::dd_raii& dd,
                                        dd_2d_raii& dd_2d)
{
    namespace detail = destructible_gizmo_detail;
    entt::as_derived(var);
    auto& data = var.cast<destructible_component&>();
    const auto owner = data.get_owner();
    const auto asset = data.get_shown_asset();
    destructible_frame object;
    if(!asset || !destruction::get_object_frame(owner, object))
    {
        return;
    }
    const bool is_playing = ctx.has<play_mode>() && ctx.get_cached<play_mode>().is_active();

    DebugDrawEncoderScopePush scope(dd.encoder);
    // The bonds run inside the object and the band through it: drawn over the model, not hidden by it.
    dd.encoder.setState(false, false, true);
    if(data.get_anchors() == destructible_anchors::bottom)
    {
        detail::draw_anchor_band(dd, *asset, object, get_lowest_height(asset, object), data.get_anchor_height());
    }

    const auto& runtime = data.get_runtime();
    if(runtime && runtime->asset)
    {
        detail::draw_damaged_bonds(dd, *runtime, object);
        return;
    }
    if(!is_playing && detail::is_explode_preview_shown(owner))
    {
        return;
    }
    detail::draw_whole_bonds(dd, *asset, object, is_playing ? detail::get_health_color(1.0f) : detail::EDIT_BOND_COLOR);
}

void gizmo_destructible_component::draw_billboard(rtti::context& ctx,
                                                  entt::meta_any& var,
                                                  const camera& cam,
                                                  gfx::dd_raii& dd)
{
}

auto gizmo_destructible_component::get_lowest_height(const std::shared_ptr<destructible>& asset,
                                                     const destructible_frame& frame) -> float
{
    if(lowest_asset_.lock() != asset || !destructible_gizmo_detail::is_same_frame(lowest_frame_, frame))
    {
        lowest_height_ = asset->get_lowest_heights(frame, piece_lowest_heights_);
        lowest_asset_ = asset;
        lowest_frame_ = frame;
    }
    return lowest_height_;
}
} // namespace unravel
