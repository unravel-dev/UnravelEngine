#pragma once
#include <engine/engine_export.h>

#include <engine/foliage/foliage_culling.h>
#include <engine/foliage/foliage_store.h>
#include <engine/rendering/shader_buffer.h>

#include <cstdint>
#include <memory>
#include <vector>

namespace unravel
{

/// The stage the FOLIAGE variants read the store at (foliage/foliage_instance.sh): the skinning palette's, which a
/// plant's draw never binds, and which a graph's textures leave free.
constexpr uint8_t FOLIAGE_STORE_STAGE = 7;

/**
 * @class foliage_gpu_layout
 * @brief Where a store's cells live in its GPU buffer, and which of them a sync uploads: the bookkeeping of
 * foliage_gpu_store, apart from the buffer so it can be checked without a GPU.
 *
 * Layout in elements of 16 bytes: cell c's box at 2c (min xyz, 0) and 2c + 1 (size xyz, 0), floats as their bits; the
 * instances from get_instance_base() on, instance k at word 4 * base + 6 * k. Each cell's instances sit in a slot with
 * room to grow; a cell that outgrows its slot moves to the end, and past the end everything is laid out anew.
 */
class ENGINE_EXPORT foliage_gpu_layout
{
public:
    /// What a sync does: lays every cell out anew (and uploads every cell), or uploads the cells listed.
    struct plan
    {
        bool relayout = false;
        std::vector<size_t> uploads;
    };

    /// Brings the layout to @p store: the cells whose content changed since the last plan, and where each one goes.
    auto plan_sync(const foliage_store& store) -> plan;

    /// Marks cell @p index uploaded with the content plan_sync saw.
    void mark_uploaded(size_t index);

    /// Forgets the layout: the next plan lays every cell out anew and uploads all of them (a buffer made again).
    void reset()
    {
        has_layout_ = false;
        slots_.clear();
    }

    /// The element the instances start at (u_foliage_params.x).
    auto get_instance_base() const -> uint32_t
    {
        return cell_capacity_ * 2u;
    }

    /// Elements of 16 bytes the buffer holds for this layout.
    auto get_element_count() const -> uint32_t;

    /// The GPU index of each cell's first instance.
    auto get_cell_firsts() const -> const std::vector<uint32_t>&
    {
        return firsts_;
    }

    /// Instances cell @p index's slot holds at most.
    auto get_slot_capacity(size_t index) const -> uint32_t
    {
        return index < slots_.size() ? slots_[index].capacity : 0u;
    }

    /// make_foliage_cell_info of each cell, kept with the layout.
    auto get_cell_infos() const -> const std::vector<foliage_cell_info>&
    {
        return infos_;
    }

    /// The element cell @p index's instances start at.
    auto get_instance_element(size_t index) const -> uint32_t;

private:
    struct cell_slot
    {
        uint64_t hash = 0;
        uint32_t first = 0;
        uint32_t capacity = 0;
        bool is_uploaded = false;
    };

    /// Lays every cell of @p store out anew, with room to grow.
    void relayout(const foliage_store& store);

    std::vector<cell_slot> slots_;
    std::vector<uint32_t> firsts_;
    std::vector<foliage_cell_info> infos_;
    uint32_t cell_capacity_ = 0;
    uint32_t instance_capacity_ = 0;
    /// The first instance no slot holds.
    uint32_t instance_end_ = 0;
    bool has_layout_ = false;
};

/**
 * @class foliage_gpu_store
 * @brief A store's instances on the GPU, kept between frames: one shader buffer of uint4 elements (a storage buffer,
 * or an rgba32u texture where vertex shaders read no storage buffers), laid out by a foliage_gpu_layout. sync uploads
 * only the cells whose content changed since the last sync, whichever store object holds them (a reload of the same
 * instances uploads nothing).
 */
class ENGINE_EXPORT foliage_gpu_store
{
public:
    foliage_gpu_store();
    ~foliage_gpu_store();
    foliage_gpu_store(const foliage_gpu_store&) = delete;
    auto operator=(const foliage_gpu_store&) -> foliage_gpu_store& = delete;

    /// Brings the GPU copy and the cell infos to @p store. Main thread.
    void sync(const foliage_store& store);

    /// The buffer the FOLIAGE variants read; bind it at FOLIAGE_STORE_STAGE.
    auto get_buffer() const -> const shader_buffer&
    {
        return buffer_;
    }

    /// The element the instances start at (u_foliage_params.x).
    auto get_instance_base() const -> uint32_t
    {
        return layout_.get_instance_base();
    }

    /// The GPU index of each cell's first instance.
    auto get_cell_firsts() const -> const std::vector<uint32_t>&
    {
        return layout_.get_cell_firsts();
    }

    /// make_foliage_cell_info of each cell, kept with the upload.
    auto get_cell_infos() const -> const std::vector<foliage_cell_info>&
    {
        return layout_.get_cell_infos();
    }

    /// Whether the buffer holds the store as last synced.
    auto is_ready() const -> bool
    {
        return buffer_.is_valid();
    }

    /// Cells uploaded since the copy was made, and how many of them in the last sync: what an edit cost.
    auto get_uploaded_cells() const -> uint64_t
    {
        return uploaded_cells_;
    }
    auto get_last_sync_uploads() const -> uint32_t
    {
        return last_sync_uploads_;
    }

    /// Bytes the buffer holds.
    auto get_gpu_bytes() const -> uint64_t;

    /// The render frame it was last drawn or synced in.
    uint32_t last_used_frame = 0;
    /// The store last synced, kept alive while views draw from it.
    std::shared_ptr<const foliage_store> held_store;

private:
    /// Uploads cell @p index's box and instances into its slot.
    void upload_cell(const foliage_store& store, size_t index);

    shader_buffer buffer_;
    foliage_gpu_layout layout_;
    const foliage_store* synced_store_ = nullptr;
    uint64_t synced_revision_ = 0;
    uint64_t uploaded_cells_ = 0;
    uint32_t last_sync_uploads_ = 0;
    std::vector<uint32_t> staging_;
};

} // namespace unravel
