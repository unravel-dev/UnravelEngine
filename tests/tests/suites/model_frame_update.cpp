/*
 * Validation suite for the models' frame update (model_system::on_frame_update): armatures and pending materials.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "model frame update"
 *
 * The update asks every model whether it needs anything (model_component::needs_init), in parallel when there are many,
 * and works on the ones that do. A state the question misses would leave a model without its nodes, so these pin that it is asked right:
 *   - a model gets the nodes of its mesh, one that needs nothing is left alone, and an inactive one waits;
 *   - a mesh change builds the new nodes and leaves the old ones to be taken as stale, also when the new mesh has none;
 *   - the static flag a skinned mesh took comes back with a mesh without bones;
 *   - in a scene large enough to ask in parallel, every model that needs something is found;
 *   - a mesh still loading and default materials still pending count as something to do;
 *   - after an update no active model needs anything, whatever it needed before.
 *
 * Headless safe: the meshes keep their vertices in system memory.
 */

#include "../tests.h"
#include "scene_asset_fixture.h"

#include <engine/assets/asset_manager.h>
#include <engine/ecs/components/tag_component.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/scene.h>
#include <engine/engine.h>
#include <engine/rendering/ecs/components/model_component.h>
#include <engine/rendering/ecs/systems/model_system.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/mesh_shape.h>
#include <engine/threading/threader.h>

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

using namespace unravel::test;
using namespace unravel;

namespace
{

/// What a frame update test mesh has besides its cube.
enum class update_mesh_kind : uint8_t
{
    plain,
    nodes,
    skinned,
    /// A bone, and no node tree that could hold it.
    bones_only,
};

/// A cube, with a "<name> Root" node over a "<name> Part" one when its kind has nodes, and a bone on Part when it has
/// bones.
auto make_update_mesh(const std::string& name, update_mesh_kind kind) -> asset_handle<mesh>
{
    const bool has_nodes = kind == update_mesh_kind::nodes || kind == update_mesh_kind::skinned;
    const bool has_bones = kind == update_mesh_kind::skinned || kind == update_mesh_kind::bones_only;
    mesh::load_data data;
    mesh_shape shape;
    shape.kind = mesh_shape_kind::cube;
    check(build_shape_load_data(shape, data), name + ": the cube is built");
    if(has_nodes)
    {
        data.root_node = std::make_unique<mesh::armature_node>();
        data.root_node->name = name + " Root";
        auto part = std::make_unique<mesh::armature_node>();
        part->name = name + " Part";
        part->submeshes = {0};
        data.root_node->children.push_back(std::move(part));
    }
    if(has_bones)
    {
        data.submeshes.front().skinned = true;
        skin_bind_data::bone_influence bone;
        bone.bone_id = name + " Part";
        for(uint32_t v = 0; v < data.vertex_count; ++v)
        {
            bone.influences.push_back({v, 1.0f});
        }
        data.skin_data.add_bone(bone);
        check(mesh::apply_skin_to_load_data(data), name + ": the skin is baked");
    }
    auto result = std::make_shared<mesh>();
    check(result->load_mesh(std::move(data), false), name + ": the mesh loads");
    const auto handle = publish_asset("engine:/embedded/model_frame_update_test/" + name, result);
    handle.get();
    return handle;
}

auto make_update_model(const asset_handle<mesh>& first_lod) -> model
{
    model result;
    result.set_lod(first_lod, 0);
    return result;
}

auto add_update_model(scene& scn, const std::string& name, const asset_handle<mesh>& first_lod, bool is_active) -> entt::handle
{
    auto entity = scene::create_entity(*scn.registry, name);
    entity.get<transform_component>().set_active(is_active);
    entity.emplace<model_component>().set_model(make_update_model(first_lod));
    return entity;
}

/// The names of the nodes the model's armature binds.
auto get_node_names(entt::handle entity) -> std::vector<std::string>
{
    std::vector<std::string> names;
    for(const auto& node : entity.get<model_component>().get_armature_entities())
    {
        names.push_back(node.get<tag_component>().name);
    }
    return names;
}

/// Runs one update and checks what holds after any: no active model needs anything.
void run_model_update(model_system& system, scene& scn, const std::string& when)
{
    system.on_frame_update(scn, frame_times{});
    uint32_t needing = 0;
    scn.registry->view<model_component, active_component>().each(
        [&](auto /*entity*/, const model_component& model_comp, const active_component& /*active*/)
        {
            needing += model_comp.needs_init() ? 1 : 0;
        });
    check(needing == 0, when + ": no active model needs anything after the update");
}

void test_update_builds_missing_armatures()
{
    std::printf("test_update_builds_missing_armatures\n");
    const auto plain = make_update_mesh("Plain", update_mesh_kind::plain);
    const auto nodes = make_update_mesh("Nodes", update_mesh_kind::nodes);
    const auto skinned = make_update_mesh("Skinned", update_mesh_kind::skinned);
    const std::vector<std::string> expected_nodes{"Nodes Root", "Nodes Part"};
    const std::vector<std::string> expected_skinned{"Skinned Root", "Skinned Part"};

    scene scn("model frame update");
    model_system system;
    const auto a = add_update_model(scn, "Plain", plain, true);
    const auto b = add_update_model(scn, "Nodes", nodes, true);
    const auto c = add_update_model(scn, "Skinned", skinned, true);
    const auto d = add_update_model(scn, "Inactive", nodes, false);
    const auto bones_only = add_update_model(scn, "Bones only", make_update_mesh("Bones", update_mesh_kind::bones_only), true);
    auto empty = scene::create_entity(*scn.registry, "No mesh");
    empty.emplace<model_component>();
    check(!a.get<model_component>().needs_init(), "a mesh without nodes needs nothing");
    check(!empty.get<model_component>().needs_init(), "nor does a model without a mesh");
    check(!bones_only.get<model_component>().needs_init(), "nor does one with bones that no node can hold");
    check(b.get<model_component>().needs_init(), "a mesh with nodes needs them built");

    run_model_update(system, scn, "first update");
    check(get_node_names(a).empty(), "the plain model has no nodes");
    check(get_node_names(b) == expected_nodes, "the model with nodes got them");
    check(get_node_names(c) == expected_skinned, "the skinned model got its nodes");
    check(!c.get<model_component>().is_static(), "a skinned model is not static");
    check(get_node_names(d).empty(), "the inactive model waits");

    d.get<transform_component>().set_active(true);
    run_model_update(system, scn, "after activating");
    check(get_node_names(d) == expected_nodes, "an activated model gets its nodes with the next update");

    // The nodes are gone, as after a load that dropped them.
    b.get<model_component>().set_armature_entities({});
    run_model_update(system, scn, "after losing its nodes");
    check(get_node_names(b) == expected_nodes, "a model that lost its nodes gets them back");
}

void test_update_follows_a_mesh_change()
{
    std::printf("test_update_follows_a_mesh_change\n");
    const auto plain = make_update_mesh("Plain", update_mesh_kind::plain);
    const auto nodes = make_update_mesh("Nodes", update_mesh_kind::nodes);
    const auto skinned = make_update_mesh("Skinned", update_mesh_kind::skinned);

    scene scn("model mesh change");
    model_system system;
    const auto entity = add_update_model(scn, "Model", skinned, true);
    auto& model_comp = entity.get<model_component>();
    run_model_update(system, scn, "with the first mesh");
    check(!model_comp.has_stale_armature_entities(), "a first mesh leaves nothing stale");
    const auto first_root = model_comp.get_armature_entities().front();

    model_comp.set_model(make_update_model(nodes));
    check(model_comp.needs_init(), "a mesh change needs the new nodes");
    run_model_update(system, scn, "with the second mesh");
    check(get_node_names(entity) == std::vector<std::string>{"Nodes Root", "Nodes Part"}, "the new mesh's nodes are bound");
    check(model_comp.is_static(), "a mesh without bones gives the static flag back");
    check(model_comp.has_stale_armature_entities(), "the old nodes are stale");
    const auto stale = model_comp.take_stale_armature_entities();
    check(stale.size() == 1 && stale.front() == first_root, "from their root down");
    check(!model_comp.has_stale_armature_entities(), "and are handed over once");

    // Nothing to build: only the old nodes to settle.
    const auto second_root = model_comp.get_armature_entities().front();
    model_comp.set_model(make_update_model(plain));
    check(model_comp.needs_init(), "a change to a mesh without nodes still settles the old ones");
    run_model_update(system, scn, "with a mesh without nodes");
    const auto last_stale = model_comp.take_stale_armature_entities();
    check(last_stale.size() == 1 && last_stale.front() == second_root, "the last nodes are stale too");

    // The same without any mesh.
    model_comp.set_model(make_update_model(skinned));
    run_model_update(system, scn, "with a skinned mesh again");
    model_comp.set_model(model{});
    check(model_comp.needs_init(), "a removed mesh settles its nodes");
    run_model_update(system, scn, "without a mesh");
    check(model_comp.has_stale_armature_entities() && model_comp.is_static(), "its nodes are stale and its static flag is back");
}

void test_unfinished_loads_need_the_update()
{
    std::printf("test_unfinished_loads_need_the_update\n");
    const auto plain = make_update_mesh("Plain", update_mesh_kind::plain);
    scene scn("model pending");
    model_system system;
    const auto entity = add_update_model(scn, "Pending materials", plain, true);
    auto pending = make_update_model(plain);
    pending.set_default_materials_pending(true);
    entity.get<model_component>().set_model(pending);
    check(entity.get<model_component>().needs_init(), "pending default materials need the update");
    run_model_update(system, scn, "with the materials' mesh loaded");

    // A mesh nothing has loaded yet: the question must not wait for it, and the update does.
    const auto loaded = make_update_mesh("Nodes", update_mesh_kind::nodes).get();
    asset_handle<mesh> late;
    late.set_internal_ids(hpp::uuid{}, "engine:/embedded/model_frame_update_test/Late");
    late.set_internal_job(engine::context()
                              .get_cached<threader>()
                              .pool
                              ->create_job("Late mesh",
                                           [loaded]()
                                           {
                                               return loaded;
                                           })
                              .share());
    const auto late_entity = add_update_model(scn, "Late", late, true);
    check(late_entity.get<model_component>().needs_init(), "a mesh still loading needs the update");
    run_model_update(system, scn, "with the late mesh");
    check(get_node_names(late_entity) == std::vector<std::string>{"Nodes Root", "Nodes Part"},
          "the update waited for the mesh and built its nodes");
}

void test_update_finds_the_few_among_many()
{
    std::printf("test_update_finds_the_few_among_many\n");
    // Well past the count from which the update asks in parallel (MIN_PARALLEL_PENDING_CHECKS, model_system.cpp).
    constexpr uint32_t model_count = 4000;
    constexpr uint32_t with_nodes_every = 97;
    const auto plain = make_update_mesh("Plain", update_mesh_kind::plain);
    const auto nodes = make_update_mesh("Nodes", update_mesh_kind::nodes);
    scene scn("model frame update, many");
    model_system system;
    std::vector<entt::handle> with_nodes;
    for(uint32_t i = 0; i < model_count; ++i)
    {
        const bool has_nodes = i % with_nodes_every == 0;
        const auto entity = add_update_model(scn, "Model", has_nodes ? nodes : plain, true);
        if(has_nodes)
        {
            with_nodes.push_back(entity);
        }
    }
    run_model_update(system, scn, "among many");
    uint32_t built = 0;
    for(const auto entity : with_nodes)
    {
        built += entity.get<model_component>().get_armature_entities().size() == 2 ? 1 : 0;
    }
    check_eq(built, uint32_t(with_nodes.size()), "each model with nodes got them");
}

void run_model_frame_update(rtti::context& ctx)
{
    RUN_CASE(test_update_builds_missing_armatures());
    RUN_CASE(test_update_follows_a_mesh_change());
    RUN_CASE(test_unfinished_loads_need_the_update());
    RUN_CASE(test_update_finds_the_few_among_many());
    auto& am = ctx.get_cached<asset_manager>();
    for(const auto* name : {"Plain", "Nodes", "Skinned", "Bones"})
    {
        am.unload_asset<mesh>(std::string("engine:/embedded/model_frame_update_test/") + name);
    }
}

} // namespace

REGISTER_TEST_SUITE("model frame update", run_model_frame_update)
