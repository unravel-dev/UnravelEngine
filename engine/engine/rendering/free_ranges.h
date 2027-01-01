#pragma once
#include <engine/engine_export.h>

#include <hpp/optional.hpp>

#include <cstdint>
#include <memory>
#include <vector>

namespace unravel
{

/// A run of units that is taken.
struct taken_run
{
    /// Where its holder keeps the first unit.
    uint32_t* first = nullptr;
    uint32_t count = 0;
};

/// Units that go to lower ones.
struct run_move
{
    uint32_t from = 0;
    uint32_t to = 0;
    uint32_t count = 0;
};

/// Which units of a buffer are taken: hands out runs of them, the first gap that is large enough, and joins what is given back
/// with the gaps beside it.
class ENGINE_EXPORT free_ranges
{
public:
    explicit free_ranges(uint32_t count);
    ~free_ranges();
    free_ranges(const free_ranges&) = delete;
    auto operator=(const free_ranges&) -> free_ranges& = delete;
    free_ranges(free_ranges&&) noexcept;
    auto operator=(free_ranges&&) noexcept -> free_ranges&;

    /// The first unit of a run of @p count, one at least; nothing when no gap is large enough.
    auto allocate(uint32_t count) -> hpp::optional<uint32_t>;

    /// Gives back the run of @p count from @p first on, which allocate gave.
    void free(uint32_t first, uint32_t count);

    /// Whether a gap has room for a run of @p count.
    auto has_gap(uint32_t count) const -> bool;

    /**
     * @brief Moves runs down until a gap has room for @p needed units: of all stretches of @p runs whose gaps together have
     *        that many, the one whose runs have the fewest units.
     * @param runs All that is taken, in any order. The gaps must have @p needed units together.
     * @param max_units How many units move at most, or one run; the gap may then take further calls.
     * @return What moved, one after another: a later one may cover the units an earlier one had, and its own.
     */
    auto make_gap(std::vector<taken_run> runs, uint32_t needed, uint32_t max_units) -> std::vector<run_move>;

    auto get_count() const -> uint32_t;
    auto get_used() const -> uint32_t;
    /// The units in all of its gaps.
    auto get_free() const -> uint32_t;

private:
    struct state;
    std::unique_ptr<state> state_;
};

} // namespace unravel
