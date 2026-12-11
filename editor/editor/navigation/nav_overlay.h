#pragma once

#include <context/context.hpp>

#include <graphics/debugdraw.h>
#include <math/math.h>

#include <cstdint>
#include <map>
#include <memory>
#include <tuple>
#include <vector>

namespace unravel
{
class camera;
class nav_poly_index;

/// What the navigation overlay colours its polygons by.
enum class nav_overlay_colors : uint8_t
{
    /// Each polygon in its area's colour (a cost overlay's in play).
    areas,
    /// Each island in a colour of its own: ground with no walkable way between shows apart.
    islands,
};

/**
 * @class nav_overlay
 * @brief Draws the navigation mesh in the Scene view: the polygons of one agent type's mesh, each in its area's or its
 * island's colour, translucent, with their triangles' edges. With a focused island the rest of the mesh dims: what can
 * be reached from a point and what cannot.
 *
 * The mesh is kept as static geometry in chunks of tiles, one geometry per area of a chunk, made again only for the
 * chunks whose tiles changed: a mesh of a thousand tiles costs its draws, not an upload a frame.
 */
class nav_overlay
{
public:
    nav_overlay();
    ~nav_overlay();
    nav_overlay(const nav_overlay&) = delete;
    auto operator=(const nav_overlay&) -> nav_overlay& = delete;

    auto init(rtti::context& ctx) -> bool;
    auto deinit(rtti::context& ctx) -> bool;

    /// Draws the mesh of the agent type shown into @p dd.
    void draw(rtti::context& ctx, const camera& cam, gfx::dd_raii& dd);

    /// The agent type whose mesh is drawn, as the project lists them.
    auto get_agent_type() const -> uint32_t
    {
        return agent_type_;
    }
    void set_agent_type(uint32_t agent_type);

    auto get_colors() const -> nav_overlay_colors
    {
        return colors_;
    }
    void set_colors(nav_overlay_colors colors);

    /// Draws island @p island bright while the rest dims; 0 for none.
    void set_focus_island(uint32_t island);

    /// The colour island @p island is drawn in.
    static auto get_island_color(uint32_t island) -> math::color;

    /// @p color with @p alpha, both 0 to 1, as debug draw takes a colour: ABGR, 8 bits a channel.
    static auto to_abgr(const math::color& color, float alpha) -> uint32_t;

    /// @p point as debug draw takes a point.
    static auto to_point(const math::vec3& point) -> bx::Vec3
    {
        return {point.x, point.y, point.z};
    }

    /// How many geometries the overlay holds: what it costs in draws.
    auto get_geometry_count() const -> size_t;

private:
    struct part
    {
        uint8_t area = 0;
        uint32_t island = 0;
        GeometryHandle geometry{UINT16_MAX};
    };
    struct chunk
    {
        uint64_t signature = 0;
        std::vector<part> parts;
    };
    using chunk_key = std::pair<int32_t, int32_t>;

    /// Makes again the chunks whose tiles changed since they were made.
    void update(rtti::context& ctx);
    /// Whether the polygons are grouped by island: to colour them so, or to dim all but one.
    auto is_by_island() const -> bool
    {
        return colors_ == nav_overlay_colors::islands || focus_island_ != 0;
    }
    void destroy(chunk& item);
    void destroy_all();

    std::map<chunk_key, chunk> chunks_;
    int32_t chunk_side_ = 4;
    uint32_t agent_type_ = 0;
    uint64_t revision_ = ~0ull;
    uint64_t epoch_ = ~0ull;
    nav_overlay_colors colors_ = nav_overlay_colors::areas;
    uint32_t focus_island_ = 0;
    /// The tables the chunks were grouped with, and how.
    std::shared_ptr<const nav_poly_index> grouped_with_;
    bool grouped_by_island_ = false;
};

} // namespace unravel
