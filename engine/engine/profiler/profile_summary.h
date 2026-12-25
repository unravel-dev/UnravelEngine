#pragma once
#include "profiler.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace unravel
{

/// @brief What the calls of one scope cost over a set of frames. Threads of one name, such as the workers of a pool,
/// share a row.
struct scope_summary
{
    std::string name;
    std::string thread;
    /// Wall time inside the scope. A call inside another call of the same scope adds nothing.
    int64_t total_ns{0};
    /// Wall time inside the scope while no scope that began later was open.
    int64_t self_ns{0};
    /// The longest call.
    int64_t max_ns{0};
    /// Managed memory allocated inside the scope, for the scopes that measure it. Where calls overlap without one
    /// holding the other, it is an estimate.
    int64_t allocated_bytes{0};
    uint32_t calls{0};
};

/// @brief What the scopes and the scripts' memory cost over a set of frames.
struct frames_summary
{
    uint32_t frame_count{0};
    int64_t script_allocated_bytes{0};
    int64_t gc_collections{0};
    /// By scope name, then by thread name.
    std::vector<scope_summary> scopes;
};

/// @brief Adds frames up one at a time, for a view that takes them as they come or spreads many over its draws.
class frames_adder
{
public:
    frames_adder();
    ~frames_adder();
    frames_adder(frames_adder&&) noexcept;
    auto operator=(frames_adder&&) noexcept -> frames_adder&;

    /// @brief Adds the scopes of @a frame, of which nothing is kept.
    void add(const frame_snapshot& frame);

    /// @brief What the frames added since the last take cost. The next frame added starts a new sum.
    auto take() -> frames_summary;

private:
    class scope_rows;

    frames_summary totals_;
    std::unique_ptr<scope_rows> rows_;
};

/// @brief Adds up the scopes of @a frames.
auto summarize_frames(const std::vector<const frame_snapshot*>& frames) -> frames_summary;

/// @brief The newest @a count frames of @a profiler, or as many as it holds.
auto get_newest_frames(const performance_profiler& profiler, uint32_t count) -> std::vector<const frame_snapshot*>;

} // namespace unravel
