#pragma once

#include <context/context.hpp>
#include <editor/editing/scene_raycast.h>
#include <engine/assets/asset_handle.h>
#include <engine/frame_times.h>
#include <engine/foliage/foliage_query.h>
#include <engine/foliage/foliage_store.h>

#include <concurrency/concurrentqueue.h>
#include <entt/entity/registry.hpp>
#include <entt/entity/handle.hpp>
#include <hpp/uuid.hpp>
#include <math/math.h>

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace unravel
{

class camera_component;
class foliage_component;
struct foliage_type;

/// What a foliage brush does where it is dragged.
enum class foliage_brush_mode : uint8_t
{
    /// Places plants of the chosen types up to their density, keeping their spacing.
    paint,
    /// Removes plants: of the chosen types, or of every type.
    erase,
};

/// The most of each type's Density a paint brush paints to (foliage_brush_settings::density).
constexpr float FOLIAGE_BRUSH_MAX_DENSITY = 10.0f;

/// A foliage brush: what it does, how big it is and how densely it paints.
struct foliage_brush_settings
{
    foliage_brush_mode mode = foliage_brush_mode::paint;
    /// Metres.
    float radius = 8.0f;
    /// 0 to FOLIAGE_BRUSH_MAX_DENSITY: the share of each type's Density the brush paints to. Above 1 it also packs the
    /// plants closer than their Min Spacing, by the share's square root, so they fit.
    float density = 1.0f;
    /// The palette entries the brush paints with, and an erase of the chosen types removes.
    std::vector<uint16_t> types{0};
    /// An erase removes only the chosen types; otherwise every type.
    bool erase_chosen_only = false;
    /// The brush works the other way while held: a paint brush erases the chosen types.
    bool invert = false;
};

/// Whether the generated plants of a Foliage component are what its Generated rules grow now.
enum class foliage_generated_state : uint8_t
{
    /// Not known: no terrain or store, no Generate recorded what it grew, or a type still loads.
    unknown,
    /// The last Generate grew them from the rules, types and terrain as they are.
    current,
    /// The rules (all of them removed too), a type's placement settings, the terrain, where it lies or the generator
    /// changed since the last Generate.
    stale,
};

/// What a stroke puts back in its store besides the cells: the generated plants erased by hand, and the fingerprint
/// and placement of the last Generate.
struct foliage_store_record
{
    std::vector<uint32_t> erased_generated;
    uint64_t generated_key = 0;
    math::mat4 generated_placement{1.0f};

    /// @p store's record.
    static auto read(const foliage_store& store) -> foliage_store_record;
    /// Gives @p store this record.
    void apply(foliage_store& store) const;
    auto operator==(const foliage_store_record& other) const -> bool
    {
        return generated_key == other.generated_key && generated_placement == other.generated_placement &&
               erased_generated == other.erased_generated;
    }
    auto operator!=(const foliage_store_record& other) const -> bool
    {
        return !(*this == other);
    }
};

class scene;

/// The entity a background Generate grows for: its id in the scene that holds it.
struct foliage_generate_owner
{
    const scene* in = nullptr;
    hpp::uuid id{};

    auto operator==(const foliage_generate_owner& other) const -> bool
    {
        return in == other.in && id == other.id;
    }
};

/// How foliage_brush_service::generate_in_background went.
struct foliage_generate_result
{
    /// The plants grow on a worker thread: they go into the store a few frames later.
    bool is_growing = false;
    /// Without growing: the plants placed at once, for a component whose entity has no id or is in neither the open
    /// scene nor the prefab being edited.
    size_t placed = 0;
    /// Why it neither grows nor placed any, one or more sentences.
    std::string problem;
};

/// A plant a ray met: its id, and how far along the ray.
struct foliage_plant_hit
{
    uint32_t id = 0;
    float distance = 0.0f;
};

/// What a Foliage component holds.
struct foliage_component_stats
{
    size_t instances = 0;
    size_t cells = 0;
    size_t used_cells = 0;
    float cell_size = 0.0f;
    /// Instances by palette entry.
    std::vector<size_t> per_type;
    /// The generated plants erased by hand, which Generate leaves out.
    size_t erased_generated = 0;
    /// The GPU copy of the store: bytes, and cells uploaded since it was made.
    uint64_t gpu_bytes = 0;
    uint64_t uploaded_cells = 0;
};

/// The name the palette gives entry @p index of @p foliage: its type's file name, or "Type <index>" without one.
auto get_foliage_palette_name(const foliage_component& foliage, size_t index) -> std::string;

/// The mesh of the type at entry @p index of @p foliage's palette, at full detail; null while the type or its mesh has
/// not loaded.
auto get_foliage_palette_mesh(const foliage_component& foliage, size_t index) -> std::shared_ptr<mesh>;

/**
 * @class foliage_brush_service
 * @brief Paints, erases and converts the instances of Foliage components, in edit mode only. A component's instances
 * live in a store the first stroke makes in the project's data folder (Foliage/<entity id> Instances.finst).
 *
 * A stroke changes the store in memory cell by cell, so the renderer uploads only the cells it touched; the stroke's
 * end writes the store's file and takes one undo step holding the touched cells before and after. The MCP tools and
 * the Scene view's foliage tool call these same functions.
 */
class foliage_brush_service
{
public:
    auto init(rtti::context& ctx) -> bool;
    auto deinit(rtti::context& ctx) -> bool;

    /**
     * @brief Works @p brush at world @p point on the ground for one dab of a held stroke; the first call of a stroke
     * starts it. A paint dab places plants of the chosen types on the terrain under the brush up to their density.
     * @return How many plants it placed or removed; nothing while playing.
     */
    auto apply(rtti::context& ctx, entt::handle foliage, const foliage_brush_settings& brush, const math::vec3& point) -> size_t;

    /// Ends the stroke: writes the store and takes its undo step.
    void end_stroke(rtti::context& ctx);

    auto is_in_stroke() const -> bool
    {
        return in_stroke_;
    }

    /// A whole stroke at once: a dab at each of @p points, then its end. One undo step.
    auto stroke(rtti::context& ctx, entt::handle foliage, const foliage_brush_settings& brush, const std::vector<math::vec3>& points)
        -> size_t;

    /**
     * @brief Adds @p items (world space; their ids are given) to @p foliage's store as one undo step, making the
     * store when it has none.
     * @return How many it added; 0 with @p error set when the store cannot be made or written.
     */
    auto add_instances(rtti::context& ctx, entt::handle foliage, std::vector<foliage_world_instance>& items, std::string* error = nullptr)
        -> size_t;

    /// Removes the plants whose ids are @p ids from @p foliage's store as one undo step; how many it removed. Generated
    /// plants among them stay out when the rules generate again, as a brush's erase leaves them.
    auto erase_instances(rtti::context& ctx, entt::handle foliage, const std::vector<uint32_t>& ids) -> size_t;

    /**
     * @brief Generates @p foliage's Generated placement rules over its terrain (find_foliage_terrain) into its store, in
     * place of the plants they placed before (foliage_store::replace_generated); painted plants stay, the generated
     * plants erased by hand stay out whenever the rules grow them, and those moved by hand stay where they were put
     * (foliage_store::get_erased_generated), until restore_erased.
     * A rule's type missing from the palette is added to it. The palette and the plants are one undo step. Edit mode
     * only.
     * @return How many plants the rules placed; 0 with @p error set when there is no terrain or no store, when the
     * rules would place more than FOLIAGE_MAX_GENERATED_PLANTS, or while a background Generate of @p foliage runs.
     */
    auto generate(rtti::context& ctx, entt::handle foliage, std::string* error = nullptr) -> size_t;

    /// generate, with the generated plants erased or moved by hand grown again where the rules place them: one undo
    /// step.
    auto restore_erased(rtti::context& ctx, entt::handle foliage, std::string* error = nullptr) -> size_t;

    /**
     * @brief generate, or restore_erased with @p restores, with the plants grown on a worker thread: the editor keeps
     * drawing meanwhile, and the store, the palette and the undo step change on the main thread once they have grown,
     * when no stroke is open and the game does not play. They land only while the component, its rules, their types and
     * its terrain are as they were when it started. Refused while one runs for @p foliage. An entity without an id
     * or in neither the open scene nor the prefab being edited generates in the foreground.
     */
    auto generate_in_background(rtti::context& ctx, entt::handle foliage, bool restores) -> foliage_generate_result;

    /// Whether a background Generate of @p foliage runs.
    auto is_generating(entt::handle foliage) const -> bool;

    /// Whether an edit of single plants of @p foliage is open (begin_plant_edit): what move_plant moves plants within.
    auto is_editing_plants(entt::handle foliage) const -> bool
    {
        return in_stroke_ && stroke_edits_plants_ && foliage && foliage == stroke_entity_;
    }

    /**
     * @brief The plant of @p foliage that @p ray meets first, by the triangles of its type's mesh at full detail as it
     * stands at rest (without the wind's sway); none
     * when it meets none within ray.max_distance. Only the plants @p view draws count, as wide as it draws them: none of
     * an inactive entity or of one on a layer it does not draw, and not those its density thins, play hides, or its
     * distance and their size on its screen leave out (view_foliage_plant); its frustum aside, which a ray from its
     * camera through its image never leaves.
     */
    static auto pick_plant(rtti::context& ctx, entt::handle foliage, const scene_ray& ray, const camera_component& view)
        -> hpp::optional<foliage_plant_hit>;

    /// pick_plant no farther than the nearest model, terrain or plant of another Foliage component of @p scn the ray
    /// meets that @p view draws: the plant a click on the view means, not one behind a wall, a hill or another's tree.
    static auto pick_visible_plant(rtti::context& ctx, scene& scn, entt::handle foliage, scene_ray ray, const camera_component& view)
        -> hpp::optional<foliage_plant_hit>;

    /// The plant with id @p id of @p foliage, in world space; none when the store holds no such plant.
    auto find_plant(entt::handle foliage, uint32_t id) const -> hpp::optional<foliage_world_instance>;

    /// The world matrix plant @p id of @p foliage is drawn with in @p view: the component's world matrix times its
    /// placement, widened as its type's thinning draws it there (view_foliage_plant); none when the store holds no such
    /// plant.
    auto find_plant_matrix(rtti::context& ctx, entt::handle foliage, uint32_t id, const camera_component& view) const
        -> hpp::optional<math::mat4>;

    /// The flags (foliage_instance_flags) of plant @p id of @p foliage; 0 when the store holds no such plant.
    auto get_plant_flags(entt::handle foliage, uint32_t id) const -> uint16_t;

    /// Selects plant @p id of @p foliage: the Scene view outlines it and moves it with its gizmo. 0 lets go the plant
    /// selected in @p foliage, and none of another component.
    void select_plant(entt::handle foliage, uint32_t id);
    /// The id of the selected plant of @p foliage while its store holds that plant; 0 for none.
    auto get_selected_plant(entt::handle foliage) const -> uint32_t;
    /// Lets go the plant selected in @p foliage once its store no longer holds it (an undo, a stroke or a Generate took
    /// it away), or the component names no store or one that failed to load; kept while its store loads.
    void let_go_missing_plant(entt::handle foliage);
    /// Whether a plant of @p foliage is selected, whether or not its store can be read now.
    auto holds_plant_selection(entt::handle foliage) const -> bool
    {
        return foliage && foliage == selected_foliage_ && selected_plant_ != 0;
    }

    /// Starts an edit of single plants of @p foliage: one undo step, which end_stroke ends. Edit mode only.
    auto begin_plant_edit(rtti::context& ctx, entt::handle foliage, std::string* error = nullptr) -> bool;

    /**
     * @brief Puts plant @p id of @p foliage at @p item (world space: its place, up axis, turn and scale) within the edit
     * begin_plant_edit started (foliage_store::move): its id, type and flags stay. A generated plant is recorded as
     * moved by hand, and Generate leaves it where it now stands (foliage_store::replace_generated).
     * @return Whether it moved: false, with @p error, when the store holds no plant @p id, no edit of single plants of
     * @p foliage is open, or the store moves no plant to @p item (foliage_store::move).
     */
    auto move_plant(rtti::context& ctx,
                    entt::handle foliage,
                    uint32_t id,
                    const foliage_world_instance& item,
                    std::string* error = nullptr) -> bool;

    /// Why the last Generate of @p foliage placed nothing, one or more sentences; empty when it placed its plants or
    /// none ran.
    auto get_generate_problem(entt::handle foliage) const -> std::string;

    /**
     * @brief Whether @p foliage's generated plants are what its Generated rules grow now, by the fingerprint its last
     * Generate recorded in the store. With @p loads, the store and the rules' types load now (the audit, a deploy);
     * without, a store or type not loaded yet makes the answer unknown (an inspector drawn every frame).
     */
    static auto get_generated_state(entt::handle foliage, bool loads) -> foliage_generated_state;

    /**
     * @brief Converts the model entities among @p entities into instances of @p foliage (a Foliage component on its
     * entity), one type per mesh (found in the palette or made beside the mesh), and deletes them: one undo step. With
     * no @p foliage, the first Foliage component of the scene takes them, or a new "Foliage" entity.
     * @return The component's entity; empty with @p error set when nothing was converted.
     */
    auto convert_entities(rtti::context& ctx, entt::handle foliage, const std::vector<entt::handle>& entities, std::string* error = nullptr)
        -> entt::handle;

    /// The plants of @p foliage within @p radius metres of world @p centre (every plant for a radius below 0), in
    /// @p shape: the @p limit nearest, nearest first. Only the cells the radius reaches are read.
    static auto query(entt::handle foliage,
                      const math::vec3& centre,
                      float radius,
                      size_t limit,
                      foliage_query_shape shape = foliage_query_shape::sphere) -> std::vector<foliage_world_instance>;

    /// What @p foliage holds.
    static auto get_stats(rtti::context& ctx, entt::handle foliage) -> foliage_component_stats;

    /**
     * @brief The store @p handle names, as the brush last left it. Each write of a store's file is read back by the
     * watcher a moment later, and a read of an older write can land after a newer edit: a store whose content is one
     * the brush wrote before its last write takes the last write's content back. Content the brush never wrote (the
     * file changed outside the editor) is kept. Null while the store has not loaded.
     */
    auto resolve_store(const asset_handle<foliage_store>& handle) -> std::shared_ptr<foliage_store>;

    /// Writes the store @p handle names to its file, and remembers what it wrote (resolve_store).
    auto write_store(const asset_handle<foliage_store>& handle) -> bool;

    /// Puts back the newest content of every store whose file was read back stale since; once a frame.
    void check_reloads();

    /// The ground under world @p at (the nearest terrain's surface): its point and normal; false off every terrain.
    static auto find_ground(entt::registry& registry, const math::vec3& at, math::vec3& point, math::vec3& normal) -> bool;

    /// The key of the store the first stroke on @p foliage makes.
    static auto get_store_key(entt::handle foliage) -> std::string;

    /// The brush the Scene view's foliage tool uses.
    foliage_brush_settings settings;
    /// The Scene view's foliage tool is on: dragging over the ground paints or erases with the selected component.
    bool is_tool_active = false;

private:
    /// The store of @p foliage, made with its file when it has none and @p create is set; @p made says whether it was.
    auto get_store(rtti::context& ctx, entt::handle foliage, bool create, std::string* error, bool* made = nullptr)
        -> std::shared_ptr<foliage_store>;
    /// Starts a stroke on @p foliage, or carries on with it.
    auto begin(rtti::context& ctx, entt::handle foliage, std::string* error) -> std::shared_ptr<foliage_store>;
    /// Records the cells at @p cells before the stroke first changes them.
    void remember(const foliage_store& store, const std::vector<std::pair<int32_t, int32_t>>& cells);
    /// Records every remembered cell's state now.
    void record_after(const foliage_store& store);
    auto paint_dab(entt::handle foliage, foliage_store& store, const foliage_brush_settings& brush, const math::vec3& point) -> size_t;
    auto erase_dab(entt::handle foliage, foliage_store& store, const foliage_brush_settings& brush, const math::vec3& point, bool chosen_only)
        -> size_t;
    /// What a Generate grows from, and once grown, the plants it puts in the store (generate_job in the .cpp).
    struct generate_job;
    /// generate and restore_erased: @p restores grows the erased generated plants again.
    auto generate_rules(rtti::context& ctx, entt::handle foliage, bool restores, std::string* error) -> size_t;
    /// Checks and gathers what a Generate of @p foliage grows from; null with @p error set when it cannot run.
    auto prepare_generate(rtti::context& ctx, entt::handle foliage, bool restores, std::string* error)
        -> std::shared_ptr<generate_job>;
    /// Grows the plants of @p job, in its component's space: a pure function of what the job holds, so any thread
    /// runs it.
    static void grow_generate(generate_job& job, const std::atomic<bool>* cancel);
    /// Keeps @p problem as the last Generate's of @p foliage; an empty one forgets it.
    void remember_generate_problem(entt::handle foliage, const std::string& problem);
    /// Why the plants @p job grew must not land in @p foliage (is_same_generate_target); empty when they may.
    static auto get_landing_problem(entt::handle foliage, const generate_job& job) -> std::string;
    /// Whether @p foliage still has the store, the palette and the place the plants of @p job were grown for, and its
    /// rules, their types and its terrain still grow what they grew: a background Generate lands only then.
    static auto is_same_generate_target(entt::handle foliage, const generate_job& job) -> bool;
    /// Puts the plants @p job grew into the store of @p foliage, its component, as one undo step; how many it placed.
    auto apply_generate(rtti::context& ctx, entt::handle foliage, const generate_job& job, std::string* error) -> size_t;
    /// Puts in their stores the plants background Generates have grown, once no stroke is open.
    void on_frame_update(rtti::context& ctx, const frame_times& times);

    /// What the brush last wrote of a store: the object it edited, the content hash of that write, and the hashes of
    /// its earlier writes.
    struct written_store
    {
        asset_handle<foliage_store> handle;
        std::shared_ptr<foliage_store> live;
        uint64_t last_hash = 0;
        std::vector<uint64_t> earlier_hashes;
    };
    std::map<hpp::uuid, written_store> written_;

    struct cell_change
    {
        std::vector<foliage_placement> before;
        std::vector<foliage_placement> after;
    };
    std::map<std::pair<int32_t, int32_t>, cell_change> changes_;
    entt::handle stroke_entity_;
    asset_handle<foliage_store> stroke_store_;
    /// The store object the stroke edits; another object takes the stroke's cells as the stroke left them.
    std::shared_ptr<foliage_store> stroke_object_;
    /// Whether the stroke made its component's store: its undo step takes the store off the component again.
    bool stroke_made_store_ = false;
    /// Whether the stroke changed its component's palette, and the palette before it did: its undo step puts it back.
    bool stroke_changes_types_ = false;
    std::vector<asset_handle<foliage_type>> stroke_types_before_;
    /// The store's record before the stroke: its undo step puts it back.
    foliage_store_record stroke_record_before_;
    /// Whether the open stroke is an edit of single plants (begin_plant_edit), and the plants it moved (move_plant): at
    /// its end, the cells it touched are written again from the other plants as it found them (refit_moved_cells).
    bool stroke_edits_plants_ = false;
    std::set<uint32_t> stroke_moved_plants_;
    /// Writes each cell the stroke touched again from its plants as the stroke found them, the plants it moved where they
    /// stand now: a drag rounds the other plants' heights once, not every frame, and each cell's box fits its plants.
    void refit_moved_cells(foliage_store& store);
    bool in_stroke_ = false;
    std::shared_ptr<int> sentinel_ = std::make_shared<int>(0);
    /// The components whose background Generate runs.
    std::vector<foliage_generate_owner> generating_;
    /// Why each component's last Generate placed nothing, by entity id (nil without one); none once one placed.
    std::map<hpp::uuid, std::string> generate_problems_;
    /// The background Generates not back yet, held so the last reference to each one's terrain goes on the main thread.
    std::vector<std::shared_ptr<generate_job>> in_flight_;
    /// The background Generates whose plants have grown: shared with their jobs, which hand each one back here.
    std::shared_ptr<moodycamel::ConcurrentQueue<std::shared_ptr<generate_job>>> grown_ =
        std::make_shared<moodycamel::ConcurrentQueue<std::shared_ptr<generate_job>>>();
    /// Set as the editor closes: the Generates still growing stop.
    std::shared_ptr<std::atomic<bool>> cancel_ = std::make_shared<std::atomic<bool>>(false);
    /// The selected plant and its component's entity.
    entt::handle selected_foliage_;
    uint32_t selected_plant_ = 0;
    /// Where find_plant looked for a plant last, and where it found it (none when the store did not hold it): valid
    /// while the store keeps its revision, so a selected plant is not searched for again every frame.
    struct found_plant
    {
        const foliage_store* store = nullptr;
        uint64_t revision = 0;
        uint32_t id = 0;
        hpp::optional<std::pair<size_t, size_t>> place;
    };
    mutable found_plant found_;
    /// Where plant @p id lies in @p store (its cell and its place there); none when the store holds no such plant.
    auto locate_plant(const foliage_store& store, uint32_t id) const -> hpp::optional<std::pair<size_t, size_t>>;
    /// Plant @p id of @p foliage as its store holds it (component space); none when it holds no such plant.
    auto decode_plant(entt::handle foliage, uint32_t id) const -> hpp::optional<foliage_placement>;
    std::string stroke_name_;
    std::mt19937 random_{0x5eedu};
};

} // namespace unravel
