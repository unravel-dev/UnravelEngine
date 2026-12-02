#pragma once
#include <engine/engine_export.h>

#include <engine/foliage/foliage_culling.h>
#include <engine/foliage/foliage_placement_rule.h>
#include <engine/foliage/foliage_store.h>

#include <math/math.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <utility>
#include <vector>

namespace tpp
{
class thread_pool;
}

namespace unravel
{

class terrain_data;

/// The layer of a scatter source that grows on every layer.
constexpr uint32_t FOLIAGE_ANY_LAYER = 0xffffffffu;
/// Metres a side of the cells Generate scatters a component's Generated rules by: their point sequences start there,
/// so the same rules over the same terrain place the same plants.
constexpr float FOLIAGE_RULE_CELL_SIZE = 32.0f;
/// The most plants one Generate places.
constexpr double FOLIAGE_MAX_GENERATED_PLANTS = 2000000.0;
/// The generator's version: a change of what the same rules grow raises it, so get_foliage_generated_key tells the
/// plants an older generator grew from the ones it grows now.
constexpr uint32_t FOLIAGE_GENERATOR_VERSION = 1;
/// The most plants a component's Around Camera rules grow around one view's camera: past it they grow thinner, keeping
/// a part of their plants as a lower density scale does.
constexpr double FOLIAGE_MAX_RING_PLANTS = 1000000.0;
/// Metres an Around Camera rule reaches when its type has no Max Distance.
constexpr float FOLIAGE_DEFAULT_SCATTER_REACH = 60.0f;
/// The farthest an Around Camera rule reaches, metres, whatever its type's Max Distance and the scales say.
constexpr float FOLIAGE_MAX_SCATTER_REACH = 250.0f;

/// What the scatter generator needs of one placement rule, resolved from its type and the terrain's layers.
struct foliage_scatter_source
{
    /// The type index its plants get in the store they go to.
    uint16_t type = 0;
    /// foliage_instance_flags its plants get.
    uint16_t flags = 0;
    /// The terrain layer it grows on; FOLIAGE_ANY_LAYER for every layer.
    uint32_t layer = FOLIAGE_ANY_LAYER;
    /// Plants on a square metre of full cover.
    float density = 0.0f;
    /// The smallest and largest uniform scale of its plants (its type's Scale Range).
    math::vec2 scale_range{1.0f, 1.0f};
    /// Its plants turn to a random direction about their up axis (its type's Random Yaw).
    bool random_yaw = true;
    /// 0 grows straight up, 1 along the ground's normal.
    float align_to_normal = 0.0f;
    /// Metres sunk into the ground, at a scale of 1.
    float sink = 0.0f;
    /// Metres: the radius of its base at a scale of 1, which sinks it further on a slope (get_foliage_sink).
    float base_radius = 0.0f;
    /// The cosines of the steepest and of the flattest slope it grows on.
    float min_up = 0.0f;
    float max_up = 1.0f;
    /// The heights it grows between (terrain space).
    frange_t height{-FOLIAGE_RULE_HEIGHT_LIMIT, FOLIAGE_RULE_HEIGHT_LIMIT};
    /// Metres across its clusters (0: evenly) and the share of the ground they cover.
    float cluster_size = 0.0f;
    float cluster_cover = 1.0f;
    /// It grows where its clusters leave the ground bare.
    bool outside_clusters = false;
    /// Where its clusters lie: from its rule's seed alone, so rules with the same seed and cluster size share them.
    uint32_t cluster_salt = 0;
    /**
     * Where its points go: from its rule's type and seed (and its place among the rules with both alike), never from
     * its other settings. A denser rule keeps the points of a sparser one and adds more; a narrower layer, slope,
     * height or cluster keeps a part of them, so editing a rule never moves the plants it keeps.
     */
    uint32_t salt = 0;
    /// Metres from the camera it grows to (Around Camera): its type's Max Distance or FOLIAGE_DEFAULT_SCATTER_REACH.
    float reach = FOLIAGE_DEFAULT_SCATTER_REACH;
    /// How its type thins out around a view's camera (foliage_lod_table::get_thinning_share), seen for its largest
    /// plants: saturate(metres * thinning_scale - thinning_offset) of the way through, down to thinning_keep of the
    /// plants. A thinning_scale of 0 keeps every plant (Generate, a type that does not thin).
    float thinning_scale = 0.0f;
    float thinning_offset = 0.0f;
    float thinning_keep = 1.0f;
};

/**
 * @brief The highest thinning rank (foliage_thinning_rank) a plant of @p source grown @p distance metres from the
 * camera or farther may have and still show in a view: the share its type keeps of its largest plants there, and the
 * band above it they dither away in (FOLIAGE_THINNING_FADE). Above 1, every plant, for a source that does not thin or
 * a distance of 0.
 */
ENGINE_EXPORT auto get_foliage_scatter_thinning_limit(const foliage_scatter_source& source, float distance) -> float;

/// The metres from the camera within which none of @p sources thins: the nearest any of them starts; the largest float
/// when none thins.
ENGINE_EXPORT auto get_foliage_scatter_thinning_start(const std::vector<foliage_scatter_source>& sources) -> float;

/**
 * @brief Gives each of @p sources the thinning of its type (@p types, by its type index, prepared for the culling) as a
 * view of focal scale @p focal at distance scale @p distance_scale sees its largest plants, so a ring grows no plant
 * such a view leaves out. The progress through the thinning is (1 / size - 1 / thinning size) / (1 / cull size -
 * 1 / thinning size), a size being focal * radius * scale * distance scale / distance: the world scale of the plants'
 * radius and of their distances cancels, so a terrain's own distances read it.
 */
ENGINE_EXPORT void apply_foliage_scatter_thinning(std::vector<foliage_scatter_source>& sources,
                                                  const std::vector<foliage_select_type>& types,
                                                  float focal,
                                                  float distance_scale);

/// The loaded type a rule names, for its placement settings; null while it loads or when it names none.
using foliage_type_resolver = std::function<const foliage_type*(const asset_handle<foliage_type>&)>;

/**
 * @brief @p start with the types of @p rules of @p mode added at its end, each once (by uid), in the order the rules
 * name them: an Around Camera ring's palette (from an empty start), or a component's palette with its Generated rules'
 * types in it.
 */
ENGINE_EXPORT auto make_foliage_scatter_palette(const std::vector<foliage_placement_rule>& rules,
                                                foliage_placement_mode mode,
                                                std::vector<asset_handle<foliage_type>> start = {})
    -> std::vector<asset_handle<foliage_type>>;

/**
 * @brief The rules of @p rules in @p mode as the generator reads them: the ones whose type @p palette holds (its index
 * there), whose layer is one of the terrain's @p layer_count (or every layer) and whose density is above 0, with the
 * placement settings of their types as @p resolve finds them (a type not loaded places with the defaults).
 */
ENGINE_EXPORT auto make_foliage_scatter_sources(const std::vector<foliage_placement_rule>& rules,
                                                foliage_placement_mode mode,
                                                const foliage_type_resolver& resolve,
                                                const std::vector<asset_handle<foliage_type>>& palette,
                                                size_t layer_count) -> std::vector<foliage_scatter_source>;

/**
 * @brief The sources of @p rules' Around Camera rules as a foliage_scatter_ring reads them: their reaches scaled by
 * @p distance_scale and capped at FOLIAGE_MAX_SCATTER_REACH, sorted farthest first.
 */
ENGINE_EXPORT auto make_foliage_ring_sources(const std::vector<foliage_placement_rule>& rules,
                                             const foliage_type_resolver& resolve,
                                             const std::vector<asset_handle<foliage_type>>& palette,
                                             size_t layer_count,
                                             float distance_scale) -> std::vector<foliage_scatter_source>;

/// The share of @p terrain's ground @p layer covers, 0 to 1, read from its control map; 1 for FOLIAGE_ANY_LAYER.
ENGINE_EXPORT auto get_foliage_layer_cover(const terrain_data& terrain, uint32_t layer) -> double;

/// About how many plants @p sources place over all of @p terrain: their densities over the ground their layers cover.
ENGINE_EXPORT auto estimate_foliage_scatter_count(const terrain_data& terrain, const std::vector<foliage_scatter_source>& sources)
    -> double;

/// About how many plants ring @p sources grow around one camera on @p terrain: their densities over the disc of their
/// reaches, by the share of the ground their layers cover.
ENGINE_EXPORT auto estimate_foliage_ring_count(const terrain_data& terrain, const std::vector<foliage_scatter_source>& sources)
    -> double;

/**
 * @brief The plants the first @p source_count of @p sources grow in cell (@p x, @p z), @p cell_size metres a side in
 * @p terrain's space, at @p density_scale (0 to 1) of their densities. Each source puts its density's count of points
 * of a low-discrepancy sequence into the cell (evenly spread for any count, and a higher count keeps the lower one's
 * points), each nudged within its spacing, and keeps a point by the share its layer covers there, its clusters, its
 * slope and height ranges and the ground being there (no hole). A point's place, turn, scale and id come from the cell,
 * the source's salt and the point's number, so a cell made again holds the same plants, and a lower density scale
 * keeps exactly a part of them. Ids carry FOLIAGE_GENERATED_ID_BIT. A cell no nearer than @p distance metres to the
 * camera leaves out the plants of a thinning source that no view would draw there (get_foliage_scatter_thinning_limit):
 * made again for a nearer distance it holds exactly the plants it held and more.
 */
ENGINE_EXPORT auto generate_foliage_scatter_cell(const terrain_data& terrain,
                                                 const std::vector<foliage_scatter_source>& sources,
                                                 size_t source_count,
                                                 int32_t x,
                                                 int32_t z,
                                                 float cell_size,
                                                 float density_scale = 1.0f,
                                                 float distance = 0.0f) -> std::vector<foliage_placement>;

/**
 * @brief Makes the ids of @p plants (as the generator gives them, in its order) unique. A plant whose generator id no
 * other plant has keeps it; plants that share one each take a hash of it with their own place across the ground (x and
 * z, which their height and lean leave alone), and a hash that is taken is hashed again, in order, until it is free.
 * So no plant takes the id another plant had: an edit changes a plant's id only by growing a plant with its generator
 * id, or by taking away the one plant that shared it.
 */
ENGINE_EXPORT void resolve_foliage_generated_ids(std::vector<foliage_placement>& plants);

/**
 * @brief The fingerprint of what a Generate grows: @p sources (their rules and their types' placement settings), the
 * types they name (@p palette's uids at their indices) and the terrain's bake (@p terrain_key). A change of any of them,
 * or of the generator (FOLIAGE_GENERATOR_VERSION), changes it; never 0. Where the terrain lies in the component is
 * compared apart (is_same_foliage_placement): the same place computed another way can differ in its last bits.
 */
ENGINE_EXPORT auto get_foliage_generated_key(const std::vector<foliage_scatter_source>& sources,
                                             const std::vector<asset_handle<foliage_type>>& palette,
                                             uint64_t terrain_key) -> uint64_t;

/// Whether the terrain lies in a component as it did when its plants were generated: @p a and @p b, terrain to
/// component, agree to a millimetre of place (a millionth of the distance, far from the component's origin) and to a
/// ten-thousandth of turn and scale.
ENGINE_EXPORT auto is_same_foliage_placement(const math::mat4& a, const math::mat4& b) -> bool;

/**
 * @brief The plants @p sources grow over all of @p terrain (terrain space), cell by cell of FOLIAGE_RULE_CELL_SIZE
 * metres, with unique ids (resolve_foliage_generated_ids): the same sources give the same ids each time. @p cancel, when
 * given, is read once a row of cells: once set, it returns no plant.
 */
ENGINE_EXPORT auto generate_foliage_scatter(const terrain_data& terrain,
                                            const std::vector<foliage_scatter_source>& sources,
                                            const std::atomic<bool>* cancel = nullptr) -> std::vector<foliage_placement>;

/**
 * @class foliage_scatter_ring
 * @brief A Foliage component's Around Camera rules around one view's camera: a store whose cells are generated on the
 * thread pool as they come within reach of the camera and dropped as they fall out of it. Nothing waits: a cell shows
 * once its job is done.
 *
 * A cell is made with the sources that reach it (sorted farthest first), so short grass is not grown out to the reach
 * of shrubs; one the camera comes closer to is made again with more. Past the distance where a source thins out, a
 * cell grows only the plants a view still draws at its nearest point, in steps of THINNING_STEP metres: one the camera
 * comes a step closer to is made again with more. When the sources' settings or the terrain change,
 * the cells drawn stay until their new contents arrive, nearest first, and the jobs of the old ones skip their work;
 * reset() drops them at once (another palette). The store holds only the cells within reach, so it does not grow with
 * the distance travelled. Destroy a ring only once is_idle(): its jobs hand back the terrain they read, which then goes
 * on the thread that destroys the ring.
 */
class ENGINE_EXPORT foliage_scatter_ring
{
public:
    foliage_scatter_ring();
    ~foliage_scatter_ring();
    foliage_scatter_ring(const foliage_scatter_ring&) = delete;
    auto operator=(const foliage_scatter_ring&) -> foliage_scatter_ring& = delete;

    /**
     * @brief Brings the ring to the camera at @p eye (the terrain's space): takes the cells whose jobs are done, drops
     * the cells out of reach (with a margin, so a camera on a border does not flicker them), and queues at most
     * @p job_budget of the nearest cells on the terrain to make or make again on @p pool, taking them from the budget.
     * @p sources are sorted by reach, farthest first (make_foliage_ring_sources); @p key names them, @p terrain and
     * @p density_scale. Main thread.
     */
    void update(const std::shared_ptr<const terrain_data>& terrain,
                const std::shared_ptr<const std::vector<foliage_scatter_source>>& sources,
                uint64_t key,
                float density_scale,
                const math::vec3& eye,
                uint32_t& job_budget,
                tpp::thread_pool& pool);

    /// Drops every cell and forgets the jobs running: the next update makes the cells anew.
    void reset();

    /// The plants made so far.
    auto get_store() const -> const std::shared_ptr<foliage_store>&
    {
        return store_;
    }

    /// Cells whose jobs run for the current sources.
    auto get_pending_count() const -> size_t
    {
        return pending_.size();
    }

    /// The camera the ring last came to (terrain space).
    auto get_eye() const -> const math::vec3&
    {
        return eye_;
    }

    /// No job of the ring runs: it can be destroyed.
    auto is_idle() const -> bool;

    /// The side of a cell, in metres.
    static constexpr float CELL_SIZE = 8.0f;
    /// Cells one update queues at most.
    static constexpr uint32_t MAX_JOBS_PER_UPDATE = 24;
    /// Metres a thinning cell's distance steps by: it is made again as the camera comes a step closer.
    static constexpr float THINNING_STEP = 16.0f;

private:
    struct shared_jobs;
    /// What a cell was made, or is being made, from: the sources' key, how many of them reach it, and its thinning
    /// step (get_thinning_step).
    struct cell_state
    {
        uint64_t key = 0;
        uint32_t band = 0;
        uint32_t step = 0;
    };
    using cell_coords = std::pair<int32_t, int32_t>;
    /// A cell to make, its distance from the camera, the sources it is made with and its thinning step.
    struct wanted_cell
    {
        float distance = 0.0f;
        cell_coords coords;
        uint32_t band = 0;
        uint32_t step = 0;
    };

    /// The metres from the camera to cell (@p x, @p z): across the ground, and up or down to the terrain's heights.
    auto get_cell_distance(int32_t x, int32_t z) const -> float;
    /// The first sources whose reach (plus a cell of margin) covers @p distance metres.
    auto get_band(float distance) const -> uint32_t;
    /// The thinning step of a cell @p distance metres from the camera: 0 nearer than where a source starts thinning
    /// (every plant), then one more each THINNING_STEP metres past it, a cell of margin less (a plant reaches past its
    /// cell).
    auto get_thinning_step(float distance) const -> uint32_t;
    /// The distance a cell of thinning step @p step grows its plants for: the nearest of its step.
    auto get_thinning_distance(uint32_t step) const -> float;
    /// Stores the cells whose jobs are done for the current sources; whether any arrived.
    auto take_made_cells() -> bool;
    /// Drops the cells farther than @p reach; every cell with a negative @p reach.
    void drop_far_cells(float reach);
    /// Queues the nearest cells on the terrain within reach that lack plants of the current sources, @p job_budget at
    /// most; whether cells are left to queue.
    auto queue_near_cells(uint32_t& job_budget, tpp::thread_pool& pool) -> bool;

    std::shared_ptr<foliage_store> store_;
    std::shared_ptr<const terrain_data> terrain_;
    std::shared_ptr<const std::vector<foliage_scatter_source>> sources_;
    uint64_t key_ = 0;
    float density_scale_ = 1.0f;
    /// get_foliage_scatter_thinning_start of the current sources.
    float thinning_start_ = std::numeric_limits<float>::max();
    math::vec3 eye_{0.0f};
    std::map<cell_coords, cell_state> made_;
    std::map<cell_coords, cell_state> pending_;
    /// The cells the last scan wanted, kept for its capacity.
    std::vector<wanted_cell> wanted_;
    /// The camera at the last scan, and whether the next update scans again (cells arrived, cells left to queue, the
    /// camera moved half a cell or the sources changed).
    math::vec3 scanned_eye_{std::numeric_limits<float>::max()};
    bool needs_scan_ = true;
    /// Shared with the jobs, which may finish after the ring stopped waiting for them.
    std::shared_ptr<shared_jobs> jobs_;
};

} // namespace unravel
