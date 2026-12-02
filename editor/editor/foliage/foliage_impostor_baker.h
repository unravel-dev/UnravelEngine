#pragma once

#include <context/context.hpp>
#include <engine/assets/asset_handle.h>
#include <engine/frame_times.h>
#include <engine/foliage/foliage_type.h>

#include <concurrency/concurrentqueue.h>
#include <hpp/optional.hpp>
#include <hpp/uuid.hpp>

#include <chrono>
#include <cstdint>
#include <deque>
#include <memory>
#include <map>
#include <string>
#include <vector>

namespace unravel
{

class asset_manager;

namespace rendering
{
class deferred;
struct impostor_bake_result;
} // namespace rendering

/**
 * @brief Fills the texels a bake left empty (coverage, the alpha of @p color, of 0) with their covered neighbours'
 * values, frame by frame, up to @p passes texels from the plant: the atlases' mips then average the plant's own colours
 * and normals at its outline instead of black. Coverage stays as it is. The three atlases are @p size x @p size RGBA8
 * of @p frames x @p frames frames.
 */
void dilate_foliage_impostor_atlases(std::vector<uint8_t>& color,
                                     std::vector<uint8_t>& normal,
                                     std::vector<uint8_t>& subsurface,
                                     uint32_t size,
                                     uint32_t frames,
                                     uint32_t passes);

/**
 * @class foliage_impostor_baker
 * @brief Bakes the impostors of Foliage Types in the editor: draws a queued type's mesh from every frame on the GPU
 * (rendering::deferred::bake_impostor), dilates the atlases on a worker, writes them as generated textures beside the
 * type (Color, Normal, Subsurface) and saves the type with their handles and the fingerprint of what they show. One
 * bake runs at a time; a type whose assets still load waits.
 *
 * In edit mode it also bakes again, by itself, the impostors of the types the open scene's Foliage components draw
 * that no longer show what their plants draw (a mesh imported again, a format change): their far plants would draw
 * meshes meanwhile. A bake is tried once for each fingerprint of what it would show, and after a while again when it
 * did not finish.
 */
class foliage_impostor_baker
{
public:
    foliage_impostor_baker();
    ~foliage_impostor_baker();

    auto init(rtti::context& ctx) -> bool;
    auto deinit(rtti::context& ctx) -> bool;

    /// Queues @p type for a bake, once.
    void request(const asset_handle<foliage_type>& type);

    /// Whether a bake runs or waits.
    auto is_busy() const -> bool;

    /// The keys of the types queued or baking, the running one first.
    auto get_pending() const -> std::vector<std::string>;

private:
    void on_frame_update(rtti::context& ctx, const frame_times& times);
    /// Queues the types of the open scene's Foliage components whose impostors are out of date, every
    /// FOLIAGE_STALE_IMPOSTOR_CHECK_SECONDS in edit mode.
    void request_stale_types(rtti::context& ctx);
    /// Queues @p type when its impostor is on, its mesh is loaded, its bake does not show what the mesh draws and no
    /// atlas of it was edited by hand (a bake keeps those): once for each fingerprint of what the bake would show, and
    /// again after FOLIAGE_STALE_IMPOSTOR_RETRY when that bake did not finish.
    void request_if_stale(asset_manager& am, const asset_handle<foliage_type>& type);
    /// Lets request_stale_types queue the type with uid @p uid again after FOLIAGE_STALE_IMPOSTOR_RETRY: its bake did
    /// not finish.
    void delay_stale_request(const hpp::uuid& uid);
    void on_frame_render(rtti::context& ctx, const frame_times& times);
    /// Starts the first queued type's bake when its assets are loaded and the GPU programs are built.
    void start_next(rtti::context& ctx);
    /// Writes the atlases of a finished bake and saves its type.
    void take_finished(rtti::context& ctx);

    /// A bake's atlases, dilated and encoded as PNG files, for the type that asked.
    struct finished_bake
    {
        asset_handle<foliage_type> type;
        uint64_t source = 0;
        std::vector<uint8_t> color_png;
        std::vector<uint8_t> normal_png;
        std::vector<uint8_t> subsurface_png;
        /// get_foliage_impostor_far_colour of the colour atlas.
        math::vec4 far_colour{0.0f};
        std::string error;
    };

    std::shared_ptr<int> sentinel_ = std::make_shared<int>(0);
    std::deque<asset_handle<foliage_type>> queue_;
    /// The bake whose GPU work or readback runs; empty when none does.
    asset_handle<foliage_type> running_;
    /// Whether the first queued type waits for its assets or programs, and since when.
    bool is_waiting_ = false;
    /// What request_stale_types queued for a type: the fingerprint its bake would show, and, after a bake that did not
    /// finish, when it may be queued again.
    struct stale_request
    {
        uint64_t source = 0;
        hpp::optional<std::chrono::steady_clock::time_point> retry_at;
    };
    /// When request_stale_types last looked, and what it queued, by type uid.
    std::chrono::steady_clock::time_point last_stale_check_{};
    std::map<hpp::uuid, stale_request> stale_requested_;
    std::chrono::steady_clock::time_point wait_start_{};
    /// The pipeline the bakes draw with, made at the first one.
    std::unique_ptr<rendering::deferred> pipeline_;
    /// Shared with running jobs, which may outlive the baker at shutdown.
    std::shared_ptr<moodycamel::ConcurrentQueue<finished_bake>> finished_ = std::make_shared<moodycamel::ConcurrentQueue<finished_bake>>();
};

} // namespace unravel
