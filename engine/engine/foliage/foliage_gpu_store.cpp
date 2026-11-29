#include "foliage_gpu_store.h"

#include <algorithm>
#include <cstring>

namespace unravel
{

namespace
{
/// Elements of 16 bytes a cell's box takes in the table.
constexpr uint32_t FOLIAGE_CELL_ELEMENTS = 2;
/// Instances are laid out in pairs: two 24-byte instances are three whole elements.
constexpr uint32_t FOLIAGE_INSTANCE_ALIGN = 2;

auto foliage_round_even(uint32_t value) -> uint32_t
{
    return (value + (FOLIAGE_INSTANCE_ALIGN - 1u)) & ~(FOLIAGE_INSTANCE_ALIGN - 1u);
}

/// The room a slot of a cell of @p count instances gets: a quarter more and a few, so a stroke rarely moves it.
auto foliage_slot_capacity(uint32_t count) -> uint32_t
{
    return foliage_round_even(count + count / 4u + 8u);
}

/// The element instance @p first starts at, past @p base.
auto foliage_instance_element(uint32_t base, uint32_t first) -> uint32_t
{
    return base + first / FOLIAGE_INSTANCE_ALIGN * 3u;
}
} // namespace

auto foliage_gpu_layout::get_element_count() const -> uint32_t
{
    return cell_capacity_ * FOLIAGE_CELL_ELEMENTS + instance_capacity_ / FOLIAGE_INSTANCE_ALIGN * 3u;
}

auto foliage_gpu_layout::get_instance_element(size_t index) const -> uint32_t
{
    return foliage_instance_element(get_instance_base(), index < slots_.size() ? slots_[index].first : 0u);
}

void foliage_gpu_layout::relayout(const foliage_store& store)
{
    const auto& cells = store.get_cells();
    cell_capacity_ = uint32_t(cells.size() + cells.size() / 2u + 16u);
    uint32_t total = 0;
    slots_.assign(cells.size(), {});
    for(size_t c = 0; c < cells.size(); ++c)
    {
        auto& slot = slots_[c];
        slot.first = total;
        slot.capacity = foliage_slot_capacity(uint32_t(cells[c].instances.size()));
        total += slot.capacity;
    }
    instance_end_ = total;
    instance_capacity_ = foliage_round_even(total + total / 4u + 64u);
    has_layout_ = true;
}

void foliage_gpu_layout::mark_uploaded(size_t index)
{
    if(index < slots_.size())
    {
        slots_[index].hash = infos_[index].hash;
        slots_[index].is_uploaded = true;
    }
}

auto foliage_gpu_layout::plan_sync(const foliage_store& store) -> plan
{
    plan result;
    const auto& cells = store.get_cells();
    infos_.resize(cells.size());
    result.relayout = !has_layout_ || cells.size() > cell_capacity_;
    for(size_t c = 0; c < cells.size(); ++c)
    {
        const uint64_t hash = store.get_cell_hash(c);
        if(c < slots_.size() && slots_[c].is_uploaded && slots_[c].hash == hash)
        {
            continue;
        }
        infos_[c] = make_foliage_cell_info(store, c);
        result.uploads.push_back(c);
    }
    if(!result.relayout)
    {
        slots_.resize(cells.size());
        // A cell that outgrew its slot moves to the end; past the end of the buffer, everything is laid out anew.
        for(const size_t c : result.uploads)
        {
            auto& slot = slots_[c];
            const uint32_t count = uint32_t(cells[c].instances.size());
            if(count <= slot.capacity)
            {
                continue;
            }
            const uint32_t capacity = foliage_slot_capacity(count);
            if(instance_end_ + capacity > instance_capacity_)
            {
                result.relayout = true;
                break;
            }
            slot.first = instance_end_;
            slot.capacity = capacity;
            instance_end_ += capacity;
        }
    }
    if(result.relayout)
    {
        for(size_t c = 0; c < cells.size(); ++c)
        {
            if(infos_[c].hash != store.get_cell_hash(c) || infos_[c].max_scales.empty())
            {
                infos_[c] = make_foliage_cell_info(store, c);
            }
        }
        relayout(store);
        result.uploads.resize(cells.size());
        for(size_t c = 0; c < cells.size(); ++c)
        {
            result.uploads[c] = c;
        }
    }
    firsts_.resize(cells.size());
    for(size_t c = 0; c < cells.size(); ++c)
    {
        firsts_[c] = slots_[c].first;
    }
    return result;
}

foliage_gpu_store::foliage_gpu_store()
    : buffer_("s_foliage_instances", shader_buffer_element::uint4, get_vertex_shader_buffer_storage())
{
    buffer_.init();
}

foliage_gpu_store::~foliage_gpu_store()
{
    buffer_.destroy();
}

auto foliage_gpu_store::get_gpu_bytes() const -> uint64_t
{
    return uint64_t(buffer_.get_capacity()) * 16u;
}

void foliage_gpu_store::upload_cell(const foliage_store& store, size_t index)
{
    const auto& cell = store.get_cells()[index];
    // The box: two elements of float bits.
    const float box[8] = {cell.box_min.x, cell.box_min.y, cell.box_min.z, 0.0f, cell.box_size.x, cell.box_size.y, cell.box_size.z, 0.0f};
    buffer_.update(uint32_t(index) * FOLIAGE_CELL_ELEMENTS, FOLIAGE_CELL_ELEMENTS, box);
    // The instances, padded to a pair so the slot's elements are whole.
    const uint32_t count = uint32_t(cell.instances.size());
    if(count > 0)
    {
        const uint32_t padded = foliage_round_even(count);
        staging_.assign(size_t(padded) * 6u, 0u);
        std::memcpy(staging_.data(), cell.instances.data(), size_t(count) * sizeof(foliage_instance));
        buffer_.update(layout_.get_instance_element(index), padded / FOLIAGE_INSTANCE_ALIGN * 3u, staging_.data());
    }
    layout_.mark_uploaded(index);
    ++uploaded_cells_;
    ++last_sync_uploads_;
}

void foliage_gpu_store::sync(const foliage_store& store)
{
    if(&store == synced_store_ && store.get_revision() == synced_revision_ && buffer_.is_valid())
    {
        return;
    }
    synced_store_ = &store;
    synced_revision_ = store.get_revision();
    last_sync_uploads_ = 0;
    if(!buffer_.is_valid())
    {
        // A buffer made again holds nothing: every cell goes up.
        layout_.reset();
    }
    const auto plan = layout_.plan_sync(store);
    if(plan.relayout)
    {
        buffer_.reserve(layout_.get_element_count());
    }
    for(const size_t c : plan.uploads)
    {
        upload_cell(store, c);
    }
}

} // namespace unravel
