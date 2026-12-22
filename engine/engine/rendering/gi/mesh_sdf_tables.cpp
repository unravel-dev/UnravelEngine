#include "mesh_sdf_tables.h"

#include <engine/rendering/gi/gi_constants.h>

#include <algorithm>

namespace unravel
{

auto mesh_sdf_tables::place_sections(const section_contents& contents, const section_placements& current)
    -> section_placements
{
    section_placements placements{};
    uint32_t next_row = 0;
    for(size_t i = 0; i < contents.size(); ++i)
    {
        const uint32_t rows = (contents[i].count + words_per_row - 1u) / words_per_row;
        const uint32_t room = current[i].row_count;
        const bool has_room = room > 0u && rows <= room;
        placements[i] = {next_row, has_room ? room : rows + rows / 2u + min_spare_rows};
        next_row += placements[i].row_count;
    }
    return placements;
}

auto mesh_sdf_tables::fits(const section_placements& placements, const section_contents& contents) -> bool
{
    for(size_t i = 0; i < contents.size(); ++i)
    {
        if(contents[i].count > placements[i].row_count * words_per_row)
        {
            return false;
        }
    }
    return true;
}

void mesh_sdf_tables::update(const section_contents& contents)
{
    const bool is_placed_again = !buffer_.is_valid() || !fits(placements_, contents);
    if(is_placed_again)
    {
        placements_ = place_sections(contents, placements_);
        const placement& last = placements_.back();
        buffer_.reserve((last.first_row + last.row_count) * words_per_row);
    }
    for(uint32_t i = 0; i < section_count; ++i)
    {
        const auto& data = contents[i];
        const uint32_t begin = is_placed_again ? 0u : data.dirty_begin;
        const uint32_t end = is_placed_again ? data.count : std::min(data.dirty_end, data.count);
        if(begin < end)
        {
            const auto* words = static_cast<const uint32_t*>(data.words);
            buffer_.update(placements_[i].first_row * words_per_row + begin, end - begin, words + begin);
        }
    }
}

void mesh_sdf_tables::shutdown()
{
    buffer_.destroy();
    placements_ = {};
}

void mesh_sdf_uniforms::cache_uniforms()
{
    cache_uniform(nullptr, s_sdf_atlas, "s_sdf_atlas", bgfx::UniformType::Sampler);
    cache_uniform(nullptr, u_sdf_params, "u_sdf_params", bgfx::UniformType::Vec4, uint16_t(gi::GI_SDF_PARAMS_VEC4));
}

} // namespace unravel
