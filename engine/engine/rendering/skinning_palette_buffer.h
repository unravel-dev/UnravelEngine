#pragma once
#include <engine/ecs/registry_entity.h>
#include <engine/engine_export.h>
#include <engine/rendering/shader_buffer.h>

#include <bgfx/bgfx.h>
#include <entt/container/dense_map.hpp>
#include <entt/entity/handle.hpp>
#include <entt/entity/registry.hpp>
#include <hpp/span.hpp>
#include <math/math.h>

#include <atomic>
#include <cstdint>
#include <limits>
#include <memory>
#include <vector>

namespace unravel
{
struct pose_mat4;
struct skinning_palette_changes;

/// Binding stage of the palettes in the skinned shaders (s_skin_palettes in skinning_palette.sh). Below 8: D3D11
/// feature level 11.0 binds 8 buffers per draw. Clear of the G-buffer material samplers (0-5) and the shadow cutout
/// sampler (0).
constexpr uint8_t SKINNING_PALETTE_STAGE = 7;
/// The palettes' sampler uniform where they live in a texture (skinning_palette.sh).
constexpr const char* SKINNING_PALETTE_SAMPLER = "s_skin_palettes";
/// Rows the palette storages start with (64 KiB): the frame's palettes and the baked animations' rows.
constexpr uint32_t SKINNING_PALETTE_INITIAL_ROWS = 4096;
/// Frames a model's kept palette rows stay without the model being drawn, before they are freed.
constexpr uint64_t SKINNING_PALETTE_KEPT_FRAMES = 120;
/// Frames a model draws with unchanged palettes before they move to kept rows: palettes that change at a lower rate
/// than the frames (bones moved in fixed steps) stay in the frame's rows.
constexpr uint32_t SKINNING_PALETTE_HELD_FRAMES = 3;
/// Changed kept rows closer than this are uploaded as one range: each range is an update of its own.
constexpr uint32_t SKINNING_PALETTE_KEPT_MERGE_GAP = 48;
/// The most ranges of changed kept rows a frame uploads one by one; more go up as the one range around them.
constexpr size_t SKINNING_PALETTE_KEPT_MAX_RANGES = 64;

/**
 * @brief The bone rows of one frame before they reach the GPU. A bone is the top three rows of its affine skinning
 * matrix (bone world x inverse bind); the bottom row is always (0, 0, 0, 1), and the shaders restore the blend of it.
 */
class ENGINE_EXPORT skinning_palette_rows
{
public:
    static constexpr uint32_t ROWS_PER_BONE = 3;
    /// The row of a palette without bones. No vertex reads it: a submesh without a palette is never drawn.
    static constexpr uint32_t INVALID_ROW = std::numeric_limits<uint32_t>::max();

    void clear();
    /// Reserves the rows of @p bone_count bones and returns the first one, INVALID_ROW for no bones. pack() fills them.
    auto reserve(size_t bone_count) -> uint32_t;
    /// Packs @p bones into the rows reserved from @p first_row on. Calls for distinct reservations may run in
    /// parallel.
    void pack(uint32_t first_row, hpp::span<const math::mat4> bones);
    /// reserve() and pack() in one.
    auto append(hpp::span<const math::mat4> bones) -> uint32_t;
    auto get_rows() const -> hpp::span<const math::vec4>;
    auto get_row_count() const -> uint32_t;
    /// Exchanges the row storage with @p storage (the upload hands the rows to the GPU without copying them).
    void swap_storage(std::vector<math::vec4>& storage);

    /// Writes the top three rows of @p bone to @p rows (row i = (m[0][i], m[1][i], m[2][i], m[3][i])).
    static void pack_bone(const math::mat4& bone, math::vec4* rows);
    /// pack_bone for each of @p bones, one after another from @p rows on.
    static void pack_bones(hpp::span<const math::mat4> bones, math::vec4* rows);
    /// The inverse of pack_bone.
    static auto unpack_bone(const math::vec4* rows) -> math::mat4;

private:
    std::vector<math::vec4> rows_;
};

/**
 * @brief The bone palettes of the skinned draws of one frame, in one shader buffer: a storage buffer, or a texture on
 * devices whose vertex shaders read no storage buffers.
 *
 * The first draw path that needs a model's palettes in a frame reserves their rows; every later view of the frame
 * (shadow cascades and faces, probe captures, the velocity pass) gets the same rows. pack_pending() fills the rows in
 * parallel at the end of each pipeline run, while the models' palettes are certain to be alive. flush() uploads
 * everything once, right before the frame is submitted: bgfx runs updates ahead of the frame's draws, so draws recorded
 * earlier in the frame read this frame's rows. A draw binds storage that holds every row reserved so far; when later
 * rows need more, new storage takes over and the old one gets the rows it holds too, for the draws recorded with it.
 *
 * Palettes that keep their stamp for SKINNING_PALETTE_HELD_FRAMES frames (a model at rest) move to kept rows, which
 * stay in the storage across frames: they are packed and uploaded once, and again only when the kept rows move. They go
 * back to the frame's rows when they change, unless the model says which bones changed (skinning_palette_changes, the
 * pieces of a broken object while some of them move): then only those bones are packed into the kept rows and
 * uploaded, and palettes changed at no more than half their bones move to kept rows at once. Such an owner keeps its
 * previous-frame palettes in kept rows too, after its current ones, for the velocity pass. Kept rows are freed once the
 * model was not drawn for SKINNING_PALETTE_KEPT_FRAMES frames. The kept rows come first in the storage and the frame's
 * rows after them; the room for kept rows changes only when a frame begins.
 * Main thread only.
 */
class ENGINE_EXPORT skinning_palette_buffer
{
public:
    /// The first row of each of a model's palettes, indexed like the palettes passed to acquire(). Valid until the
    /// next acquire().
    struct model_rows
    {
        hpp::span<const uint32_t> current;
        /// Empty unless acquire() was asked for the previous palettes.
        hpp::span<const uint32_t> previous;

        /// The first row of palette @p index; skinning_palette_rows::INVALID_ROW when it has no bones.
        auto get_current(uint32_t index) const -> uint32_t
        {
            return index < current.size() ? current[index] : skinning_palette_rows::INVALID_ROW;
        }
        /// Where palette @p index was last frame: its current rows when the previous palettes were not asked for.
        auto get_previous(uint32_t index) const -> uint32_t
        {
            return index < previous.size() ? previous[index] : get_current(index);
        }
    };

    skinning_palette_buffer();
    ~skinning_palette_buffer();
    skinning_palette_buffer(const skinning_palette_buffer&) = delete;
    auto operator=(const skinning_palette_buffer&) -> skinning_palette_buffer& = delete;

    /// Picks the storage the device's vertex shaders read and creates the uniforms the skinned programs link with.
    /// Call once the renderer resolved the device's features, before the skinned programs are created.
    void init();
    /// Forgets the previous frame's rows, frees the kept rows of models not drawn for a while and makes room for the
    /// kept rows asked for last frame. Keeps the storage.
    void begin_frame();
    /**
     * @brief The rows of @p owner's palettes this frame, reserving them on the first call of the frame. The palettes
     * are read by the next pack_pending(), so they must stay unchanged until then.
     * @param owner The model's entity. Not the component's address: a host deletes and creates entities between
     *        the runs of a frame, and a new component can take a deleted one's storage. Without one, the palettes
     *        get rows of their own.
     * @param palettes The model's current palettes (model_component::get_skinning_transforms).
     * @param previous The previous-frame palettes for the velocity pass, or null. A palette whose previous pose is
     *        missing or has another bone count gets its current rows.
     * @param stamp Changes whenever @p palettes do (model_component::get_skinning_pose_stamp): palettes an owner
     *        acquires with one stamp for SKINNING_PALETTE_HELD_FRAMES frames get kept rows. 0: never kept.
     * @param previous_stamp The stamp of @p previous: the previous palettes share the current rows when it is @p stamp.
     * @param changes Where @p palettes changed since the stamp before @p stamp (model_component::get_skinning_changes),
     *        or null: kept rows of the palettes before take only those bones.
     */
    auto acquire(entt::const_handle owner,
                 const std::vector<pose_mat4>& palettes,
                 const std::vector<pose_mat4>* previous,
                 uint64_t stamp = 0,
                 uint64_t previous_stamp = 0,
                 const skinning_palette_changes* changes = nullptr) -> model_rows;
    /**
     * @brief acquire(), with the rows it reserves packed at once instead of by the next pack_pending(): for a single
     * draw, which may come outside a pipeline run. The other palettes waiting stay for pack_pending()'s parallel pack.
     */
    auto acquire_packed(entt::const_handle owner,
                        const std::vector<pose_mat4>& palettes,
                        const std::vector<pose_mat4>* previous,
                        uint64_t stamp = 0,
                        uint64_t previous_stamp = 0,
                        const skinning_palette_changes* changes = nullptr) -> model_rows;
    /// Packs the palettes acquired since the last call into their rows. Call before the models can change: at the end
    /// of each pipeline run.
    void pack_pending();
    /// Binds the palettes for the next instanced draw, whose instances carry their first rows (bindings are discarded
    /// with each submit).
    void bind();
    /// Binds the palettes for the next draw of one skinned submesh, whose palette starts at @p first_row and its
    /// previous-frame palette at @p previous_first_row (u_skin_rows of skinning_palette.sh).
    void bind(uint32_t first_row, uint32_t previous_first_row);
    /// Uploads this frame's rows and the kept rows packed or arranged since the last upload. Call once per frame,
    /// before gfx::frame().
    void flush();
    /// Releases the GPU storage and the uniforms. Call before the graphics backend shuts down.
    void destroy();

    /// Rows uploaded by the last flush(), the frame's and the kept ones, for statistics.
    auto get_uploaded_row_count() const -> uint32_t;
    /// This frame's rows so far (until flush() hands them to the GPU), for tests: the row get_frame_first_row()
    /// gives is the first of them.
    auto get_rows() const -> hpp::span<const math::vec4>;
    /// The row this frame's rows start at, past the room for kept rows.
    auto get_frame_first_row() const -> uint32_t;
    /// The kept rows, from row 0 on, for tests.
    auto get_kept_rows() const -> hpp::span<const math::vec4>;

private:
    /// Rows from first on, count of them.
    struct row_range
    {
        uint32_t first = 0;
        uint32_t count = 0;
    };

    /// An owner's rows: this frame's (in first_rows_), and the kept rows of the palettes it last acquired.
    struct owner_entry
    {
        uint32_t first_current = 0;
        uint32_t first_previous = 0;
        uint32_t palette_count = 0;
        bool has_current = false;
        bool has_previous = false;
        /// The frame the owner last acquired in: has_current and has_previous are that frame's.
        uint64_t frame = 0;
        /// The stamp of the palettes the owner last acquired, and the frames it acquired them in since the first.
        uint64_t stamp = 0;
        uint32_t held_frames = 0;
        /// Those palettes' kept rows: kept_count from kept_first on, none while they have no kept rows.
        uint32_t kept_first = 0;
        uint32_t kept_count = 0;
        /// Whether the second half of the kept rows holds previous-frame palettes, and the stamp of those.
        bool keeps_previous = false;
        uint64_t kept_previous_stamp = 0;
        /// The kept rows the last update in place packed, from kept_first, and the stamp the palettes had before it.
        std::vector<row_range> last_changes;
        uint64_t last_changes_from = 0;
    };

    /// A palette waiting for pack_pending(): its bones and the first of its reserved rows.
    struct pack_job
    {
        hpp::span<const math::mat4> bones;
        uint32_t first_row = 0;
    };

    /// Row storage handed to bgfx by reference; bgfx's release callback (render thread) frees it for a later frame.
    struct upload_storage
    {
        std::vector<math::vec4> rows;
        std::atomic<bool> in_flight{false};
    };

    /// Reserves the palettes @p entry does not have yet this frame (the current ones, the previous ones if asked).
    void reserve_rows(owner_entry& entry,
                      const std::vector<pose_mat4>& palettes,
                      const std::vector<pose_mat4>* previous,
                      uint64_t stamp,
                      uint64_t previous_stamp,
                      const skinning_palette_changes* changes);
    /**
     * @brief Gives @p entry's palettes kept rows: the rows they have, packed again at the bones @p changes names, or new
     * ones while there is room, packed at once, once they held their stamp for SKINNING_PALETTE_HELD_FRAMES frames or
     * changed at few bones. Returns false when they take the frame's rows.
     */
    auto take_kept_rows(owner_entry& entry,
                        const std::vector<pose_mat4>& palettes,
                        uint64_t stamp,
                        const skinning_palette_changes* changes) -> bool;
    /// Whether @p changes takes @p entry's palettes from the stamp it holds to @p stamp, for palettes of the layout its
    /// kept rows hold: then its kept rows take only the bones the changes name.
    auto is_kept_update(const owner_entry& entry,
                        const std::vector<pose_mat4>& palettes,
                        uint64_t stamp,
                        const skinning_palette_changes* changes) const -> bool;
    /// Gives @p entry's previous-frame palettes the second half of its kept rows, packed when they are not the
    /// palettes of @p previous_stamp. Returns false when the current palettes have no kept rows.
    auto take_kept_previous_rows(owner_entry& entry,
                                 const std::vector<pose_mat4>& palettes,
                                 const std::vector<pose_mat4>& previous,
                                 uint64_t previous_stamp) -> bool;
    /// New kept rows for @p entry's @p palettes, packed at once; false when there is no room this frame.
    auto keep_rows(owner_entry& entry, const std::vector<pose_mat4>& palettes) -> bool;
    /// Packs the bones @p changes names into @p entry's kept rows, after the previous-frame half took the palettes
    /// they replace.
    void update_kept_rows(owner_entry& entry, const std::vector<pose_mat4>& palettes, const skinning_palette_changes& changes);
    /// Brings the previous-frame half of @p entry's kept rows to the palettes of the current half: by the rows the last
    /// update changed when the half holds the palettes before it, else whole.
    void catch_up_kept_previous(owner_entry& entry, uint64_t current_stamp);
    /// Moves @p entry's kept rows to a block twice as large, the second half for the previous-frame palettes; false
    /// when there is no room this frame.
    auto add_kept_previous(owner_entry& entry) -> bool;
    /// Frees the previous-frame half of @p entry's kept rows.
    void drop_kept_previous(owner_entry& entry);
    /// Adds the first rows of @p palettes, kept from @p first on, to this frame's first rows.
    void add_kept_first_rows(uint32_t first, const std::vector<pose_mat4>& palettes);
    /// The first of @p count kept rows handed out, or INVALID_ROW when there is no room this frame (the next frame
    /// makes it).
    auto reserve_kept_rows(uint32_t count) -> uint32_t;
    /// Frees @p entry's kept rows: the next arrange_kept_rows() takes them back.
    void release_kept_rows(owner_entry& entry);
    /// Forgets the owners not drawn for SKINNING_PALETTE_KEPT_FRAMES frames, with their kept rows.
    void forget_unseen_owners();
    /// Moves the kept rows together, with room for those asked for last frame, once rows were asked for or half the
    /// rows handed out were freed.
    void arrange_kept_rows();
    /// The kept rows from @p first on, @p count of them, changed since the last upload.
    void mark_kept_changed(uint32_t first, uint32_t count);
    /// Kept rows changed since the last upload.
    auto has_kept_changes() const -> bool;
    /// Sorts the changed kept rows into ranges, joining those closer than SKINNING_PALETTE_KEPT_MERGE_GAP.
    void merge_kept_changes();
    /// The changed kept rows, counted once merged.
    auto count_kept_changes() const -> uint32_t;
    /// Copies the kept rows changed since the last upload to @p storage.
    void upload_kept_changes(const shader_buffer& storage) const;
    /// Reserves the rows of @p bones and queues their packing; returns the first row.
    auto queue_palette(hpp::span<const math::mat4> bones) -> uint32_t;
    auto take_free_storage() -> upload_storage&;
    /// Makes the storage hold the kept rows and every frame row reserved so far, retiring storage that holds fewer.
    void ensure_storage();
    /// Gives the retired storages this frame's rows and the kept rows changed, as far as they hold them, and releases
    /// them.
    void upload_retired(hpp::span<const math::vec4> rows);

    skinning_palette_rows rows_;
    /// The palettes' first rows, a run per owner (and a second run once its previous palettes were asked for).
    std::vector<uint32_t> first_rows_;
    /// Every owner drawn in the last SKINNING_PALETTE_KEPT_FRAMES frames.
    entt::dense_map<registry_entity, owner_entry, registry_entity_hash> owners_;
    /// The kept rows as the storage holds them, the room for them its size: kept_used_ rows handed out, kept_free_ of
    /// those freed since the last arrange.
    std::vector<math::vec4> kept_rows_;
    /// arrange_kept_rows() lays the kept rows out here, then swaps it with kept_rows_.
    std::vector<math::vec4> kept_scratch_;
    uint32_t kept_used_ = 0;
    uint32_t kept_free_ = 0;
    /// Kept rows asked for this frame that found no room: the next begin_frame makes it.
    uint32_t kept_wanted_ = 0;
    /// The kept rows to upload.
    std::vector<row_range> kept_changes_;
    uint64_t frame_ = 0;
    std::vector<pack_job> pending_;
    std::vector<std::unique_ptr<upload_storage>> uploads_;
    shader_buffer storage_{SKINNING_PALETTE_SAMPLER, shader_buffer_element::float4, shader_buffer_storage::buffer};
    /// Storage that held too few rows this frame: the draws recorded with it read it until the frame is done.
    std::vector<shader_buffer> retired_;
    /// u_skin_rows of skinning_palette.sh.
    bgfx::UniformHandle rows_uniform_ = BGFX_INVALID_HANDLE;
    uint32_t uploaded_row_count_ = 0;
    /// Set by flush(): rows acquired later in the same frame would never reach the GPU.
    bool flushed_ = false;
};

} // namespace unravel
