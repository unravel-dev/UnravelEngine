#pragma once

#include "../harness.h"

#include <engine/assets/asset_manager.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/prefab.h>
#include <engine/ecs/scene.h>
#include <engine/engine.h>
#include <engine/meta/ecs/entity.hpp>
#include <engine/rendering/ecs/components/model_component.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/mesh_shape.h>
#include <engine/threading/threader.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <utility>

namespace unravel::test
{

/// An active entity of @p scn at @p position that draws @p drawn.
inline auto add_model_entity(scene& scn, const std::string& name, const math::vec3& position, const model& drawn) -> entt::handle
{
    auto entity = scene::create_entity(*scn.registry, name);
    auto& transform = entity.get<transform_component>();
    transform.set_active(true);
    transform.set_position_global(position);
    entity.emplace<model_component>().set_model(drawn);
    return entity;
}

/// Publishes @p data as the asset @p id, in place of what was there, so handles to it resolve. Assets published
/// from memory need no renderer to load.
template<typename T>
auto publish_asset(const std::string& id, std::shared_ptr<T> data) -> asset_handle<T>
{
    auto& am = engine::context().get_cached<asset_manager>();
    am.unload_asset<T>(id);
    return am.get_asset_from_instance<T>(id, std::move(data));
}

/// Publishes the mesh of @p data as the asset @p id, loaded, its vertices in system memory: it needs no renderer.
inline auto publish_mesh(const std::string& id, mesh::load_data data) -> asset_handle<mesh>
{
    auto made = std::make_shared<mesh>();
    require(made->load_mesh(std::move(data), false), id + ": the mesh loads");
    const auto handle = publish_asset(id, std::move(made));
    handle.get();
    return handle;
}

/// Puts @p data behind @p handle as a reload does: another object under the same link.
template<typename T>
void reload_asset(asset_handle<T> handle, std::shared_ptr<T> data)
{
    auto& pool = *engine::context().get_cached<threader>().pool;
    handle.set_internal_job(pool.schedule("test_reload",
                                          [data]()
                                          {
                                              return data;
                                          })
                                .share());
    require(handle.get() == data, "the handle holds the reloaded asset");
}

/// The document of a built-in shape of one unit.
inline auto make_shape_data(mesh_shape_kind kind) -> mesh::load_data
{
    mesh::load_data data;
    mesh_shape shape;
    shape.kind = kind;
    require(build_shape_load_data(shape, data), "the shape is built");
    return data;
}

/// Skins every vertex of @p data to one bone, the node @p bone_name, and every submesh, or those that say so already.
inline void skin_to_bone(mesh::load_data& data, const std::string& bone_name, bool all_submeshes = true)
{
    for(auto& submesh : data.submeshes)
    {
        submesh.skinned = submesh.skinned || all_submeshes;
    }
    skin_bind_data::bone_influence bone;
    bone.bone_id = bone_name;
    for(uint32_t v = 0; v < data.vertex_count; ++v)
    {
        bone.influences.push_back({v, 1.0f});
    }
    data.skin_data.add_bone(bone);
    require(mesh::apply_skin_to_load_data(data), "the skin is baked");
}

/// Publishes a buffer as a scene asset.
inline auto publish_scene_buffer(const std::string& id, const std::string& text) -> asset_handle<scene_prefab>
{
    auto data = std::make_shared<scene_prefab>();
    data->buffer.data.assign(text.begin(), text.end());
    return publish_asset(id, std::move(data));
}

/// Publishes a scene's document as a scene asset.
inline auto make_scene_asset(const scene& source, const std::string& id) -> asset_handle<scene_prefab>
{
    std::stringstream stream;
    save_to_stream(stream, source);
    return publish_scene_buffer(id, stream.str());
}

/// Puts the asset of @p handle back on its way: it is loaded again once @p release is set.
template<typename T>
void hold_asset(asset_handle<T> handle, const std::atomic<bool>& release)
{
    auto loaded = handle.get();
    const auto wait = [&release, loaded]()
    {
        while(!release.load())
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return loaded;
    };
    handle.set_internal_job(engine::context().get_cached<threader>().pool->schedule("test_held_asset", wait).share());
}

} // namespace unravel::test
