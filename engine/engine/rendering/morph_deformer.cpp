#include "morph_deformer.h"

#include <engine/ecs/scene.h>
#include <engine/rendering/ecs/components/model_component.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/render_feature_support.h>

#include <graphics/graphics.h>
#include <graphics/render_pass.h>
#include <logging/logging.h>

#include <algorithm>
#include <iterator>

namespace unravel
{
namespace
{
/// A model's streams are released once it was not deformed for this many render frames, looked for as rarely.
constexpr uint32_t UNUSED_FRAMES = 120;

auto has_active_weight(const std::vector<float>& weights) -> bool
{
    return std::any_of(weights.begin(), weights.end(), is_active_morph_weight);
}

/// Whether @p streams deform the mesh @p model draws now: it can have been replaced or reloaded.
auto is_of_drawn_mesh(const morph_mesh_streams& streams, const model_component& model) -> bool
{
    const asset_detail::epoch_domain::guard guard;
    const auto* shape = model.get_drawn_model().get_lod(0).look();
    return shape != nullptr && streams.is_of(shape, shape->get_morph_targets().get());
}

/// Whether @p model drew from stream @p stream of the streams it has at @p at in @p source.
auto is_drawn_from(const model_component& model, const morph_mesh_streams& source, const morph_stream_slot& at, uint32_t stream)
    -> bool
{
    const auto* binding = model.get_morph_deform_binding();
    return binding != nullptr && binding->deformed_mesh == &source.get_mesh() && binding->current == source.get_stream(at, stream);
}

} // namespace

morph_deformer::morph_deformer() = default;

morph_deformer::~morph_deformer()
{
    deinit();
}

auto morph_deformer::init(rtti::context& ctx) -> bool
{
    uses_compute_ = get_render_feature_support().is_available(render_feature::morph_compute);
    if(uses_compute_ && !dispatcher_.init(ctx))
    {
        APPLOG_WARNING("The morph target compute programs failed to load, so morph targets deform on the CPU.");
        uses_compute_ = false;
    }
    return true;
}

void morph_deformer::deinit()
{
    for(const auto& [key, streams] : streams_)
    {
        release_streams(key, streams);
    }
    streams_.clear();
    meshes_.clear();
    dispatcher_.release();
    updated_registries_.clear();
}

auto morph_deformer::uses_compute() const -> bool
{
    return uses_compute_;
}

auto morph_deformer::find_or_add_mesh(const std::shared_ptr<mesh>& deformed_mesh,
                                      const std::shared_ptr<const morph_target_data>& targets) -> morph_mesh_streams*
{
    const std::pair<const mesh*, const morph_target_data*> key{deformed_mesh.get(), targets.get()};
    const auto found = meshes_.find(key);
    if(found != meshes_.end())
    {
        return found->second.get();
    }
    const bool is_written_by_compute = uses_compute_ && morph_deform_plan::fits(*targets, deformed_mesh->get_vertex_count());
    auto created = morph_mesh_streams::create(deformed_mesh, targets, is_written_by_compute);
    return created ? meshes_.emplace(key, std::move(created)).first->second.get() : nullptr;
}

auto morph_deformer::write_stream(const model_streams& streams, uint32_t stream) -> bool
{
    if(streams.source->is_written_by_compute())
    {
        return dispatcher_.add_model(*streams.source, streams.at, stream, weights_);
    }
    streams.source->write_on_cpu(streams.at, stream, weights_);
    return true;
}

auto morph_deformer::write_shape(model_component& model, model_streams& streams, uint32_t frame) -> morph_deform_binding
{
    // Streams the model did not draw from last frame hold no shape to move from: one takes this frame's shape and stands
    // for the previous one too. Otherwise the other stream takes it, and the one drawn becomes the previous.
    const bool was_deformed = frame - streams.last_used_frame <= 1;
    const bool is_moving = was_deformed && is_drawn_from(model, *streams.source, streams.at, streams.current);
    streams.last_used_frame = frame;
    const uint32_t previous = streams.current;
    const uint32_t written = is_moving ? 1 - previous : previous;
    if(write_stream(streams, written))
    {
        streams.current = written;
        streams.version = model.get_morph_weights_version();
        if(is_moving)
        {
            model.mark_motion(true);
        }
    }
    else if(!is_moving)
    {
        return {};
    }
    // Moving and not written, the programs are not ready: last frame's shape stays, and the next frame writes this one.
    return streams.source->make_binding(streams.at, streams.current, previous);
}

auto morph_deformer::find_streams(const registry_entity& key, const model_component& model) -> model_streams*
{
    const auto found = streams_.find(key);
    if(found == streams_.end())
    {
        return nullptr;
    }
    if(is_of_drawn_mesh(*found->second.source, model))
    {
        return &found->second;
    }
    release_streams(key, found->second);
    streams_.erase(found);
    return nullptr;
}

auto morph_deformer::update_model(const registry_entity& key, model_component& model, uint32_t frame) -> morph_deform_binding
{
    if(auto* streams = find_streams(key, model))
    {
        const auto& source = *streams->source;
        if(streams->version == model.get_morph_weights_version() && is_drawn_from(model, source, streams->at, streams->current))
        {
            // Still since last frame: the drawn stream is the previous shape too, and nothing is written.
            streams->last_used_frame = frame;
            return source.make_binding(streams->at, streams->current, streams->current);
        }
        model.resolve_morph_weights(source.get_targets(), weights_);
        return has_active_weight(weights_) ? write_shape(model, *streams, frame) : morph_deform_binding{};
    }
    const auto shape = model.get_drawn_model().get_lod(0).get(false);
    const auto targets = shape ? shape->get_morph_targets() : nullptr;
    if(!targets || targets->morphed_vertices.empty())
    {
        return {};
    }
    model.resolve_morph_weights(*targets, weights_);
    auto* source = has_active_weight(weights_) ? find_or_add_mesh(shape, targets) : nullptr;
    if(source != nullptr)
    {
        source->expect_model();
        joining_models_.push_back({key.entity, source});
    }
    return {};
}

auto morph_deformer::join_model(const registry_entity& key, model_component& model, morph_mesh_streams& source, uint32_t frame)
    -> morph_deform_binding
{
    auto& streams = streams_.emplace(key, model_streams{&source, source.acquire()}).first->second;
    model.resolve_morph_weights(source.get_targets(), weights_);
    return write_shape(model, streams, frame);
}

auto morph_deformer::is_updated_in(const entt::registry* registry, uint32_t frame) -> bool
{
    if(updated_frame_ != frame)
    {
        updated_frame_ = frame;
        updated_registries_.clear();
    }
    if(std::find(updated_registries_.begin(), updated_registries_.end(), registry) != updated_registries_.end())
    {
        return true;
    }
    updated_registries_.push_back(registry);
    return false;
}

void morph_deformer::update(scene& scn, hpp::span<const entt::entity> models)
{
    if(!scn.registry)
    {
        return;
    }
    auto& registry = *scn.registry;
    const uint32_t frame = gfx::get_render_frame();
    if(is_updated_in(&registry, frame))
    {
        return;
    }
    APP_SCOPE_PERF("Rendering/Morph Deform");

    // One view every frame, touched while idle, so the views after it keep their ids.
    gfx::render_pass pass("Morph Deform");
    pass.touch();

    if(uses_compute_ && !models.empty())
    {
        dispatcher_.begin();
    }
    for(const auto entity : models)
    {
        auto& model = registry.get<model_component>(entity);
        model.set_morph_deform_binding(update_model({&registry, entity}, model, frame));
    }
    for(const auto& joining : joining_models_)
    {
        auto& model = registry.get<model_component>(joining.entity);
        model.set_morph_deform_binding(join_model({&registry, joining.entity}, model, *joining.source, frame));
    }
    joining_models_.clear();
    dispatcher_.dispatch(pass.id);
    if(frame - released_frame_ >= UNUSED_FRAMES)
    {
        released_frame_ = frame;
        release_unused(frame);
    }
}

void morph_deformer::release_streams(const registry_entity& key, const model_streams& streams)
{
    // Only a live scene's registry is touched: the key's may belong to a scene that is gone.
    auto* registry = scene::is_live_registry(key.registry) ? const_cast<entt::registry*>(key.registry) : nullptr;
    auto* model = registry != nullptr && registry->valid(key.entity) ? registry->try_get<model_component>(key.entity) : nullptr;
    if(model != nullptr && is_drawn_from(*model, *streams.source, streams.at, streams.current))
    {
        model->set_morph_deform_binding({});
    }
    streams.source->release(streams.at);
}

void morph_deformer::release_unused(uint32_t frame)
{
    for(auto it = streams_.begin(); it != streams_.end();)
    {
        if(frame - it->second.last_used_frame < UNUSED_FRAMES)
        {
            ++it;
            continue;
        }
        release_streams(it->first, it->second);
        it = streams_.erase(it);
    }
    for(auto it = meshes_.begin(); it != meshes_.end();)
    {
        it = it->second->is_empty() ? meshes_.erase(it) : std::next(it);
    }
}

} // namespace unravel
