#pragma once
#include <engine/engine_export.h>

#include <engine/foliage/foliage_collision.h>
#include <engine/foliage/foliage_cull_constants.h>

#include <entt/entity/fwd.hpp>
#include <hpp/span.hpp>
#include <math/math.h>

#include <cstdint>
#include <vector>

namespace unravel
{

/// How many runs a body's trail fades out over: a point every recovery / this seconds of game time, at least
/// FOLIAGE_INTERACTION_TRAIL_STEP apart, so a moving body lays about this many stamps whatever the recovery.
constexpr float FOLIAGE_INTERACTION_TRAIL_RUNS = 4.0f;
constexpr float FOLIAGE_INTERACTION_TRAIL_STEP = 0.1f;
/// The share of a body's radius within which the newest point of its trail lies under it: the body bends the plants
/// there itself, so the point stays fresh and lays no stamp of its own until the body moves off it.
constexpr float FOLIAGE_INTERACTION_HELD_SHARE = 0.25f;
/// A body that moves farther in a frame than this many metres, and FOLIAGE_INTERACTION_JUMP_SPEED times the frame's
/// game time, jumped there: its trail breaks instead of running across.
constexpr float FOLIAGE_INTERACTION_JUMP = 5.0f;
constexpr float FOLIAGE_INTERACTION_JUMP_SPEED = 100.0f;
/// How far bodies turn a plant over at most, in radians: the top of a plant whose Interaction is 1, at a Wind Stiffness
/// of 0 and pushed in full, turns this far about its base toward the push, and its stem less lower down
/// (foliage_wind.sh's FOLIAGE_INTERACTION_TURN). About 83 degrees: the plant pressed nearly flat, and an upright one
/// clear of ground that rises up to about 7 degrees the way it is pushed.
constexpr float FOLIAGE_INTERACTION_TURN = 1.45f;
/// How high above its base's plane a part of a plant that bodies lay flat rests, as a share of the plant's height
/// (foliage_wind.sh's FOLIAGE_INTERACTION_FLOOR).
constexpr float FOLIAGE_INTERACTION_FLOOR = 0.02f;
/// The most stamps the bodies and their trails lay in a frame; each draw picks the FOLIAGE_INTERACTION_STAMPS of them
/// nearest its camera that reach its plants (select_foliage_interaction).
constexpr uint32_t FOLIAGE_INTERACTION_CANDIDATES = 1024;
/// The most bodies that bend plants in a frame, the ones nearest a camera: the rest of the stamps are their trails'.
constexpr uint32_t FOLIAGE_INTERACTION_BODIES = FOLIAGE_INTERACTION_CANDIDATES / 2;
/// The most points the bodies' trails keep past the ones under the bodies: past it the oldest leave first.
constexpr uint32_t FOLIAGE_INTERACTION_TRAIL_POINTS = 4 * FOLIAGE_INTERACTION_CANDIDATES;

/**
 * @brief A body that bends the plants around it, where it is or was: an upright capsule (foliage_interaction_body)
 * swept along the ground from @p position by @p run, so a trail bends the plants all along the way a body went. The
 * bottom of the capsule's axis, its radius, how much it bends (1 now, fading to 0 over the recovery, slowly at first),
 * how long its axis is, and the run in world x and z (0 for one place).
 */
struct foliage_interaction_stamp
{
    math::vec3 position{0.0f};
    float radius = 0.0f;
    float weight = 0.0f;
    float height = 0.0f;
    math::vec2 run{0.0f};
    /// Whether its sides are flat (a box's): it reaches as far across at every height of its axis and no farther up or
    /// down, where a rounded capsule's ends curve in.
    bool is_flat = false;
};

/**
 * @brief How bodies bend plants: stamps, the box they reach and a key of them. foliage_interactors lays every stamp of
 * a frame; each draw picks those that reach its plants (select_foliage_interaction), whose bends its cull works out
 * once a plant (get_foliage_interaction_bend, the cull kernel's foliage_cull_bend) and packs into the plant's record
 * (foliage_gpu_record::bend), which the FOLIAGE vertex variants read. Without stamps nothing bends and nothing is
 * worked out.
 */
struct foliage_interaction
{
    std::vector<foliage_interaction_stamp> stamps;
    /// The box the stamps reach, empty without stamps.
    math::bbox box;
    /// What the stamps are, whatever their order, for the caches of the shadows they move: it holds while the bodies
    /// rest.
    uint64_t key = 0;
    /// Whether bodies bend plants while the game runs, stamps or none (foliage_interactors): the types they lay over
    /// move in their shadows meanwhile, so the shadows' caches hold as bodies come and go.
    bool is_bending = false;

    /// Whether a stamp bends anything.
    auto is_active() const -> bool
    {
        return !stamps.empty();
    }

    /// Forgets the stamps.
    void clear();
};

/// The box @p stamp reaches: its capsule swept along its run.
ENGINE_EXPORT auto get_foliage_interaction_stamp_box(const foliage_interaction_stamp& stamp) -> math::bbox;

/**
 * @brief The stamps of @p all whose box meets @p bounds, at most FOLIAGE_INTERACTION_STAMPS, the ones nearest @p eye
 * first (a fading one as if farther), into @p out with their box and key: what bends the plants a draw holds within
 * @p bounds, seen from @p eye. With @p within, only those of them that meet it: a draw of part of the plants (their
 * shadows near the camera) bends them as the whole draw does.
 */
ENGINE_EXPORT void select_foliage_interaction(const foliage_interaction& all,
                                              const math::bbox& bounds,
                                              const math::vec3& eye,
                                              foliage_interaction& out,
                                              const math::bbox* within = nullptr);

/// The stamps of @p interaction as the cull kernel reads them (u_foliage_cull_stamps), two vectors a stamp: (x, y, z,
/// radius) and (weight, height, run x, run z), the height negative for a flat-sided stamp; @p out holds
/// 2 * FOLIAGE_INTERACTION_STAMPS. Returns the stamps written.
ENGINE_EXPORT auto write_foliage_interaction_stamps(const foliage_interaction& interaction, math::vec4* out)
    -> uint32_t;

/// The bits of the first FOLIAGE_INTERACTION_STAMPS stamps of @p interaction whose box meets @p box: the ones that can
/// bend a plant @p box holds.
ENGINE_EXPORT auto get_foliage_interaction_mask(const foliage_interaction& interaction, const math::bbox& box)
    -> uint32_t;

/**
 * @brief The bend of a plant whose box is about @p centre with @p half_size (half its width across the ground, half its
 * height), in world x and z, from the stamps of @p interaction whose bits @p mask holds. Each stamp whose capsule (as
 * wide as it is at the plant's nearest height between its foot and its top, from the nearest place along its run) or
 * its wake (FOLIAGE_INTERACTION_WAKE of that width past it, at most FOLIAGE_INTERACTION_MAX_WAKE) reaches into the
 * plant pushes the plant away, fully where the capsule reaches FOLIAGE_INTERACTION_FULL_DEPTH of the plant's half width
 * into it and less out to the wake's edge, times its weight: the plant bends the way the pushes add up to, as far as
 * the strongest pushes it, so stamps that overlap never bend it further than one.
 */
ENGINE_EXPORT auto get_foliage_interaction_bend(const foliage_interaction& interaction,
                                                const math::vec3& centre,
                                                const math::vec2& half_size,
                                                uint32_t mask = 0xffffffffu) -> math::vec2;

/// @p bend (each part -1 to 1) as one float a plant's record carries: two whole steps that a float holds exactly, 0 for
/// no bend (foliage_instance.sh's foliage_instance_bend reads it).
ENGINE_EXPORT auto pack_foliage_interaction_bend(const math::vec2& bend) -> float;

/// The bend pack_foliage_interaction_bend packed into @p packed.
ENGINE_EXPORT auto unpack_foliage_interaction_bend(float packed) -> math::vec2;

/**
 * @class foliage_interactors
 * @brief The bodies that bend plants, from frame to frame, and their trails. Each frame every body
 * (gather_foliage_interaction_bodies) stamps where it is, the FOLIAGE_INTERACTION_BODIES nearest a camera when
 * there are more. Every recovery / FOLIAGE_INTERACTION_TRAIL_RUNS seconds of game time, a body that moved off the
 * newest point of its trail leaves a new one where it is; each point stamps the run to the next one, the newest the run
 * to the body, so the plants all along the way stay bent, and the points fade out over the recovery. The newest point
 * stays fresh while the body lies on it, so a resting body lays one stamp, and the shadow caches its key, as it is. A
 * body that goes leaves a last point where it was last seen, and one that jumps (FOLIAGE_INTERACTION_JUMP) or comes
 * back starts a new trail.
 */
class ENGINE_EXPORT foliage_interactors
{
public:
    /**
     * @brief Lays the frame's stamps from the bodies of @p registry, the ones nearest @p eyes first when there are more
     * than it takes, at game time @p time (seconds), their trails fading over @p recovery seconds. A recovery of 0 or
     * less bends nothing and forgets the trails.
     */
    void update(entt::registry& registry, hpp::span<const math::vec3> eyes, double time, float recovery);

    /// Lays the frame's stamps from @p bodies, as update does with the bodies it gathers.
    void update(const std::vector<foliage_interaction_body>& bodies,
                hpp::span<const math::vec3> eyes,
                double time,
                float recovery);

    /// Forgets the trails and bends nothing: play begins or ends, or no plant bends.
    void reset();

    /// Every stamp of the frame.
    auto get_interaction() const -> const foliage_interaction&
    {
        return interaction_;
    }

private:
    struct trail_point
    {
        foliage_interaction_body body;
        double time = 0.0;
        /// Whether the point follows its body, which is there this frame: the body stamps where it is.
        bool is_live = false;
        /// Whether its body lies on the point this frame: it stays fresh and the body stamps it.
        bool is_held = false;
        /// Whether its body's trail breaks after the point: the body went, or jumped.
        bool ends = false;
    };

    void take_bodies(const std::vector<foliage_interaction_body>& bodies, hpp::span<const math::vec3> eyes);
    void age_trail(double time, float recovery);
    void follow_bodies(double time);
    void extend_trail(double time, float recovery);
    void trim_trail();
    void lay_stamps(hpp::span<const math::vec3> eyes, double time, float recovery);
    void sort_trail();

    std::vector<foliage_interaction_body> gathered_;
    std::vector<foliage_interaction_body> bodies_;
    /// Every body's points, each body's oldest first.
    std::vector<trail_point> trail_;
    /// The points of trail_ by body, each body's oldest first: where each one's next point is.
    std::vector<uint32_t> by_body_;
    /// The stamps of the trails, before the ones nearest a camera are kept when there are too many.
    std::vector<foliage_interaction_stamp> trail_stamps_;
    double last_trail_time_ = 0.0;
    bool has_trail_time_ = false;
    foliage_interaction interaction_;
};

} // namespace unravel
