#include "skinning_palette_buffer.h"
#include "model.h"

#include <engine/profiler/profiler.h>
#include <engine/rendering/gpu_resource_utils.h>

#include <base/hash.hpp>

#include <concurrency/parallel.h>

#include <algorithm>
#include <cassert>

namespace unravel
{
namespace
{
/// Fewer palettes than this are packed on the calling thread: the dispatch would cost more than the packing.
constexpr size_t PARALLEL_PACK_MIN_PALETTES = 64;

/// bgfx's release callback for an upload: the render thread is done with the rows.
void release_upload_storage(void* /*data*/, void* user_data)
{
    static_cast<std::atomic<bool>*>(user_data)->store(false, std::memory_order_release);
}

/// The rows of @p palettes.
auto count_palette_rows(const std::vector<pose_mat4>& palettes) -> uint32_t
{
    uint32_t rows = 0;
    for(const auto& palette : palettes)
    {
        rows += static_cast<uint32_t>(palette.transforms.size()) * skinning_palette_rows::ROWS_PER_BONE;
    }
    return rows;
}

/// Whether @p previous has a palette of the same bones for each of @p palettes.
auto has_palette_layout(const std::vector<pose_mat4>& previous, const std::vector<pose_mat4>& palettes) -> bool
{
    if(previous.size() != palettes.size())
    {
        return false;
    }
    for(size_t i = 0; i < palettes.size(); ++i)
    {
        if(previous[i].transforms.size() != palettes[i].transforms.size())
        {
            return false;
        }
    }
    return true;
}

/// Whether @p changes names the bones of @p palettes, at most half of them: palettes worth keeping while they change.
auto is_few_changes(const skinning_palette_changes& changes, const std::vector<pose_mat4>& palettes) -> bool
{
    size_t changed = 0;
    size_t bones = 0;
    for(size_t i = 0; i < palettes.size(); ++i)
    {
        changed += changes.bones[i].size();
        bones += palettes[i].transforms.size();
    }
    return changed * 2 <= bones;
}

/// Packs @p palettes one after another from @p rows on.
void pack_palettes(const std::vector<pose_mat4>& palettes, math::vec4* rows)
{
    for(const auto& palette : palettes)
    {
        skinning_palette_rows::pack_bones(palette.transforms, rows);
        rows += palette.transforms.size() * skinning_palette_rows::ROWS_PER_BONE;
    }
}

/// The room for kept rows that holds @p required rows, from @p current: grown as storage grows when it is short,
/// halved while a quarter would do, none for no rows. Whole texture rows, so the frame's rows start on one.
auto get_kept_capacity(uint32_t current, uint32_t required) -> uint32_t
{
    if(required == 0)
    {
        return 0;
    }
    uint32_t capacity = current;
    if(required > current)
    {
        capacity = gpu_resource::grow_capacity(current, required, SKINNING_PALETTE_INITIAL_ROWS);
    }
    else if(required * 4 <= current)
    {
        capacity = current / 2;
    }
    return (capacity + SHADER_BUFFER_TEXTURE_WIDTH - 1) / SHADER_BUFFER_TEXTURE_WIDTH * SHADER_BUFFER_TEXTURE_WIDTH;
}
} // namespace

void skinning_palette_rows::clear()
{
    rows_.clear();
}

auto skinning_palette_rows::reserve(size_t bone_count) -> uint32_t
{
    if(bone_count == 0)
    {
        return INVALID_ROW;
    }
    const auto first = static_cast<uint32_t>(rows_.size());
    rows_.resize(rows_.size() + bone_count * ROWS_PER_BONE);
    return first;
}

void skinning_palette_rows::pack(uint32_t first_row, hpp::span<const math::mat4> bones)
{
    pack_bones(bones, rows_.data() + first_row);
}

auto skinning_palette_rows::append(hpp::span<const math::mat4> bones) -> uint32_t
{
    const uint32_t first = reserve(bones.size());
    if(first != INVALID_ROW)
    {
        pack(first, bones);
    }
    return first;
}

auto skinning_palette_rows::get_rows() const -> hpp::span<const math::vec4>
{
    return {rows_.data(), rows_.size()};
}

auto skinning_palette_rows::get_row_count() const -> uint32_t
{
    return static_cast<uint32_t>(rows_.size());
}

void skinning_palette_rows::swap_storage(std::vector<math::vec4>& storage)
{
    rows_.swap(storage);
}

void skinning_palette_rows::pack_bone(const math::mat4& bone, math::vec4* rows)
{
    for(int row = 0; row < static_cast<int>(ROWS_PER_BONE); ++row)
    {
        rows[row] = math::vec4(bone[0][row], bone[1][row], bone[2][row], bone[3][row]);
    }
}

void skinning_palette_rows::pack_bones(hpp::span<const math::mat4> bones, math::vec4* rows)
{
    for(const auto& bone : bones)
    {
        pack_bone(bone, rows);
        rows += ROWS_PER_BONE;
    }
}

auto skinning_palette_rows::unpack_bone(const math::vec4* rows) -> math::mat4
{
    math::mat4 bone(1.0f);
    for(int row = 0; row < static_cast<int>(ROWS_PER_BONE); ++row)
    {
        for(int column = 0; column < 4; ++column)
        {
            bone[column][row] = rows[row][column];
        }
    }
    return bone;
}

skinning_palette_buffer::skinning_palette_buffer() = default;

skinning_palette_buffer::~skinning_palette_buffer()
{
    assert(!bgfx::isValid(rows_uniform_) && "destroy() must run before the graphics backend shuts down");
}

void skinning_palette_buffer::init()
{
    storage_.set_storage(get_vertex_shader_buffer_storage());
    storage_.init();
    if(!bgfx::isValid(rows_uniform_))
    {
        rows_uniform_ = bgfx::createUniform("u_skin_rows", bgfx::UniformType::Vec4);
    }
}

void skinning_palette_buffer::begin_frame()
{
    ++frame_;
    rows_.clear();
    first_rows_.clear();
    pending_.clear();
    flushed_ = false;
    forget_unseen_owners();
    arrange_kept_rows();
}

void skinning_palette_buffer::forget_unseen_owners()
{
    for(auto it = owners_.begin(); it != owners_.end();)
    {
        if(it->second.frame + SKINNING_PALETTE_KEPT_FRAMES < frame_)
        {
            release_kept_rows(it->second);
            it = owners_.erase(it);
        }
        else
        {
            ++it;
        }
    }
}

void skinning_palette_buffer::arrange_kept_rows()
{
    const bool is_sparse = kept_free_ * 2 > kept_used_;
    if(kept_wanted_ == 0 && !is_sparse)
    {
        return;
    }
    const uint32_t capacity =
        get_kept_capacity(get_frame_first_row(), kept_used_ - kept_free_ + kept_wanted_);
    if(kept_free_ == 0)
    {
        // No row was freed: the kept rows stay where the storage holds them, with the room asked for.
        kept_rows_.resize(capacity);
        kept_wanted_ = 0;
        return;
    }
    // Changes not uploaded yet name rows where they were: the storage then takes every kept row again.
    const bool marks_all = !kept_changes_.empty();
    kept_changes_.clear();
    kept_scratch_.assign(capacity, math::vec4(0.0f));
    uint32_t used = 0;
    for(auto&& item : owners_)
    {
        auto& entry = item.second;
        std::copy_n(kept_rows_.begin() + entry.kept_first, entry.kept_count, kept_scratch_.begin() + used);
        if(!marks_all && entry.kept_first != used)
        {
            mark_kept_changed(used, entry.kept_count);
        }
        entry.kept_first = used;
        used += entry.kept_count;
    }
    kept_rows_.swap(kept_scratch_);
    kept_used_ = used;
    kept_free_ = 0;
    kept_wanted_ = 0;
    if(marks_all)
    {
        mark_kept_changed(0, used);
    }
}

auto skinning_palette_buffer::owner_key_hash::operator()(const owner_key& key) const noexcept -> std::size_t
{
    std::size_t hash = std::hash<const void*>{}(key.registry);
    utils::hash_combine(hash, entt::to_integral(key.entity));
    return hash;
}

auto skinning_palette_buffer::acquire(entt::const_handle owner,
                                      const std::vector<pose_mat4>& palettes,
                                      const std::vector<pose_mat4>* previous,
                                      uint64_t stamp,
                                      uint64_t previous_stamp,
                                      const skinning_palette_changes* changes) -> model_rows
{
    assert(!flushed_ && "palettes acquired after this frame's upload never reach the GPU");
    owner_entry unowned;
    auto& entry = owner ? owners_[owner_key{owner.registry(), owner.entity()}] : unowned;
    if(entry.frame != frame_)
    {
        entry.frame = frame_;
        entry.has_current = false;
        entry.has_previous = false;
    }
    reserve_rows(entry, palettes, previous, stamp, previous_stamp, changes);
    model_rows result;
    result.current = {first_rows_.data() + entry.first_current, entry.palette_count};
    if(entry.has_previous)
    {
        result.previous = {first_rows_.data() + entry.first_previous, entry.palette_count};
    }
    return result;
}

auto skinning_palette_buffer::acquire_packed(entt::const_handle owner,
                                             const std::vector<pose_mat4>& palettes,
                                             const std::vector<pose_mat4>* previous,
                                             uint64_t stamp,
                                             uint64_t previous_stamp,
                                             const skinning_palette_changes* changes) -> model_rows
{
    const auto first_job = static_cast<std::ptrdiff_t>(pending_.size());
    const auto rows = acquire(owner, palettes, previous, stamp, previous_stamp, changes);
    const auto jobs_begin = pending_.begin() + first_job;
    std::for_each(jobs_begin,
                  pending_.end(),
                  [&](const pack_job& job)
                  {
                      rows_.pack(job.first_row, job.bones);
                  });
    pending_.erase(jobs_begin, pending_.end());
    return rows;
}

void skinning_palette_buffer::reserve_rows(owner_entry& entry,
                                           const std::vector<pose_mat4>& palettes,
                                           const std::vector<pose_mat4>* previous,
                                           uint64_t stamp,
                                           uint64_t previous_stamp,
                                           const skinning_palette_changes* changes)
{
    if(!entry.has_current)
    {
        entry.first_current = static_cast<uint32_t>(first_rows_.size());
        entry.palette_count = static_cast<uint32_t>(palettes.size());
        if(!take_kept_rows(entry, palettes, stamp, changes))
        {
            for(const auto& palette : palettes)
            {
                first_rows_.push_back(queue_palette(palette.transforms));
            }
        }
        entry.has_current = true;
    }
    if(previous != nullptr && !entry.has_previous)
    {
        entry.first_previous = static_cast<uint32_t>(first_rows_.size());
        // Previous palettes with the current stamp are the current ones: they share their rows.
        const bool is_unchanged = stamp != 0 && previous_stamp == stamp;
        if(is_unchanged || !take_kept_previous_rows(entry, palettes, *previous, previous_stamp))
        {
            for(uint32_t index = 0; index < entry.palette_count; ++index)
            {
                const bool has_matching_previous = !is_unchanged && index < previous->size() &&
                                                   (*previous)[index].transforms.size() == palettes[index].transforms.size();
                const uint32_t row = has_matching_previous ? queue_palette((*previous)[index].transforms)
                                                           : first_rows_[entry.first_current + index];
                first_rows_.push_back(row);
            }
        }
        entry.has_previous = true;
    }
}

auto skinning_palette_buffer::take_kept_rows(owner_entry& entry,
                                             const std::vector<pose_mat4>& palettes,
                                             uint64_t stamp,
                                             const skinning_palette_changes* changes) -> bool
{
    if(stamp != 0 && stamp == entry.stamp)
    {
        entry.held_frames = std::min(entry.held_frames + 1, SKINNING_PALETTE_HELD_FRAMES);
        if(entry.kept_count == 0 && (entry.held_frames < SKINNING_PALETTE_HELD_FRAMES || !keep_rows(entry, palettes)))
        {
            return false;
        }
        if(entry.held_frames == SKINNING_PALETTE_HELD_FRAMES)
        {
            // At rest the previous palettes are the current ones.
            drop_kept_previous(entry);
        }
        add_kept_first_rows(entry.kept_first, palettes);
        return true;
    }
    const bool is_update = is_kept_update(entry, palettes, stamp, changes);
    entry.stamp = stamp;
    entry.held_frames = 0;
    if(!is_update)
    {
        // Palettes that just changed stay in the frame's rows until they held for a few frames.
        release_kept_rows(entry);
        return false;
    }
    if(entry.kept_count > 0)
    {
        update_kept_rows(entry, palettes, *changes);
    }
    else if(!is_few_changes(*changes, palettes) || !keep_rows(entry, palettes))
    {
        return false;
    }
    add_kept_first_rows(entry.kept_first, palettes);
    return true;
}

auto skinning_palette_buffer::is_kept_update(const owner_entry& entry,
                                             const std::vector<pose_mat4>& palettes,
                                             uint64_t stamp,
                                             const skinning_palette_changes* changes) const -> bool
{
    if(stamp == 0 || changes == nullptr || entry.stamp == 0)
    {
        return false;
    }
    const bool is_next = changes->to_stamp == stamp && changes->from_stamp == entry.stamp;
    const uint32_t kept_current_rows = entry.keeps_previous ? entry.kept_count / 2 : entry.kept_count;
    const bool has_layout = changes->bones.size() == palettes.size() &&
                            (entry.kept_count == 0 || kept_current_rows == count_palette_rows(palettes));
    return is_next && has_layout;
}

auto skinning_palette_buffer::take_kept_previous_rows(owner_entry& entry,
                                                      const std::vector<pose_mat4>& palettes,
                                                      const std::vector<pose_mat4>& previous,
                                                      uint64_t previous_stamp) -> bool
{
    if(entry.kept_count == 0 || !has_palette_layout(previous, palettes))
    {
        return false;
    }
    if(!entry.keeps_previous && !add_kept_previous(entry))
    {
        return false;
    }
    const uint32_t half = entry.kept_count / 2;
    const uint32_t first = entry.kept_first + half;
    if(previous_stamp == 0 || entry.kept_previous_stamp != previous_stamp)
    {
        pack_palettes(previous, kept_rows_.data() + first);
        mark_kept_changed(first, half);
        entry.kept_previous_stamp = previous_stamp;
    }
    add_kept_first_rows(first, previous);
    return true;
}

auto skinning_palette_buffer::keep_rows(owner_entry& entry, const std::vector<pose_mat4>& palettes) -> bool
{
    const uint32_t count = count_palette_rows(palettes);
    const uint32_t first = reserve_kept_rows(count);
    if(first == skinning_palette_rows::INVALID_ROW)
    {
        return false;
    }
    entry.kept_first = first;
    entry.kept_count = count;
    pack_palettes(palettes, kept_rows_.data() + entry.kept_first);
    mark_kept_changed(entry.kept_first, count);
    return true;
}

void skinning_palette_buffer::update_kept_rows(owner_entry& entry,
                                               const std::vector<pose_mat4>& palettes,
                                               const skinning_palette_changes& changes)
{
    catch_up_kept_previous(entry, changes.from_stamp);
    entry.last_changes.clear();
    entry.last_changes_from = changes.from_stamp;
    uint32_t palette_row = 0;
    for(size_t i = 0; i < palettes.size(); ++i)
    {
        const auto& bones = palettes[i].transforms;
        for(const uint32_t bone : changes.bones[i])
        {
            const uint32_t row = palette_row + bone * skinning_palette_rows::ROWS_PER_BONE;
            skinning_palette_rows::pack_bone(bones[bone], kept_rows_.data() + entry.kept_first + row);
            auto& ranges = entry.last_changes;
            if(!ranges.empty() && ranges.back().first + ranges.back().count == row)
            {
                ranges.back().count += skinning_palette_rows::ROWS_PER_BONE;
            }
            else
            {
                ranges.push_back({row, skinning_palette_rows::ROWS_PER_BONE});
            }
        }
        palette_row += static_cast<uint32_t>(bones.size()) * skinning_palette_rows::ROWS_PER_BONE;
    }
    for(const auto& range : entry.last_changes)
    {
        mark_kept_changed(entry.kept_first + range.first, range.count);
    }
}

void skinning_palette_buffer::catch_up_kept_previous(owner_entry& entry, uint64_t current_stamp)
{
    if(!entry.keeps_previous || entry.kept_previous_stamp == current_stamp)
    {
        return;
    }
    const uint32_t half = entry.kept_count / 2;
    const auto current = kept_rows_.begin() + entry.kept_first;
    const auto previous = current + half;
    if(entry.kept_previous_stamp != 0 && entry.kept_previous_stamp == entry.last_changes_from)
    {
        for(const auto& range : entry.last_changes)
        {
            std::copy_n(current + range.first, range.count, previous + range.first);
            mark_kept_changed(entry.kept_first + half + range.first, range.count);
        }
    }
    else
    {
        std::copy_n(current, half, previous);
        mark_kept_changed(entry.kept_first + half, half);
    }
    entry.kept_previous_stamp = current_stamp;
}

auto skinning_palette_buffer::add_kept_previous(owner_entry& entry) -> bool
{
    const uint32_t count = entry.kept_count;
    const uint32_t first = reserve_kept_rows(count * 2);
    if(first == skinning_palette_rows::INVALID_ROW)
    {
        return false;
    }
    // This frame's draws may read the rows where they are: they stay until the next arrange.
    std::copy_n(kept_rows_.begin() + entry.kept_first, count, kept_rows_.begin() + first);
    mark_kept_changed(first, count);
    kept_free_ += count;
    entry.kept_first = first;
    entry.kept_count = count * 2;
    entry.keeps_previous = true;
    entry.kept_previous_stamp = 0;
    return true;
}

void skinning_palette_buffer::drop_kept_previous(owner_entry& entry)
{
    if(!entry.keeps_previous)
    {
        return;
    }
    const uint32_t half = entry.kept_count / 2;
    kept_free_ += half;
    entry.kept_count = half;
    entry.keeps_previous = false;
    entry.kept_previous_stamp = 0;
    entry.last_changes.clear();
}

void skinning_palette_buffer::add_kept_first_rows(uint32_t first, const std::vector<pose_mat4>& palettes)
{
    uint32_t row = first;
    for(const auto& palette : palettes)
    {
        if(palette.transforms.empty())
        {
            first_rows_.push_back(skinning_palette_rows::INVALID_ROW);
            continue;
        }
        first_rows_.push_back(row);
        row += static_cast<uint32_t>(palette.transforms.size()) * skinning_palette_rows::ROWS_PER_BONE;
    }
}

auto skinning_palette_buffer::reserve_kept_rows(uint32_t count) -> uint32_t
{
    if(kept_used_ + count > get_frame_first_row())
    {
        kept_wanted_ += count;
        return skinning_palette_rows::INVALID_ROW;
    }
    const uint32_t first = kept_used_;
    kept_used_ += count;
    return first;
}

void skinning_palette_buffer::release_kept_rows(owner_entry& entry)
{
    drop_kept_previous(entry);
    kept_free_ += entry.kept_count;
    entry.kept_count = 0;
}

void skinning_palette_buffer::mark_kept_changed(uint32_t first, uint32_t count)
{
    if(count == 0)
    {
        return;
    }
    // Rows marked in order join the range before them while they are close to it.
    if(!kept_changes_.empty())
    {
        auto& last = kept_changes_.back();
        const uint32_t last_end = last.first + last.count;
        if(first >= last.first && first <= last_end + SKINNING_PALETTE_KEPT_MERGE_GAP)
        {
            last.count = std::max(last_end, first + count) - last.first;
            return;
        }
    }
    kept_changes_.push_back({first, count});
}

auto skinning_palette_buffer::has_kept_changes() const -> bool
{
    return !kept_changes_.empty();
}

void skinning_palette_buffer::merge_kept_changes()
{
    if(kept_changes_.size() < 2)
    {
        return;
    }
    std::sort(kept_changes_.begin(),
              kept_changes_.end(),
              [](const row_range& a, const row_range& b)
              {
                  return a.first < b.first;
              });
    size_t last = 0;
    for(size_t i = 1; i < kept_changes_.size(); ++i)
    {
        auto& merged = kept_changes_[last];
        const auto& next = kept_changes_[i];
        const uint32_t merged_end = merged.first + merged.count;
        if(next.first <= merged_end + SKINNING_PALETTE_KEPT_MERGE_GAP)
        {
            merged.count = std::max(merged_end, next.first + next.count) - merged.first;
        }
        else
        {
            kept_changes_[++last] = next;
        }
    }
    kept_changes_.resize(last + 1);
    if(kept_changes_.size() > SKINNING_PALETTE_KEPT_MAX_RANGES)
    {
        const uint32_t end = kept_changes_.back().first + kept_changes_.back().count;
        kept_changes_.assign(1, {kept_changes_.front().first, end - kept_changes_.front().first});
    }
}

auto skinning_palette_buffer::count_kept_changes() const -> uint32_t
{
    uint32_t rows = 0;
    for(const auto& range : kept_changes_)
    {
        rows += range.count;
    }
    return rows;
}

void skinning_palette_buffer::upload_kept_changes(const shader_buffer& storage) const
{
    for(const auto& range : kept_changes_)
    {
        storage.update(range.first, range.count, kept_rows_.data() + range.first);
    }
}

auto skinning_palette_buffer::queue_palette(hpp::span<const math::mat4> bones) -> uint32_t
{
    const uint32_t first_row = rows_.reserve(bones.size());
    if(first_row == skinning_palette_rows::INVALID_ROW)
    {
        return first_row;
    }
    pending_.push_back({bones, first_row});
    return get_frame_first_row() + first_row;
}

void skinning_palette_buffer::pack_pending()
{
    if(pending_.empty())
    {
        return;
    }
    APP_SCOPE_PERF("Rendering/Skinning Palettes/Pack");
    // Every job owns its own rows, so the jobs need no synchronisation.
    poolstl::for_each_par_if(pending_.size() >= PARALLEL_PACK_MIN_PALETTES,
                             pending_.begin(),
                             pending_.end(),
                             [&](const pack_job& job)
                             {
                                 rows_.pack(job.first_row, job.bones);
                             });
    pending_.clear();
}

void skinning_palette_buffer::bind()
{
    ensure_storage();
    storage_.bind(SKINNING_PALETTE_STAGE);
}

void skinning_palette_buffer::bind(uint32_t first_row, uint32_t previous_first_row)
{
    bind();
    const math::vec4 rows(float(first_row), float(previous_first_row), 0.0f, 0.0f);
    bgfx::setUniform(rows_uniform_, math::value_ptr(rows));
}

void skinning_palette_buffer::flush()
{
    APP_SCOPE_PERF("Rendering/Skinning Palettes/Upload");
    pack_pending();
    flushed_ = true;
    const uint32_t frame_rows = rows_.get_row_count();
    if(frame_rows > 0 || has_kept_changes())
    {
        // New storage takes every kept row.
        ensure_storage();
    }
    merge_kept_changes();
    uploaded_row_count_ = frame_rows + count_kept_changes();
    hpp::span<const math::vec4> uploaded = rows_.get_rows();
    if(storage_.is_valid())
    {
        upload_kept_changes(storage_);
    }
    if(storage_.is_valid() && frame_rows > 0)
    {
        // The rows go to bgfx by reference: the storage stays with this frame's upload until bgfx releases it, and
        // the rows continue in a free storage.
        auto& upload = take_free_storage();
        rows_.swap_storage(upload.rows);
        uploaded = {upload.rows.data(), frame_rows};
        upload.in_flight.store(true, std::memory_order_relaxed);
        storage_.update_by_reference(get_frame_first_row(),
                                     frame_rows,
                                     upload.rows.data(),
                                     &release_upload_storage,
                                     &upload.in_flight);
    }
    upload_retired(uploaded);
    kept_changes_.clear();
}

void skinning_palette_buffer::upload_retired(hpp::span<const math::vec4> rows)
{
    // bgfx keeps a destroyed resource until the frame that used it is rendered.
    for(auto& retired : retired_)
    {
        upload_kept_changes(retired);
        retired.update(get_frame_first_row(), static_cast<uint32_t>(rows.size()), rows.data());
        retired.destroy();
    }
    retired_.clear();
}

auto skinning_palette_buffer::take_free_storage() -> upload_storage&
{
    for(auto& upload : uploads_)
    {
        if(!upload->in_flight.load(std::memory_order_acquire))
        {
            return *upload;
        }
    }
    // Every storage is still on its way to the GPU (frames in flight): one more.
    uploads_.push_back(std::make_unique<upload_storage>());
    return *uploads_.back();
}

void skinning_palette_buffer::destroy()
{
    upload_retired({});
    storage_.destroy();
    gpu_resource::destroy_handle(rows_uniform_);
}

auto skinning_palette_buffer::get_uploaded_row_count() const -> uint32_t
{
    return uploaded_row_count_;
}

auto skinning_palette_buffer::get_rows() const -> hpp::span<const math::vec4>
{
    return rows_.get_rows();
}

auto skinning_palette_buffer::get_frame_first_row() const -> uint32_t
{
    return static_cast<uint32_t>(kept_rows_.size());
}

auto skinning_palette_buffer::get_kept_rows() const -> hpp::span<const math::vec4>
{
    return {kept_rows_.data(), kept_used_};
}

void skinning_palette_buffer::ensure_storage()
{
    const uint32_t reserved = get_frame_first_row() + rows_.get_row_count();
    const uint32_t capacity = storage_.get_capacity();
    if(storage_.is_valid() && reserved <= capacity)
    {
        return;
    }
    shader_buffer grown(SKINNING_PALETTE_SAMPLER, shader_buffer_element::float4, storage_.get_storage());
    grown.init();
    grown.reserve(gpu_resource::grow_capacity(capacity, reserved, SKINNING_PALETTE_INITIAL_ROWS));
    if(storage_.is_valid())
    {
        retired_.push_back(std::move(storage_));
    }
    else
    {
        storage_.destroy();
    }
    storage_ = std::move(grown);
    mark_kept_changed(0, kept_used_);
}

} // namespace unravel
