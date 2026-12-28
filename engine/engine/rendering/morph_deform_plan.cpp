#include "morph_deform_plan.h"

#include <algorithm>

namespace unravel
{

auto morph_deform_plan::fits(const morph_target_data& targets, uint32_t vertex_count) -> bool
{
    static_assert(MAX_ITEMS <= (1u << 24), "a float uniform holds every count of a mesh exactly");
    return targets.deltas.size() <= MAX_DELTAS && targets.morphed_vertices.size() <= MAX_ITEMS && vertex_count <= MAX_ITEMS;
}

auto morph_deform_plan::make_delta_table(const morph_target_data& targets) -> std::vector<uint32_t>
{
    const size_t slot_count = targets.morphed_vertices.size();
    const size_t delta_count = targets.deltas.size();
    const size_t first_target = (slot_count + 1) * SLOT_UINTS;
    const size_t first_delta = first_target + delta_count;
    std::vector<uint32_t> table(first_delta + delta_count * DELTA_UINTS, 0);

    // The deltas of each slot are counted, then the counts before a slot say where its own start.
    std::vector<uint32_t> next(slot_count + 1, 0);
    for(const auto& delta : targets.deltas)
    {
        ++next[delta.slot];
    }
    uint32_t start = 0;
    for(size_t slot = 0; slot <= slot_count; ++slot)
    {
        table[slot * SLOT_UINTS] = slot < slot_count ? targets.morphed_vertices[slot] : 0;
        table[slot * SLOT_UINTS + 1] = start;
        const uint32_t count = next[slot];
        next[slot] = start;
        start += count;
    }
    for(size_t t = 0; t < targets.targets.size(); ++t)
    {
        const auto& target = targets.targets[t];
        for(uint32_t i = target.first_delta; i < target.first_delta + target.delta_count; ++i)
        {
            const auto& delta = targets.deltas[i];
            const uint32_t place = next[delta.slot]++;
            uint32_t* entry = table.data() + first_delta + size_t(place) * DELTA_UINTS;
            table[first_target + place] = uint32_t(t);
            entry[0] = math::floatBitsToUint(delta.position[0]);
            entry[1] = math::floatBitsToUint(delta.position[1]);
            entry[2] = math::floatBitsToUint(delta.position[2]);
            entry[3] = delta.normal;
        }
    }
    return table;
}

void morph_deform_plan::clear()
{
    batch_count_ = 0;
}

auto morph_deform_plan::add_batch(size_t target_count) -> uint32_t
{
    if(batch_count_ == batches_.size())
    {
        batches_.emplace_back();
    }
    auto& added = batches_[batch_count_];
    added.first_block = 0;
    added.model_count = 0;
    added.model_uints = uint32_t(target_count) + 1;
    added.models.clear();
    return uint32_t(batch_count_++);
}

void morph_deform_plan::add_model(uint32_t index, uint32_t first_vertex, hpp::span<const float> weights)
{
    auto& joined = batches_[index];
    joined.models.push_back(first_vertex);
    for(uint32_t t = 0; t + 1 < joined.model_uints; ++t)
    {
        const bool is_active = t < weights.size() && is_active_morph_weight(weights[t]);
        joined.models.push_back(is_active ? math::floatBitsToUint(weights[t]) : 0);
    }
    ++joined.model_count;
}

auto morph_deform_plan::place(uint32_t first_block) -> uint32_t
{
    uint32_t block = first_block;
    for(size_t i = 0; i < batch_count_; ++i)
    {
        auto& placed = batches_[i];
        placed.first_block = block;
        block += uint32_t((placed.models.size() + BLOCK_UINTS - 1) / BLOCK_UINTS);
    }
    return block - first_block;
}

void morph_deform_plan::write_models(hpp::span<uint32_t> table) const
{
    for(const auto& written : get_batches())
    {
        const size_t first = size_t(written.first_block - batches_.front().first_block) * BLOCK_UINTS;
        std::copy(written.models.begin(), written.models.end(), table.begin() + ptrdiff_t(first));
    }
}

} // namespace unravel
