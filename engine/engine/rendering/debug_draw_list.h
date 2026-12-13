#pragma once

#include <math/math.h>

#include <entt/entity/entity.hpp>
#include <entt/entity/fwd.hpp>
#include <hpp/string_view.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace unravel
{
struct scene;

/// Who drew a debug shape.
enum class debug_draw_source : std::uint8_t
{
    /// Game code: a script's update, a command, a callback.
    game,
    /// A script's gizmo hook, called again in every frame while gizmos are drawn.
    gizmo,
};

/// What a debug shape is; debug_shape says which of its values each kind reads.
enum class debug_shape_kind : std::uint8_t
{
    line,
    arrow,
    wire_box,
    wire_sphere,
    wire_capsule,
    circle,
    axes,
    label,
};

/// The name of a shape kind as tools and logs print it (wire_box, label).
auto to_string(debug_shape_kind kind) -> const char*;
/// The name of a source as tools print it (game, gizmo).
auto to_string(debug_draw_source source) -> const char*;

/**
 * @brief One shape of the debug draw list, as data.
 *
 * What each kind reads: a line and an arrow go from a to b; a wire box is centered at a with the size b, turned by
 * rotation; a wire sphere is centered at a with radius; a wire capsule runs from a to b with radius; a circle is
 * centered at a, faces the normal b, with radius; axes stand at a, turned by rotation, radius long; a label is text
 * at a.
 */
struct debug_shape
{
    debug_shape_kind kind{debug_shape_kind::line};
    debug_draw_source source{debug_draw_source::game};
    /// Hidden behind the scene's geometry; labels are always drawn on top.
    bool depth_test{true};
    math::color color{math::color::white()};
    math::vec3 a{};
    math::vec3 b{};
    math::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    float radius{};
    std::string text;
    /// The entity whose script drew it, or null.
    entt::entity owner{entt::null};
    /// The script type that drew it (debug_draw_list::get_script_type_name), 0 for none.
    std::uint32_t script_type{};
    /// The scene it belongs to: only views of that scene draw it. Compared, never read.
    const scene* owner_scene{};
    /// Seconds it stays; 0 keeps it until its source draws again.
    float duration{};
    /// The list's time at which a shape with a duration ends.
    double expiry{};
};

/**
 * @brief The shapes and labels scripts draw for debugging (Gizmos.Draw*), kept as data until their lifetime ends.
 *
 * Lifetimes: a shape without a duration stays until its source draws again (drop_frame_shapes), so a paused game
 * keeps its last frame's shapes; a shape with a duration ends after that many seconds of the list's clock, which
 * the renderer advances by game time in play and by real time outside it; the shapes the scripts' gizmo hooks draw
 * stay until the gizmos are drawn again (begin_gizmo_pass). The list stores nothing while disabled: a host that
 * shows gizmos enables it, the player leaves it off.
 */
class debug_draw_list
{
public:
    /// Shapes held at once, labels included; past it new shapes are dropped.
    static constexpr std::size_t MAX_SHAPES = 16384;
    /// Labels held at once; past it new labels are dropped.
    static constexpr std::size_t MAX_LABELS = 512;
    /// Bytes of a label's text; longer text is cut at a character boundary.
    static constexpr std::size_t MAX_LABEL_BYTES = 256;

    debug_draw_list();

    /// Turns the list on or off; turning it off drops every shape.
    void set_enabled(bool enabled);
    auto is_enabled() const -> bool;

    /**
     * @brief Adds a shape.
     * @return Whether it was kept: the list is on, under its caps, and the shape's values are numbers.
     */
    auto add(debug_shape shape) -> bool;

    /**
     * @brief Starts a frame: game shapes drawn without a duration are dropped when the scripts are about to update
     * (@p scripts_update; a paused game keeps them), and the clock advances by @p seconds.
     */
    void begin_frame(bool scripts_update, double seconds);
    /// Play ends: every game shape is dropped and each cap may warn again.
    void end_play();

    /// Advances the clock by @p seconds and drops the shapes whose duration has passed.
    void advance(double seconds);
    /// The clock the durations count on, in seconds.
    auto get_time() const -> double;

    /// Drops the shapes of @p source drawn without a duration: the source is about to draw them again.
    void drop_frame_shapes(debug_draw_source source);
    /// Drops every shape of @p source.
    void clear(debug_draw_source source);

    /**
     * @brief Starts drawing the gizmos of @p scn, the shapes the scripts' gizmo hooks draw: the gizmo shapes drawn
     * before are dropped, and until end_gizmo_pass every shape added is a gizmo of @p scn that stays until the gizmos
     * are drawn again, whatever duration it asks for.
     */
    void begin_gizmo_pass(const scene* scn);
    /// Ends the gizmo pass: the shapes added after it are game shapes again.
    void end_gizmo_pass();
    /// Drops every shape.
    void clear();
    /// Lets each cap warn once more (a new play session).
    void reset_cap_warnings();

    auto get_shapes() const -> const std::vector<debug_shape>&;
    /// Whether any shape belongs to @p scn.
    auto has_shapes_of(const scene* scn) const -> bool;
    /// Seconds before @p shape ends; negative for a shape without a duration.
    auto get_seconds_left(const debug_shape& shape) const -> double;

    /// The id of a script type's name, made on first use; 0 for an empty name.
    auto intern_script_type(hpp::string_view name) -> std::uint32_t;
    /// The name of a script type id; empty for 0 or an id the list did not give.
    auto get_script_type_name(std::uint32_t id) const -> const std::string&;

private:
    void warn_cap(bool& warned, const char* message);

    std::vector<debug_shape> shapes_;
    std::size_t label_count_{};
    /// The scene whose gizmos are drawn now, between begin_gizmo_pass and end_gizmo_pass.
    const scene* gizmo_pass_scene_{};
    bool is_gizmo_pass_{};
    double time_{};
    bool enabled_{};
    bool warned_shapes_{};
    bool warned_labels_{};
    std::vector<std::string> script_type_names_;
    std::unordered_map<std::string, std::uint32_t> script_type_ids_;
};

} // namespace unravel
