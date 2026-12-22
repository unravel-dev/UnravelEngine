#pragma once
#include <engine/engine_export.h>

#include <hpp/optional.hpp>

#include <cstdint>
#include <memory>

namespace unravel
{

/// Which units of a buffer are taken: hands out runs of them, the first gap that is large enough, and joins what is given back
/// with the gaps beside it.
class ENGINE_EXPORT free_ranges
{
public:
    explicit free_ranges(uint32_t count);
    ~free_ranges();
    free_ranges(const free_ranges&) = delete;
    auto operator=(const free_ranges&) -> free_ranges& = delete;

    /// The first unit of a run of @p count, one at least; nothing when no gap is large enough.
    auto allocate(uint32_t count) -> hpp::optional<uint32_t>;

    /// Gives back the run of @p count from @p first on, which allocate gave.
    void free(uint32_t first, uint32_t count);

    auto get_count() const -> uint32_t;
    auto get_used() const -> uint32_t;

private:
    struct state;
    std::unique_ptr<state> state_;
};

} // namespace unravel
