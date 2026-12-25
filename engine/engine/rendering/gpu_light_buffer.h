#pragma once

#include <engine/engine_export.h>
#include <engine/ecs/ecs.h>

#include <graphics/graphics.h>
#include <hpp/span.hpp>
#include <math/math.h>

#include <cstdint>
#include <vector>

namespace unravel
{

class scene;

/**
 * @brief Where the cameras that share one light list stand, for the lights that fade with the distance from the nearest
 * of them.
 *
 * A camera with a Target may render once in a number of frames (Render Every), and the list is packed when the frame's
 * first camera asks for it. So a camera counts from one ask to the next, for up to twice the time between its last two:
 * a frame that only one camera draws keeps the lights around the others.
 */
class light_eyes
{
public:
    /// Camera @p viewer, any address that names it, asks in frame @p frame from @p eye. A frame may ask more than once.
    void ask(const void* viewer, const math::vec3& eye, uint64_t frame);

    /// Where the cameras that count in frame @p frame stand, valid until the next call.
    auto collect(uint64_t frame) -> hpp::span<const math::vec3>;

    /// Forgets every camera.
    void clear();

private:
    struct viewer_eye
    {
        const void* viewer = nullptr;
        math::vec3 eye{0.0f};
        /// The frame of its last ask, and the frames from the ask before to it.
        uint64_t frame = 0;
        uint64_t interval = 1;
    };
    std::vector<viewer_eye> viewers_;
    std::vector<math::vec3> eyes_;
};

/**
 * @brief Every active light in the scene, in a buffer a shader can enumerate.
 *
 * The deferred path draws one fullscreen pass per light with that light's parameters in
 * uniforms, which works for shading the G-buffer but cannot answer "how much light reaches
 * world point P" from inside a compute or tracing shader -- there is no light to enumerate,
 * only the one currently bound. Global illumination needs exactly that question answered at
 * arbitrary points along a traced ray, so the lights have to be resident as data.
 *
 * Populated from EVERY active light, deliberately including ones outside the view frustum:
 * a light behind the camera still illuminates surfaces that bounce into it, and culling here
 * would reintroduce the view dependence the whole world-space approach exists to remove.
 */
class gpu_light_buffer
{
public:
    /// vec4 elements per light. Must match GPU_LIGHT_STRIDE in gi/gpu_lights.sh.
    static constexpr uint32_t light_vec4_stride = 5;

    /// Mirrors light_type; kept explicit because the value is packed into the buffer and read
    /// by shader code that cannot see the C++ enum.
    enum class gpu_light_type : uint32_t
    {
        spot = 0,
        point = 1,
        directional = 2,
    };

    auto init() -> bool;
    void shutdown();

    /// The intensity a record carries.
    enum class intensity_kind
    {
        /// The light's intensity scaled by its indirect intensity: what the GI bounces.
        indirect,
        /// The light's intensity: what the direct lighting shades with.
        direct,
    };

    auto is_valid() const -> bool
    {
        return bgfx::isValid(buffer_);
    }

    /**
     * @brief Rebuilds the buffer from the scene's active lights, with @p kind's intensity, and uploads it. A disabled
     *        light keeps a record of zero intensity that casts no shadow, and so does one past its draw distance from
     *        every one of the cameras at @p eyes: the list serves them all, so a light is dimmed to what the nearest of
     *        them sees. The indirect intensity of a light that fades changes in steps (indirect_fade_steps), because
     *        the GI lights all the surfaces in its reach again at every change.
     */
    void update(scene& scn, intensity_kind kind, hpp::span<const math::vec3> eyes);

    /// The levels a light's indirect intensity has between its full value and off as it fades with the distance.
    static constexpr float indirect_fade_steps = 16.0f;

    auto get_buffer() const -> bgfx::DynamicVertexBufferHandle
    {
        return buffer_;
    }

    auto get_light_count() const -> uint32_t
    {
        return light_count_;
    }

    /// The records last uploaded, light_vec4_stride vec4s per light (gi/gpu_lights.sh layout).
    auto get_light_data() const -> const std::vector<float>&
    {
        return data_;
    }

    /// The entity of each record, in record order: what a light is from one update to the next.
    auto get_light_entities() const -> const std::vector<entt::entity>&
    {
        return entities_;
    }

    /// Counts the updates that changed the records: equal revisions hold the same records.
    auto get_revision() const -> uint64_t
    {
        return revision_;
    }

private:
    void ensure_capacity(uint32_t required_vec4);

    bgfx::DynamicVertexBufferHandle buffer_{bgfx::kInvalidHandle};
    uint32_t capacity_vec4_ = 0;
    uint32_t light_count_ = 0;
    std::vector<float> data_;
    std::vector<entt::entity> entities_;
    /// FNV-1a of the records of the last update; unchanged records skip the upload.
    uint64_t content_hash_ = 0;
    uint64_t revision_ = 0;
    /// Whether the current buffer object holds the bytes content_hash_ describes. Cleared on
    /// recreate: an unchanged hash must still upload into a fresh buffer.
    bool buffer_uploaded_ = false;
};

} // namespace unravel
