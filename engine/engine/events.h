#pragma once
#include <engine/engine_export.h>

#include <base/basetypes.hpp>
#include <context/context.hpp>
#include <engine/frame_times.h>
#include <hpp/event.hpp>
#include <ospp/event.h>

namespace unravel
{

/**
 * @brief Slot priorities for the frame events.
 *
 * hpp::event stores slots in a multimap ordered by descending priority, so a
 * higher value runs earlier. Slots that share a priority fall back to
 * registration order, which depends on whether a system connects from its
 * constructor (ctx.add<>) or from init() - a distinction no caller should have
 * to reason about. Anything with a real ordering contract states it here.
 */
struct frame_update_priority
{
    /// Play-mode state transitions. Must observe the frame before anyone else.
    static constexpr int64_t play_mode = 10000;

    /// What scripts draw for the frames until they update again (instanced draws) is dropped. After the play-mode
    /// transitions, which settle whether scripts update this frame; before every system that may run scripts.
    static constexpr int64_t script_draws_reset = 5000;

    /// Selection and gizmo bookkeeping while scenes are edited.
    static constexpr int64_t editing = 1000;

    /// The navigation commit point (nav_world::sync): finished tiles are swapped into the meshes here and nowhere
    /// else, because Detour links neighbouring tiles as one goes in and the mesh must not be read while it changes.
    /// After the editing band, whose bake service queues builds; before every system and script that queries or walks
    /// the mesh this frame.
    static constexpr int64_t navigation_sync = 500;

    /// Default band: scene systems (transforms, cameras, models, animation,
    /// probes). Ordering within the band is registration
    /// order and is deliberately not contractual.
    static constexpr int64_t scene_systems = 0;

    /// Physics fixed steps. After the scene-system band, so kinematic bodies and ragdoll hitboxes follow this frame's
    /// animation, and the bones a simulating ragdoll writes are not overwritten by it. Before scripts, which see the
    /// stepped world.
    static constexpr int64_t physics = -500;

    /// Gameplay scripts. Runs AFTER the scene-system band so script code sees a
    /// fully evaluated animation pose: animation_system rewrites every animated
    /// bone's local transform, so bone writes made before it (IK, procedural
    /// offsets) would be discarded in the same frame. Writes made here still
    /// land before model_system's skinning pass, which runs in
    /// on_frame_before_render.
    static constexpr int64_t scripts = -1000;

    /// The navigation crowd steps (nav_agent_system): Nav Agents and the members of script groups move this frame.
    /// After scripts, so the destinations they set this frame are walked toward at once; before LateUpdate, so a follow
    /// camera sees where the agents went.
    static constexpr int64_t navigation_crowd = -2000;

    /// Physics shows the characters on a body that moved since the fixed steps where it took them. After the scripts
    /// and the crowd, which move platforms; before LateUpdate, so a follow camera sees them there.
    static constexpr int64_t physics_riders = -3000;

    /// Script LateUpdate - after every other frame-update consumer but physics_late and audio, which have to see what
    /// it did.
    static constexpr int64_t scripts_late = -100000;

    /// Physics after every script, LateUpdate included: a ragdoll whose character a script moved since the fixed
    /// steps is shown again where its bodies are, so the move does not carry the shown pose along for a frame. The
    /// characters on a body that LateUpdate moved are shown where it took them.
    static constexpr int64_t physics_late = -200000;

    /// Audio: starts what the frame played and hears it from where the frame left the listener and the sources. After
    /// every script, so a sound that a script plays and then sets up is judged at the voice cap by all of it.
    static constexpr int64_t audio = -250000;

    /// A host calls the scripts' gizmo hooks (OnDrawGizmos, OnDrawGizmosSelected): after every other consumer, so
    /// the gizmos show where this frame left each entity.
    static constexpr int64_t script_gizmos = -300000;
};

struct events
{
    /// engine loop events
    hpp::event<void(rtti::context&, const frame_times&)> on_frame_begin;
    hpp::event<void(rtti::context&, const frame_times&)> on_frame_update;
    /// One fixed physics step, in game time.
    hpp::event<void(rtti::context&, delta_t)> on_frame_fixed_update;
    hpp::event<void(rtti::context&, const frame_times&)> on_frame_before_render;
    hpp::event<void(rtti::context&, const frame_times&)> on_frame_render;
    hpp::event<void(rtti::context&, const frame_times&)> on_frame_end;

    /// engine play events
    hpp::event<void(rtti::context&)> on_play_before_begin;
    hpp::event<void(rtti::context&)> on_play_begin;
    hpp::event<void(rtti::context&)> on_play_end;
    hpp::event<void(rtti::context&)> on_play_after_end;


    hpp::event<void(rtti::context&)> on_pause;
    hpp::event<void(rtti::context&)> on_resume;
    hpp::event<void(rtti::context&)> on_project_opened;

    /// os events
    hpp::event<void(rtti::context&, os::event& e)> on_os_event;

    /// Application lifecycle (mobile platforms), raised as the platform reports it. On Android no
    /// frame runs between on_app_enter_background and on_app_enter_foreground: the event loop waits
    /// inside the platform until the application returns.
    hpp::event<void(rtti::context&)> on_app_enter_background;
    hpp::event<void(rtti::context&)> on_app_enter_foreground;
    hpp::event<void(rtti::context&)> on_app_low_memory;

    /// The backend lost the graphics device (gfx::is_device_lost): raised once, at the start of the next frame.
    /// Nothing draws from then on, while the program keeps its state; the host saves what it can and starts again
    /// or quits.
    hpp::event<void(rtti::context&)> on_graphics_device_lost;

    hpp::event<void(rtti::context&, const std::string& protocol, uint64_t version)> on_script_recompile;

    /// The script system loaded the library named @p library ("engine", "app"). Libraries built against it load
    /// after this.
    hpp::event<void(rtti::context&, const std::string& library)> on_script_library_loaded;
    /// The script system is about to unload the library named @p library ("engine", "app"). Libraries built against
    /// it unload here, before it: a library left loaded would keep it loaded.
    hpp::event<void(rtti::context&, const std::string& library)> on_script_library_unloading;

    void toggle_play_mode(rtti::context& ctx);
    void set_play_mode(rtti::context& ctx, bool play);
    void toggle_pause(rtti::context& ctx);
    void set_paused(rtti::context& ctx, bool paused);
    void skip_next_frame(rtti::context& ctx);
};

struct deploy
{

};

} // namespace unravel
