#pragma once

namespace unravel
{

/**
 * @brief Lets the clusters of cameras show a larger error while the graphics card takes longer for a frame than the project
 *        gives it (graphics.cluster_frame_budget_ms), and takes that back once there is time again.
 *
 * The error moves by small steps from frame to frame, and holds still while the frame time is just under the budget: an error
 * that swings is seen more than one that is large.
 */
class cluster_frame_budget
{
public:
    /// The part of the budget above which the error is not lowered again.
    static constexpr float held_part = 0.9f;
    /// The frames that the error takes at least to go from its smallest to its largest.
    static constexpr float least_frames_to_raise = 60.0f;

    /// Takes the time @p gpu_ms that the graphics card took for a frame. A time of 0 is one that the device does not measure, and
    /// raises nothing.
    void update(float gpu_ms, float budget_ms);
    /// Forgets the times it took: the error is the smallest.
    void reset();
    /// The error allowed now, from @p least while there is time to @p most.
    auto get_pixel_error(float least, float most) const -> float;

private:
    /// The time of the last frames as a part of the budget. 0 before the first.
    float smoothed_load_{0.0f};
    /// How far the error is from its smallest to its largest, 0 to 1.
    float raised_{0.0f};
};

} // namespace unravel
