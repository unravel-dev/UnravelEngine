#pragma once

#include <engine/assets/asset_manager.h>
#include <engine/ecs/prefab.h>
#include <engine/ecs/scene.h>
#include <engine/engine.h>
#include <engine/meta/ecs/entity.hpp>

#include <memory>
#include <sstream>
#include <string>
#include <utility>

namespace unravel::test
{

/// Publishes @p data as the asset @p id, in place of what was there, so handles to it resolve. Assets published
/// from memory need no renderer to load.
template<typename T>
auto publish_asset(const std::string& id, std::shared_ptr<T> data) -> asset_handle<T>
{
    auto& am = engine::context().get_cached<asset_manager>();
    am.unload_asset<T>(id);
    return am.get_asset_from_instance<T>(id, std::move(data));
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

} // namespace unravel::test
