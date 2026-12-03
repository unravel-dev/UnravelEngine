#pragma once
#include <algorithm>
#include <engine/engine_export.h>

#include <math/math.h>

#include <hpp/optional.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

namespace unravel
{

/**
 * @struct foliage_instance
 * @brief One placed plant as the store keeps it on disk and on the GPU: 24 bytes, six 32-bit words
 * (foliage/foliage_instance.sh reads the same words).
 *
 * - position: three 16-bit steps across its cell's box (cell_box_min + step / 65535 * cell_box_size);
 * - yaw: 16 bits of a turn about the plant's up axis;
 * - up: the plant's up axis as a hemi-octahedral vector of two signed bytes (straight up is (0, 0) exactly);
 * - scale: a 16-bit half float;
 * - id: stable for the plant's life: its random seed and its thinning rank;
 * - cell: the index of its cell in the store, so a shader finds the box;
 * - type: its type's index in the component's palette;
 * - flags: foliage_instance_flags.
 */
struct foliage_instance
{
    uint16_t position[3]{};
    uint16_t yaw = 0;
    int8_t up[2]{};
    uint16_t scale = 0;
    uint32_t id = 0;
    uint32_t cell = 0;
    uint16_t type = 0;
    uint16_t flags = 0;
};
static_assert(sizeof(foliage_instance) == 24, "foliage_instance is the 24-byte record foliage_instance.sh reads");

/// What placed a plant.
enum foliage_instance_flags : uint16_t
{
    /// A brush or a conversion placed it.
    foliage_flag_painted = 1u << 0u,
    /// A placement rule placed it: generating the rules again replaces it.
    foliage_flag_generated = 1u << 1u,
};

/// The bit the ids of generated plants carry (generate_foliage_scatter_cell): they come from a hash of where a plant
/// grows, so generating again gives the same ids, and the ids a store hands out never reach them.
constexpr uint32_t FOLIAGE_GENERATED_ID_BIT = 0x80000000u;
/// The largest scale a plant holds: the largest finite number its half-float scale stores.
constexpr float FOLIAGE_MAX_SCALE = 65504.0f;
/// The smallest scale a plant is moved or scaled to: one that its half-float scale stores and its matrix turns back.
constexpr float FOLIAGE_MIN_SCALE = 0.001f;
/// The step a plant's turn about its up axis is stored to, in radians: a 16-bit share of a full turn.
constexpr float FOLIAGE_YAW_STEP = 6.28318530718f / 65536.0f;
/// The step a plant's up axis is stored to, along each of its two signed bytes (an octahedral packing).
constexpr float FOLIAGE_UP_STEP = 1.0f / 127.0f;
/// How many cells' width above or below the other plants of the cell it lands in a plant is moved at most: a cell's
/// heights are stored across its plants' height range, which a plant far off it would stretch, coarsening theirs.
constexpr float FOLIAGE_MOVE_HEIGHT_CELLS = 4.0f;

/**
 * @brief A plant in the component's space, decoded: where it stands, its up axis, its turn about that axis, its
 * uniform scale, its type, its flags and its id.
 */
struct foliage_placement
{
    math::vec3 position{0.0f};
    math::vec3 up{0.0f, 1.0f, 0.0f};
    /// Radians about the up axis.
    float yaw = 0.0f;
    float scale = 1.0f;
    uint16_t type = 0;
    uint16_t flags = 0;
    uint32_t id = 0;
};

/// Whether @p a and @p b are alike in every field: the same plant, in the same place, turned and scaled alike.
inline auto operator==(const foliage_placement& a, const foliage_placement& b) -> bool
{
    return a.position == b.position && a.up == b.up && a.yaw == b.yaw && a.scale == b.scale && a.type == b.type && a.flags == b.flags &&
           a.id == b.id;
}

/// Whether @p a and @p b differ in any field.
inline auto operator!=(const foliage_placement& a, const foliage_placement& b) -> bool
{
    return !(a == b);
}

/**
 * @brief A square of the component's ground, cell_size a side, and the plants standing in it: the unit the renderer
 * culls and uploads, and an edit rewrites.
 */
struct foliage_cell
{
    /// The cell's place on the grid: it covers x * cell_size to (x + 1) * cell_size, and likewise z.
    int32_t x = 0;
    int32_t z = 0;
    /// The box the positions are stored across (component space): the cell's square and its plants' height range.
    math::vec3 box_min{0.0f};
    math::vec3 box_size{1.0f};
    std::vector<foliage_instance> instances;
    /// The largest scale of its plants, kept by the store as they change; not saved.
    float max_scale = 0.0f;
};

/**
 * @class foliage_store
 * @brief The plants of a Foliage component (a .finst asset, written by the editor's foliage tools): cells of
 * cell_size metres holding 24-byte instances. Positions are in the component's space.
 *
 * Edits go cell by cell: an edit rebuilds the cells it touches and leaves the others' bytes alone, so the renderer
 * uploads those cells alone (get_cell_hash tells it which changed).
 */
class ENGINE_EXPORT foliage_store
{
public:
    using sptr = std::shared_ptr<foliage_store>;

    /// The side of a cell, in metres, when a store is made.
    static constexpr float DEFAULT_CELL_SIZE = 32.0f;

    auto get_cell_size() const -> float
    {
        return cell_size_;
    }
    /// Sets the cell size of an empty store; a store that holds plants keeps its own.
    void set_cell_size(float size);

    auto get_cells() const -> const std::vector<foliage_cell>&
    {
        return cells_;
    }
    /// How many plants the store holds.
    auto get_instance_count() const -> size_t;

    /// How many plants a Density Scale of @p density keeps (foliage_thinning_rank below it): every plant at 1, and at
    /// the density a thinned store was thinned to or above. Reads every plant below that.
    auto count_kept_instances(float density) const -> size_t;

    /// The largest scale of the plants the store holds, as every edit leaves it: how far a plant can reach past its
    /// cell. A thinned store keeps the one of the store it was thinned out of, so it reaches as that store does.
    auto get_max_scale() const -> float
    {
        return max_scale_;
    }

    /// The largest scale of the store this one was thinned out of (remove_thinned_out); 0 for a store never thinned.
    auto get_thinned_max_scale() const -> float
    {
        return thinned_max_scale_;
    }

    /// The density this store was thinned to (remove_thinned_out): it holds no plant whose rank is not below it. 1 for
    /// a store never thinned.
    auto get_thinned_density() const -> float
    {
        return thinned_density_;
    }

    /// The ids of the generated plants erased or moved by hand, in order: generating the rules again grows none of them,
    /// and leaves a moved one where it stands (replace_generated).
    auto get_erased_generated() const -> const std::vector<uint32_t>&
    {
        return erased_generated_;
    }
    /// Whether the generated plant @p id was erased or moved by hand.
    auto is_erased_generated(uint32_t id) const -> bool;
    /// Records the generated plants among @p plants (foliage_flag_generated) as erased or moved by hand; whether any
    /// was new.
    auto add_erased_generated(const std::vector<foliage_placement>& plants) -> bool;
    /// Sets the ids of the generated plants erased or moved by hand (an undo, a load, a restore).
    void set_erased_generated(std::vector<uint32_t> ids);

    /**
     * @brief Moves instance @p index of cell @p cell to @p placement's place, up axis, turn and scale (a scale held to
     * FOLIAGE_MIN_SCALE to FOLIAGE_MAX_SCALE); its id, type and flags stay, so it draws, thins and sways as before. A
     * generated plant is recorded as moved by hand (get_erased_generated). Nothing moves to a place or scale that is not
     * a finite number, to a place past about eight million cells from the origin, or to a height farther above or below
     * the other plants of the cell it lands in than FOLIAGE_MOVE_HEIGHT_CELLS cells' width (in its own cell, farther
     * out than it stands already). A move the store cannot tell from where the plant is (below its steps) changes
     * nothing.
     * @param changed Set to whether the store changed.
     * @return Where the plant stands now: its cell's index and its index there (where it stood, for a move that changed
     * nothing); none when the move was refused.
     */
    auto move(size_t cell, size_t index, const foliage_placement& placement, bool* changed = nullptr)
        -> hpp::optional<std::pair<size_t, size_t>>;

    /// Whether move takes a plant to @p placement: its place, up axis, turn and scale finite numbers, its scale above 0,
    /// and its place within about eight million cells of the origin.
    auto can_move_to(const foliage_placement& placement) const -> bool;

    /**
     * @brief Puts @p grown, the plants the rules grow now, in place of the generated plants the store holds
     * (foliage_flag_generated). The generated plants erased or moved by hand (get_erased_generated) stay as they are,
     * and none of @p grown comes in under their ids.
     * @return How many of @p grown came in.
     */
    auto replace_generated(const std::vector<foliage_placement>& grown) -> size_t;

    /// The grid places of the cells replace_generated(@p grown) changes: those holding a generated plant it takes out,
    /// and those the plants of @p grown it puts in land in.
    auto get_replaced_generated_cells(const std::vector<foliage_placement>& grown) const -> std::vector<std::pair<int32_t, int32_t>>;

    /// The fingerprint of what the last Generate grew (get_foliage_generated_key); 0 when none recorded one.
    auto get_generated_key() const -> uint64_t
    {
        return generated_key_;
    }
    /// Records the fingerprint of what a Generate grew; 0 forgets it.
    void set_generated_key(uint64_t key)
    {
        generated_key_ = key;
    }

    /// Where the terrain lay in the component when the last Generate grew the plants: terrain to component.
    auto get_generated_placement() const -> const math::mat4&
    {
        return generated_placement_;
    }
    /// Records where the terrain lay in the component when a Generate grew the plants.
    void set_generated_placement(const math::mat4& placement)
    {
        generated_placement_ = placement;
    }

    /// The id the next plant gets.
    auto get_next_id() const -> uint32_t
    {
        return next_id_;
    }

    /// Changes whenever any cell changes, to a number no store had before: a store given another's content by
    /// assignment takes that content's revision, so whoever synced the old content sees the change.
    auto get_revision() const -> uint64_t
    {
        return revision_;
    }

    /// The content hash of cell @p index: its place, box and instances. Computed once a change of the cell and kept
    /// (the store is used from one thread at a time).
    auto get_cell_hash(size_t index) const -> uint64_t;

    /// The cell at grid place (x, z); -1 when there is none.
    auto find_cell(int32_t x, int32_t z) const -> int;

    /// The grid place of the cell holding component-space @p position.
    auto get_cell_coords(const math::vec3& position) const -> std::pair<int32_t, int32_t>;

    /// Decodes instance @p instance of cell @p cell.
    auto decode(const foliage_cell& cell, const foliage_instance& instance) const -> foliage_placement;

    /// Every plant of cell @p index, decoded.
    auto decode_cell(size_t index) const -> std::vector<foliage_placement>;

    /**
     * @brief Adds @p placements, each to the cell under it (made when missing). Placements whose id is 0 get the
     * store's next ids, written back into @p placements. The plants already in a cell keep their bytes unless the
     * cell's box must grow to hold a new plant's height.
     * @return The indices of the cells it changed.
     */
    auto add(std::vector<foliage_placement>& placements) -> std::vector<size_t>;

    /**
     * @brief Removes the plants @p remove returns true for, looking only in the cells whose square meets the circle
     * of @p radius around component-space @p centre (x and z); a radius below 0 looks in every cell. The plants that
     * stay keep their bytes and their cell its box.
     * @param removed Takes the removed plants, when given.
     * @return The indices of the cells it changed.
     */
    auto remove(const math::vec3& centre,
                float radius,
                const std::function<bool(const foliage_placement&)>& remove,
                std::vector<foliage_placement>* removed = nullptr) -> std::vector<size_t>;

    /**
     * @brief Makes the cell at (x, z) hold @p placements alone, encoded across a box fitted to them; an empty list
     * removes the cell's plants (the cell stays, empty).
     * @return The cell's index.
     */
    auto set_cell(int32_t x, int32_t z, const std::vector<foliage_placement>& placements) -> size_t;

    /// Drops empty cells. Indices of later cells change: callers hold none across it.
    void remove_empty_cells();

    /// Drops the cell at (x, z) when it holds no plant: the last cell takes its index, the others keep theirs and their
    /// bytes. Callers hold no index across it.
    void remove_cell_if_empty(int32_t x, int32_t z);

    /**
     * @brief Removes the plants a Density Scale of @p density leaves out, those whose foliage_thinning_rank is not
     * below it, and the cells that leaves empty. The plants that stay keep their bytes and their cell its box, and the
     * store its largest scale (get_thinned_max_scale): it draws as the whole store draws at that density. A density
     * of 1 removes none.
     * @return How many plants it removed.
     */
    auto remove_thinned_out(float density) -> size_t;

    /// Raises the next id to at least @p id; ids of generated plants (FOLIAGE_GENERATED_ID_BIT) leave it.
    void reserve_id(uint32_t id);

    /// Rebuilds the lookup of cells by place and every cell's index in its instances, after a load.
    void rebuild_index();

    /// The cells as loaded or saved (meta/foliage/foliage_store.cpp).
    auto get_cells_for_serialization() -> std::vector<foliage_cell>&
    {
        cell_hashes_.clear();
        return cells_;
    }
    void set_next_id(uint32_t id)
    {
        next_id_ = id;
    }
    void set_loaded_cell_size(float size)
    {
        cell_size_ = size;
    }
    /// Sets what a loaded store was thinned out of and to, after rebuild_index: the largest scale of the whole store,
    /// which its own largest scale is at least, and the density.
    void set_loaded_thinning(float max_scale, float density);

private:
    auto get_or_add_cell(int32_t x, int32_t z) -> size_t;
    static auto make_key(int32_t x, int32_t z) -> uint64_t;
    /// Forgets the kept hash of cell @p index, which changed.
    void forget_hash(size_t index);
    /// Whether @p placement, in cell @p cell's box, encodes into the bytes instance @p index of it holds.
    auto is_stored_alike(size_t cell, size_t index, const foliage_placement& placement) const -> bool;
    /// The lowest and highest height of the plants of the cell at (x, z) but plant @p except; none without others.
    auto get_cell_height_range(int32_t x, int32_t z, uint32_t except) const -> hpp::optional<std::pair<float, float>>;
    /// Whether a plant with @p flags and @p id is one replace_generated takes out: generated, and not erased or moved
    /// by hand.
    auto is_replaced_generated(uint16_t flags, uint32_t id) const -> bool;
    /// Sets the largest scale from the cells' (and the one a thinned store was thinned out of), and counts the cells
    /// that hold it.
    void update_max_scale();
    /// Sets cell @p index's largest scale to @p scale, and the store's with it: the store's is worked out from every
    /// cell's again only once no cell holds it, so a run of edits reads the cells once at most.
    void set_cell_max_scale(size_t index, float scale);

    float cell_size_ = DEFAULT_CELL_SIZE;
    uint32_t next_id_ = 1;
    float max_scale_ = 0.0f;
    /// How many cells hold a plant at max_scale_.
    size_t max_scale_cells_ = 0;
    float thinned_max_scale_ = 0.0f;
    float thinned_density_ = 1.0f;
    /// Sorted, each id once.
    std::vector<uint32_t> erased_generated_;
    uint64_t generated_key_ = 0;
    math::mat4 generated_placement_{1.0f};
    /// Each cell's content hash once computed, 0 until then (get_cell_hash).
    mutable std::vector<uint64_t> cell_hashes_;
    uint64_t revision_ = 1;
    std::vector<foliage_cell> cells_;
    std::unordered_map<uint64_t, uint32_t> lookup_;
};

/// The 16-bit half float of @p value.
ENGINE_EXPORT auto foliage_pack_half(float value) -> uint16_t;
/// The float of half @p bits.
ENGINE_EXPORT auto foliage_unpack_half(uint16_t bits) -> float;
/// @p up (unit, its y not below 0) as two signed bytes of a hemi-octahedral vector.
ENGINE_EXPORT void foliage_pack_up(const math::vec3& up, int8_t out[2]);
/// The unit up axis of two signed bytes of a hemi-octahedral vector.
ENGINE_EXPORT auto foliage_unpack_up(const int8_t packed[2]) -> math::vec3;

/// The rotation of a plant: a turn of @p yaw radians about +Y, then +Y carried to @p up along the shortest arc
/// (foliage_instance.sh builds the same matrix).
ENGINE_EXPORT auto foliage_rotation(const math::vec3& up, float yaw) -> math::mat3;

/**
 * @brief The up axis and yaw of a plant turned by @p rotation: up is where it takes +Y (folded into the upper half),
 * yaw the turn left once +Y is carried back. foliage_rotation(up, yaw) gives @p rotation back for any rotation that
 * keeps +Y in the upper half.
 */
ENGINE_EXPORT void foliage_decompose_rotation(const math::quat& rotation, math::vec3& up, float& yaw);

/// A 32-bit mix of @p value with every input bit reaching every output bit (the "lowbias32" integer hash).
ENGINE_EXPORT auto foliage_hash32(uint32_t value) -> uint32_t;

/// @p key with @p size bytes at @p data mixed in (XXH3): the fingerprints of what foliage is drawn or grown from.
ENGINE_EXPORT auto foliage_mix_key(uint64_t key, const void* data, size_t size) -> uint64_t;

/// The top 24 bits of @p hash as a number in [0, 1).
inline auto foliage_hash_unit(uint32_t hash) -> float
{
    return float(hash >> 8u) / float(1u << 24u);
}

/**
 * @brief A plant's thinning rank, 0 to 1, from its id: a density of d keeps the plants whose rank is below d, so a
 * lower density keeps exactly a part of what a higher one keeps. A deploy's cooked stores hold the plants it keeps at
 * their profile's density: a change of the rank changes ex::get_format_version<foliage_store>() with it.
 */
ENGINE_EXPORT auto foliage_thinning_rank(uint32_t id) -> float;

/// A Density Scale as foliage applies it: clamped to 0 to 1, and 1 for a value that is not a finite number.
ENGINE_EXPORT auto foliage_resolve_density(float density) -> float;

/// A plant's random seed, from its id.
ENGINE_EXPORT auto foliage_instance_seed(uint32_t id) -> uint32_t;

/// Whether the square from @p low across @p size (x and z) meets the circle of @p radius around @p centre on x and z.
inline auto foliage_square_meets_circle(const math::vec2& low, const math::vec2& size, const math::vec3& centre, float radius) -> bool
{
    const float near_x = std::clamp(centre.x, low.x, low.x + size.x);
    const float near_z = std::clamp(centre.z, low.y, low.y + size.y);
    const float dx = near_x - centre.x;
    const float dz = near_z - centre.z;
    return dx * dx + dz * dz <= radius * radius;
}

} // namespace unravel
