/**
 * Validation suite: the morph deform pass's streams over frames (morph_deformer), on bgfx's Noop renderer.
 *
 * Run:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "morph deform"
 *
 * The Noop device runs no compute, so the CPU path deforms; the streams' handles and the binding a model's draws read
 * are what the checks follow: a new shape takes a stream of its own, a still model writes nothing, a weight change
 * writes the other stream and keeps the drawn one as the previous shape, a model no view used and no camera sees
 * keeps its shape, and one coming into a camera's view takes its shape that frame with no motion of its own. The pass
 * looks only at the models model_system's walk picked: the ones whose weights move their mesh, and one that stopped
 * morphing until its draws stop reading streams. The pages the streams of a mesh lie in (morph_mesh_streams) are followed
 * for both paths, as models come and go.
 */

#include "../tests.h"
#include "scene_asset_fixture.h"

#include <engine/assets/asset_manager.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/scene.h>
#include <engine/engine.h>
#include <engine/rendering/ecs/components/camera_component.h>
#include <engine/rendering/ecs/components/model_component.h>
#include <engine/rendering/ecs/systems/model_system.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/morph_deform_streams.h>
#include <engine/rendering/morph_deformer.h>
#include <engine/rendering/morph_targets.h>
#include <graphics/graphics.h>
#include <graphics/vertex_decl.h>

#include <array>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace unravel::test;
using namespace unravel;

namespace
{

constexpr const char* DEFORM_MESH_KEY = "engine:/embedded/morph_deform_test/triangle";
constexpr const char* PLAIN_MESH_KEY = "engine:/embedded/morph_deform_test/cube";

/// A triangle in the unit box at the origin whose vertex 0 rises under Open and vertex 1 under Lift.
auto make_deform_triangle() -> std::shared_ptr<mesh>
{
    mesh::load_data data;
    data.vertex_format = gfx::mesh_vertex::get_layout();
    data.vertex_count = 3;
    data.vertex_data.resize(size_t(data.vertex_count) * data.vertex_format.getStride());
    const std::array<math::vec3, 3> positions{math::vec3(0.0f, 0.0f, 0.0f), math::vec3(1.0f, 0.0f, 0.0f), math::vec3(0.0f, 1.0f, 0.0f)};
    for(uint32_t v = 0; v < 3; ++v)
    {
        const float position[4] = {positions[v].x, positions[v].y, positions[v].z, 1.0f};
        bgfx::vertexPack(position, false, bgfx::Attrib::Position, data.vertex_format, data.vertex_data.data(), v);
    }
    data.triangle_data = {mesh::triangle{0, {0, 1, 2}}};
    data.triangle_count = 1;
    mesh::submesh only;
    only.vertex_start = 0;
    only.vertex_count = 3;
    only.face_start = 0;
    only.face_count = 1;
    data.submeshes = {only};
    data.material_count = 1;
    data.bbox = math::bbox(math::vec3(0.0f), math::vec3(1.0f, 1.0f, 0.0f));
    morph_target_builder builder;
    builder.add("Open", 0.0f, {{0, math::vec3(0.0f, 0.25f, 0.0f), math::vec3(0.0f)}});
    builder.add("Lift", 0.0f, {{1, math::vec3(0.0f, 0.5f, 0.0f), math::vec3(0.0f)}});
    data.morph_targets = builder.build(0.0f, 0.0f);
    auto result = std::make_shared<mesh>();
    check(result->load_mesh(std::move(data), true), "the morph triangle loads with GPU buffers");
    return result;
}

/// The streams a model's draws read now: what the checks compare across frames.
struct drawn_streams
{
    bool bound{};
    morph_stream current;
    morph_stream previous;
    bool readable{};
};

auto read_streams(const model_component& model, const void* deformed_mesh) -> drawn_streams
{
    const auto* binding = model.get_morph_deform_binding();
    if(binding == nullptr || !binding->deforms(deformed_mesh))
    {
        return {};
    }
    return {true, binding->current, binding->previous, binding->is_shader_readable};
}

/// The next render frame, in which the model counts as drawn last frame when @p drawn.
void next_frame(model_component& model, bool drawn)
{
    gfx::frame();
    if(drawn)
    {
        model.set_last_render_frame(gfx::get_render_frame() - 1);
    }
}

/// A camera at @p position looking along +z, or -z when @p looks_away.
void place_camera(entt::handle camera_entity, const math::vec3& position, bool looks_away)
{
    auto& transform = camera_entity.get<transform_component>();
    transform.set_position_global(position);
    transform.set_rotation_euler_global(math::vec3(0.0f, looks_away ? 180.0f : 0.0f, 0.0f));
    camera_entity.get<camera_component>().update(transform.get_transform_global());
}

void test_streams_over_frames(rtti::context& ctx)
{
    auto& am = ctx.get_cached<asset_manager>();
    am.unload_asset<mesh>(DEFORM_MESH_KEY);
    const auto handle = am.get_asset_from_instance<mesh>(DEFORM_MESH_KEY, make_deform_triangle());
    const void* deformed_mesh = handle.get().get();

    morph_deformer deformer;
    check(deformer.init(ctx), "the deform pass starts");
    // The Noop device reports compute, but the runner compiles no shader: the programs stay empty and the CPU deforms.
    check(!deformer.uses_compute(), "without its compute programs the pass deforms on the CPU");

    scene scn("morph deform");
    auto face = scene::create_entity(*scn.registry, "Face");
    auto& model = face.emplace<model_component>();
    unravel::model lods;
    lods.set_lods({handle});
    model.set_model(lods);
    model_system system;
    std::vector<entt::entity> picked;
    // A frame in which the model counts as drawn last frame when @p drawn.
    const auto run_frame = [&](bool drawn)
    {
        next_frame(model, drawn);
        picked = system.on_frame_before_render(scn, frame_times{});
        deformer.update(scn, picked);
    };

    // A model drawn last frame takes its first shape into one stream, which stands for the previous shape too.
    model.set_morph_weight("Open", 1.0f);
    run_frame(true);
    const auto first = read_streams(model, deformed_mesh);
    check(first.bound && first.current == first.previous, "a new shape draws from one stream, with no motion of its own");
    check(!first.readable, "the CPU path's streams have no shader view");

    // Still since last frame: nothing is written.
    run_frame(true);
    const auto still = read_streams(model, deformed_mesh);
    check(still.bound && still.current == first.current && still.previous == first.current,
          "a model whose weights hold still keeps drawing the same stream");

    // A change writes the other stream; the one drawn last frame becomes the previous shape.
    model.set_morph_weight("Open", 0.5f);
    run_frame(true);
    const auto changed = read_streams(model, deformed_mesh);
    check(changed.bound && changed.current != first.current && changed.previous == first.current,
          "a weight change draws from the other stream, the last one being the previous shape");

    // No view used it for two frames and no camera sees it: it keeps the shape it left with.
    next_frame(model, false);
    model.set_morph_weight("Lift", 1.0f);
    run_frame(false);
    const auto gated = read_streams(model, deformed_mesh);
    check(picked.empty() && gated.bound && gated.current == changed.current && gated.previous == changed.previous,
          "a model no view used and no camera sees is not deformed when its weights change");

    auto camera_entity = scene::create_entity(*scn.registry, "Camera");
    camera_entity.emplace_or_replace<active_component>();
    camera_entity.emplace<camera_component>().set_viewport_size({64, 64});
    place_camera(camera_entity, math::vec3(0.5f, 0.5f, -3.0f), true);
    model.set_morph_weight("Lift", 0.75f);
    run_frame(false);
    const auto looked_away = read_streams(model, deformed_mesh);
    check(picked.empty() && looked_away.bound && looked_away.current == changed.current && looked_away.previous == changed.previous,
          "nor while the only camera looks away from it");

    // A camera turns to it: it takes its shape this frame, with no motion of its own.
    place_camera(camera_entity, math::vec3(0.5f, 0.5f, -3.0f), false);
    run_frame(false);
    const auto entered = read_streams(model, deformed_mesh);
    check(entered.bound && entered.current == entered.previous,
          "a model coming into a camera's view is deformed that frame, its previous shape the same stream");

    // Every weight at 0: the mesh's own buffer draws it.
    model.reset_morph_weights();
    run_frame(true);
    check(!read_streams(model, deformed_mesh).bound, "a model at rest draws its mesh and binds no stream");
    run_frame(true);
    check(picked.empty(), "and the pass is not given it again");

    // Out of view for long: its streams go, and it is given others when it comes back.
    model.set_morph_weight("Open", 1.0f);
    run_frame(true);
    check(read_streams(model, deformed_mesh).bound, "a weight brings the streams back");
    place_camera(camera_entity, math::vec3(0.5f, 0.5f, -3.0f), true);
    for(int i = 0; i < 300; ++i)
    {
        run_frame(false);
    }
    check(model.get_morph_deform_binding() == nullptr, "a model unused for long gives its streams back");
    place_camera(camera_entity, math::vec3(0.5f, 0.5f, -3.0f), false);
    run_frame(false);
    check(read_streams(model, deformed_mesh).bound, "and takes some again when a camera sees it");

    deformer.deinit();
    check(model.get_morph_deform_binding() == nullptr, "the pass's end leaves no model bound to a released stream");
    am.unload_asset<mesh>(DEFORM_MESH_KEY);
}

/// A model of @p first_lod.
auto add_walked_model(scene& scn, const std::string& name, const asset_handle<mesh>& first_lod) -> entt::handle
{
    auto entity = scene::create_entity(*scn.registry, name);
    unravel::model lods;
    lods.set_lods({first_lod});
    entity.emplace<model_component>().set_model(lods);
    return entity;
}

void test_walk_picks_morphed_models(rtti::context& ctx)
{
    auto& am = ctx.get_cached<asset_manager>();
    const auto morphed = publish_asset(DEFORM_MESH_KEY, make_deform_triangle());
    auto cube = std::make_shared<mesh>();
    cube->create_cube(gfx::mesh_vertex::get_layout(), 1.0f, 1.0f, 1.0f, 1, 1, 1, false);
    const auto plain = publish_asset(PLAIN_MESH_KEY, cube);
    const void* deformed_mesh = morphed.get().get();
    plain.get();

    morph_deformer deformer;
    check(deformer.init(ctx), "the deform pass starts");
    scene scn("morph walk");
    model_system system;
    add_walked_model(scn, "Before", plain);
    const auto face = add_walked_model(scn, "Face", morphed);
    add_walked_model(scn, "After", plain);
    auto& model = face.get<model_component>();
    std::vector<entt::entity> picked;
    const auto run_frame = [&]()
    {
        next_frame(model, true);
        picked = system.on_frame_before_render(scn, frame_times{});
        deformer.update(scn, picked);
    };
    const std::vector<entt::entity> only_face{face.entity()};

    run_frame();
    check(picked.empty() && !read_streams(model, deformed_mesh).bound, "at rest the walk picks no model, and each draws its mesh");
    model.set_morph_weight("Open", 1.0f);
    run_frame();
    check(picked == only_face, "with a weight it picks the model that has it and no other");
    check(read_streams(model, deformed_mesh).bound, "and that draws from the streams");

    // The mesh changes to one without targets: the pass still has to take the streams off the model.
    unravel::model plain_model;
    plain_model.set_lods({plain});
    model.set_model(plain_model);
    check(system.on_frame_before_render(scn, frame_times{}) == only_face, "a model that still draws from streams stays picked");
    run_frame();
    check(model.get_morph_deform_binding() == nullptr, "the pass takes the streams off it");
    run_frame();
    check(picked.empty(), "then the pass has no model to look at");

    // And back.
    unravel::model morphed_model;
    morphed_model.set_lods({morphed});
    model.set_model(morphed_model);
    run_frame();
    check(picked == only_face && read_streams(model, deformed_mesh).bound,
          "a mesh with targets brings it back the same frame");

    deformer.deinit();
    am.unload_asset<mesh>(DEFORM_MESH_KEY);
    am.unload_asset<mesh>(PLAIN_MESH_KEY);
}

/// A cube with GPU buffers and one target that moves one vertex.
auto make_paged_cube() -> std::shared_ptr<mesh>
{
    auto data = make_shape_data(mesh_shape_kind::cube);
    morph_target_builder builder;
    builder.add("Open", 0.0f, {{0, math::vec3(0.0f, 0.25f, 0.0f), math::vec3(0.0f)}});
    data.morph_targets = builder.build(0.0f, 0.0f);
    auto cube = std::make_shared<mesh>();
    require(cube->load_mesh(std::move(data), true), "the cube loads with GPU buffers");
    return cube;
}

/// The buffers of the pages that @p held lie in.
auto find_page_buffers(const morph_mesh_streams& streams, const std::vector<morph_stream_slot>& held) -> std::set<uint16_t>
{
    std::set<uint16_t> buffers;
    for(const auto& at : held)
    {
        buffers.insert(streams.get_page(at.page).idx);
    }
    return buffers;
}

/// Follows the pages as models come and go.
void check_pages(bool is_written_by_compute)
{
    const std::string writer = is_written_by_compute ? "GPU streams: " : "CPU streams: ";
    const auto cube = make_paged_cube();
    const auto streams = morph_mesh_streams::create(cube, cube->get_morph_targets(), is_written_by_compute);
    require(streams != nullptr, writer + "the cube can be deformed");
    check(streams->is_written_by_compute() == is_written_by_compute && streams->is_empty(), writer + "a mesh starts without any");
    std::vector<morph_stream_slot> held;
    std::set<std::pair<uint16_t, uint32_t>> places;
    for(uint32_t i = 0; i < 16; ++i)
    {
        held.push_back(streams->acquire());
        for(uint32_t stream = 0; stream < morph_mesh_streams::STREAMS_PER_MODEL; ++stream)
        {
            const auto place = streams->get_stream(held.back(), stream);
            check(place.first_vertex % cube->get_vertex_count() == 0, writer + "a stream starts at a whole one");
            check(place.first_vertex / cube->get_vertex_count() < streams->get_page_stream_count(held.back().page),
                  writer + "and lies in the room of its page");
            places.insert({place.buffer.idx, place.first_vertex});
        }
    }
    check_eq(places.size(), 32, writer + "no two of sixteen models share a stream");
    // 1, 1, 2, 4 and 8 models.
    check_eq(find_page_buffers(*streams, held).size(), is_written_by_compute ? 5 : 16, writer + "the pages grow with the models of the mesh");
    check(streams->take_needs_rest(held[3].page) == is_written_by_compute && !streams->take_needs_rest(held[3].page),
          writer + "a new page is to be given the rest vertices once, unless its buffer was made with them");

    const auto binding = streams->make_binding(held[3], 1, 0);
    check(binding.current == streams->get_stream(held[3], 1) && binding.previous == streams->get_stream(held[3], 0) &&
              binding.is_shader_readable == is_written_by_compute && binding.deforms(cube.get()),
          writer + "a draw is given the two streams of its model");

    if(is_written_by_compute)
    {
        // Two of the page of eight and one of the page of four leave.
        const auto left = held[5];
        streams->release(held[14]);
        streams->release(held[15]);
        streams->release(left);
        held[5] = streams->acquire();
        check(held[5].page == left.page && held[5].slot == left.slot, writer + "the next model fills the fullest page");
        held[14] = streams->acquire();
        held[15] = streams->acquire();
    }
    const uint32_t first_page = held.front().page;
    streams->release(held.front());
    check(!bgfx::isValid(streams->get_page(first_page)), writer + "a page without models goes");
    held.front() = streams->acquire();
    check(bgfx::isValid(streams->get_page(held.front().page)), writer + "and one is made when there is no room again");
    for(const auto& at : held)
    {
        streams->release(at);
    }
    check(streams->is_empty(), writer + "without models it is empty");

    held.clear();
    for(uint32_t i = 0; i < 16; ++i)
    {
        streams->expect_model();
    }
    for(uint32_t i = 0; i < 16; ++i)
    {
        held.push_back(streams->acquire());
    }
    check_eq(find_page_buffers(*streams, held).size(), is_written_by_compute ? 1 : 16, writer + "models that come together share a page");
}

void run_morph_deform(rtti::context& ctx)
{
    bgfx::Init init;
    init.type = bgfx::RendererType::Noop;
    if(!gfx::init(init))
    {
        check(false, "bgfx initialises on the Noop renderer");
        gfx::shutdown();
        return;
    }
    RUN_CASE(test_streams_over_frames(ctx));
    RUN_CASE(test_walk_picks_morphed_models(ctx));
    RUN_CASE(check_pages(true));
    RUN_CASE(check_pages(false));
    // A camera's pipeline loads textures on this device: they go before it does.
    ctx.get_cached<asset_manager>().unload_all();
    gfx::shutdown();
}

} // namespace

REGISTER_TEST_SUITE("morph deform", run_morph_deform)
