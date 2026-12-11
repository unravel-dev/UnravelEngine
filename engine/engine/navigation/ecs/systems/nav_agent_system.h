#pragma once
#include <engine/engine_export.h>

#include <context/context.hpp>
#include <engine/frame_times.h>
#include <engine/navigation/nav_crowd.h>

#include <entt/entity/fwd.hpp>
#include <entt/entity/handle.hpp>

#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace unravel
{
class nav_world;
class nav_agent_component;

/// A script's horde: crowd members with no entity, which the script places and reads by member number.
struct nav_group
{
    /// How every member walks.
    nav_agent_params params;
    /// By member number; an invalid id for a number not in use.
    std::vector<nav_agent_id> members;
    /// Member numbers free for the next member, the lowest last.
    std::vector<uint32_t> free;

    /// How many member numbers are in use.
    auto get_count() const -> size_t
    {
        return members.size() - free.size();
    }
};

/**
 * @class nav_agent_system
 * @brief Steps the navigation crowd while the game runs, at frame_update_priority::navigation_crowd: after scripts set
 * destinations, before LateUpdate reads where the agents went.
 *
 * Each step it takes in the Nav Agents of the scene's active entities (new ones join the crowd, removed or deactivated
 * ones leave it), tells the crowd where the entities moved by a character controller or a script went and where the
 * followed targets stand, steps the crowd, then moves the entities the agents move. Script groups (NavGroup) are members of the same crowd with no
 * entity. Play's end drops the crowd and every group.
 */
class ENGINE_EXPORT nav_agent_system
{
public:
    nav_agent_system();
    ~nav_agent_system();
    nav_agent_system(const nav_agent_system&) = delete;
    auto operator=(const nav_agent_system&) -> nav_agent_system& = delete;

    auto init(rtti::context& ctx) -> bool;
    auto deinit(rtti::context& ctx) -> bool;

    auto get_crowd() -> nav_crowd&;
    auto get_crowd() const -> const nav_crowd&;

    /**
     * @brief The crowd member of @p entity's Nav Agent, made now when it has none: a script may give an agent a
     * destination before the crowd first stepped. Invalid for an entity without a Nav Agent, or an inactive one.
     */
    auto ensure_agent(entt::handle entity) -> nav_agent_id;

    /// The entity whose Nav Agent is crowd member @p id; a null entity for a group member or an id not alive.
    auto find_entity(nav_agent_id id) const -> entt::entity;

    /// The key the crowd follows @p entity by, and the entity of a key.
    static auto get_follow_key(entt::entity entity) -> uint64_t;
    static auto get_followed_entity(uint64_t key) -> entt::entity;

    /// The crowd params of a Nav Agent.
    static auto make_params(const nav_agent_component& agent) -> nav_agent_params;

    /**
     * @brief Gives @p entity's Nav Agent the areas @p filter, a script's NavFilter, keeps off and the cost it gives each
     * area: they stay until play ends, whatever its component says. Its agent type stays the component's.
     */
    void set_agent_filter(entt::handle entity, const nav_query_filter& filter);

    /**
     * @brief Puts @p entity's Nav Agent at @p point at once, and the entity and its character controller with it:
     * scripts after this one see it moved, and the agent does not follow the controller back. Returns false when it
     * has no agent.
     */
    auto warp_agent(entt::handle entity, const math::vec3& point) -> bool;

    /// Makes a group of at most @p capacity members that walk by @p params; returns its id, never 0.
    auto create_group(const nav_agent_params& params, uint32_t capacity) -> uint32_t;
    /// Removes the group and its members.
    void destroy_group(uint32_t group);
    /// The group; null for an id not in use.
    auto find_group(uint32_t group) -> nav_group*;
    auto find_group(uint32_t group) const -> const nav_group*;
    /// Adds a member at @p position; returns its number, or -1 when the group is full.
    auto add_group_member(uint32_t group, const math::vec3& position) -> int32_t;
    void remove_group_member(uint32_t group, int32_t member);
    /// The crowd member of a group member; invalid for a number not in use.
    auto get_group_member(uint32_t group, int32_t member) const -> nav_agent_id;
    /// Gives every member of the group @p params.
    void set_group_params(uint32_t group, const nav_agent_params& params);

    /**
     * @brief One step: takes in @p registry's Nav Agents, steps the crowd over @p world by @p dt seconds and moves the
     * entities. What the frame event runs while the game runs; tests call it directly.
     */
    void update(entt::registry& registry, const nav_world& world, float dt, const nav_crowd_settings& settings);

    /// Drops every agent and group: the end of play.
    void reset();

private:
    /// What the system knows of a crowd member that is a Nav Agent.
    struct member
    {
        entt::entity entity{};
        nav_agent_id id{};
        /// Where the agent last placed its entity, relative to its parent, to tell a teleport from its own move: a
        /// parent that moves the entity is no teleport.
        math::vec3 written{0.0f};
        bool has_written = false;
        /// The areas and costs a script gave the agent; its agent type is not read.
        nav_query_filter script_filter;
    };

    void on_frame_update(rtti::context& ctx, const frame_times& times);
    void on_play_change(rtti::context& ctx);
    auto add_agent(entt::handle entity, nav_agent_component& agent) -> nav_agent_id;
    void take_in_agents(entt::registry& registry);
    void locate_targets(entt::registry& registry);
    void move_entities(entt::registry& registry, float dt);

    nav_crowd crowd_;
    /// By crowd index: the Nav Agent members.
    std::vector<member> members_;
    std::unordered_map<uint32_t, nav_group> groups_;
    uint32_t next_group_ = 1;
    std::shared_ptr<int> sentinel_ = std::make_shared<int>(0);
};

} // namespace unravel
