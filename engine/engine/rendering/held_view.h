#pragma once

#include <engine/engine_export.h>

#include <hpp/optional.hpp>
#include <math/math.h>

namespace unravel
{
class camera;

/**
 * @brief A view wider than a camera's that stays where it is while the camera turns and walks within it: what is picked for it
 * stays the same meanwhile, so an image drawn from that can be kept.
 */
class ENGINE_EXPORT held_view
{
public:
    /// Whether a view is held that holds all that @p cam sees, for the lens it has: after a zoom one held before is far wider than
    /// the camera's.
    auto serves(const camera& cam) const -> bool;
    /// Holds a new view around what @p cam sees, whose sides stand off @p margin metres beside the share of the lens that it is
    /// wider by.
    void hold(const camera& cam, float margin);
    /// Lets go of the view.
    void reset();

    /// The view; null while none is held.
    auto find() const -> const math::frustum*
    {
        return frustum_ ? &*frustum_ : nullptr;
    }

private:
    hpp::optional<math::frustum> frustum_;
    /// The scale and depth terms of the projection it was held for, which no jitter changes.
    math::vec4 lens_{0.0f};
};

} // namespace unravel
