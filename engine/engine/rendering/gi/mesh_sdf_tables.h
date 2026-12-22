#pragma once

#include <engine/rendering/gpu_program.h>
#include <engine/rendering/shader_buffer.h>

#include <array>
#include <cstddef>
#include <cstdint>

namespace unravel
{

/**
 * @brief The tables a shader reads the placed mesh distance fields through, in one GPU buffer.
 *
 * The placements, the fields' headers, the grid over the placements and the fields' brick indirection are sections of
 * 32-bit words in one buffer (gi/sdf_common.sh b_sdf_tables), so a trace through the fields takes one buffer binding.
 * A section begins on a row of four words and has room to grow, so a scene that gains placements a few at a time writes
 * into the buffer it has. A section that outgrows its room places all of them again, and all of them are uploaded: the
 * rooms are generous where the contents are small, and a room is never given up, so that stays rare.
 *
 * Holds no copy of the contents: their owners (surface_cache_system, sdf_atlas) keep them and say what changed.
 */
class mesh_sdf_tables
{
public:
    enum class section : uint32_t
    {
        ///< The placements' records (surface_cache_system::instance_vec4_stride rows each).
        instances,
        ///< The fields' headers (sdf_atlas::header_vec4_count rows each).
        headers,
        ///< The grid over the placements: a first entry per cell and a terminator, then the placements the cells list.
        grid,
        ///< The fields' brick tables, a word per brick.
        indirection,
        count
    };

    static constexpr uint32_t section_count = uint32_t(section::count);
    static constexpr uint32_t words_per_row = 4u;

    /// A section's words, and which of them changed since the last @ref update.
    struct contents
    {
        const void* words = nullptr;
        uint32_t count = 0;
        ///< The changed words [dirty_begin, dirty_end), empty when none did.
        uint32_t dirty_begin = 0;
        uint32_t dirty_end = 0;
    };
    using section_contents = std::array<contents, section_count>;

    /// Where a section lies in the buffer, in rows.
    struct placement
    {
        uint32_t first_row = 0;
        uint32_t row_count = 0;
    };
    using section_placements = std::array<placement, section_count>;

    /// The sections one after the other: each keeps the room it has in @p current, and one whose @p contents outgrew it
    /// gets their size and half of it, with @ref min_spare_rows more.
    static auto place_sections(const section_contents& contents, const section_placements& current)
        -> section_placements;

    /// Whether every section of @p contents fits where @p placements puts it.
    static auto fits(const section_placements& placements, const section_contents& contents) -> bool;

    /**
     * @brief Brings the buffer up to @p contents: the changed words of each section, or all of them after the sections
     * had to be placed again. The words are copied.
     */
    void update(const section_contents& contents);

    void shutdown();

    /// Binds the buffer for the next compute dispatch or draw at @p stage. There is one from the first @ref update on,
    /// also with every section empty: the passes bind it in every scene.
    void bind(uint8_t stage) const
    {
        buffer_.bind_compute(stage, bgfx::Access::Read);
    }

    auto get_first_row(section which) const -> uint32_t
    {
        return placements_[size_t(which)].first_row;
    }

private:
    /// 64 KB: some four hundred placements, eight hundred fields or sixteen thousand grid cells.
    static constexpr uint32_t min_spare_rows = 4096u;

    shader_buffer buffer_{"b_sdf_tables", shader_buffer_element::uint1, shader_buffer_storage::buffer};
    section_placements placements_{};
};

/// The uniforms of a program that reads the placed mesh distance fields (gi/sdf_common.sh), which
/// surface_cache_system::bind_sdf_instances fills.
struct mesh_sdf_uniforms : uniforms_cache
{
    gfx::program::uniform_ptr s_sdf_atlas;
    gfx::program::uniform_ptr u_sdf_params;

    /// Registers them, before the programs that read them are made (uniforms_cache's order contract).
    void cache_uniforms();
};

} // namespace unravel
