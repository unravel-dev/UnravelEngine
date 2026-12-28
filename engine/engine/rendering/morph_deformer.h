#pragma once

#include <engine/ecs/registry_entity.h>
#include <engine/rendering/morph_deform_dispatcher.h>
#include <engine/rendering/morph_deform_streams.h>
#include <engine/rendering/morph_targets.h>

#include <context/context.hpp>
#include <entt/container/dense_map.hpp>
#include <entt/entity/fwd.hpp>
#include <hpp/span.hpp>

#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <utility>
#include <vector>

namespace unravel
{
class mesh;
class model_component;
struct scene;

/**
 * @brief The morph deform pass: once a render frame, writes the morphed vertices of every model whose weights move its
 *        mesh into deform streams the model's draws bind (morph_deform_binding), so every pass and view reads one
 *        result and no mesh shader changes.
 *
 * Each morphed model gets two streams of 24-byte vertices (position and packed basis) that take turns, side by side with
 * those of the other models of its mesh (morph_mesh_streams). A weight change writes the stream the draws did not read
 * last frame, and the velocity pass reads the other one as the previous shape; while the weights hold still both name the
 * same stream, so a still model costs nothing. A model that did not draw from its streams last frame (a new one, one that
 * drew its mesh at rest, or one coming back into view) writes one stream for both, so it has no motion of its own that
 * frame. A model whose weights are all 0 draws its mesh at rest and keeps batching.
 *
 * model_system picks the models (model_system::on_frame_before_render). One it leaves out, since no view draws it, keeps
 * the shape it left with.
 *
 * With compute, the models of a mesh are written together (morph_deform_dispatcher). Without it (WebGL 2) the CPU does the
 * same model by model and uploads the range of vertices the targets move (morph_mesh_streams::write_on_cpu).
 */
class morph_deformer
{
public:
    morph_deformer();
    ~morph_deformer();
    morph_deformer(const morph_deformer&) = delete;
    auto operator=(const morph_deformer&) -> morph_deformer& = delete;

    /// Loads the compute programs where the device runs them.
    auto init(rtti::context& ctx) -> bool;
    /// Releases every stream and program; call it before the renderer shuts down.
    void deinit();

    /// Deforms @p models of @p scn, once per render frame for each scene, after the models' frame update, which returned
    /// them (model_system::on_frame_before_render).
    void update(scene& scn, hpp::span<const entt::entity> models);

    /// Whether the compute shaders deform (else the CPU does, as it does a mesh too large for them).
    auto uses_compute() const -> bool;

private:
    /// The deform streams of one model, in those of its mesh.
    struct model_streams
    {
        morph_mesh_streams* source{};
        morph_stream_slot at;
        /// The stream the draws read, and the weights version it holds.
        uint32_t current{0};
        uint64_t version{std::numeric_limits<uint64_t>::max()};
        uint32_t last_used_frame{0};
    };
    /// A model that is given streams once all that need some are counted.
    struct joining_model
    {
        entt::entity entity{entt::null};
        morph_mesh_streams* source{};
    };

    /// The streams of @p deformed_mesh with @p targets; null when it cannot be deformed.
    auto find_or_add_mesh(const std::shared_ptr<mesh>& deformed_mesh, const std::shared_ptr<const morph_target_data>& targets)
        -> morph_mesh_streams*;
    /// The streams of the model @p key, whose component is @p model; null without any that deform the mesh it draws now.
    auto find_streams(const registry_entity& key, const model_component& model) -> model_streams*;
    /// What the draws of @p model bind this frame; an empty binding while it draws its mesh at rest. A model that needs
    /// streams and has none is left in joining_models_.
    auto update_model(const registry_entity& key, model_component& model, uint32_t frame) -> morph_deform_binding;
    /// The streams of @p source for the first time for the model @p key.
    auto join_model(const registry_entity& key, model_component& model, morph_mesh_streams& source, uint32_t frame)
        -> morph_deform_binding;
    /// Writes the shape of weights_ into the streams of @p model.
    /// @return What its draws bind.
    auto write_shape(model_component& model, model_streams& streams, uint32_t frame) -> morph_deform_binding;
    /// Whether the shape of weights_ goes into stream @p stream this frame; false while the compute programs are not ready.
    auto write_stream(const model_streams& streams, uint32_t stream) -> bool;
    /// Whether @p registry was deformed in @p frame already, and marks it so.
    auto is_updated_in(const entt::registry* registry, uint32_t frame) -> bool;
    /// Takes the streams of the model @p key back; if it draws from them it draws its mesh at rest from now on.
    void release_streams(const registry_entity& key, const model_streams& streams);
    /// Releases the streams of the models that were not deformed for a while, and what no model uses any more.
    void release_unused(uint32_t frame);

    bool uses_compute_{false};
    morph_deform_dispatcher dispatcher_;
    /// The streams of each mesh some model morphs, by the mesh and its targets, which they keep alive.
    std::map<std::pair<const mesh*, const morph_target_data*>, std::unique_ptr<morph_mesh_streams>> meshes_;
    entt::dense_map<registry_entity, model_streams, registry_entity_hash> streams_;
    uint32_t released_frame_{0};
    /// The registries deformed in render frame updated_frame_.
    uint32_t updated_frame_{0};
    std::vector<const entt::registry*> updated_registries_;
    /// Scratch of an update: the models that join, and one model's weights.
    std::vector<joining_model> joining_models_;
    std::vector<float> weights_;
};

} // namespace unravel
