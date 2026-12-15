#include "user_file_queue.h"

#include <engine/engine.h>
#include <engine/events.h>
#include <engine/profiler/profiler.h>
#include <engine/threading/threader.h>

#include <concurrency/threading_mode.h>
#include <logging/logging.h>

#include <algorithm>
#include <cctype>
#include <exception>

namespace unravel
{
namespace
{
/// After the scripts' OnApplicationPause(true) (script_system connects at the default priority), so a write a script
/// starts there is among the jobs run before the app stops its frames.
constexpr int64_t USER_FILES_BACKGROUND_PRIORITY = -1000;

/// After the play's scripts ended: a write they start as play ends is asked for during the play.
constexpr int64_t USER_FILES_PLAY_END_PRIORITY = -1000;

/// Runs @p work, turning a throw into a failed outcome: a job never ends without one.
auto run_user_file_job(const user_file_queue::job& work) -> user_file_outcome
{
    try
    {
        return work();
    }
    catch(const std::exception& e)
    {
        return {user_file_state::failed, e.what()};
    }
    catch(...)
    {
        return {user_file_state::failed, "The file work failed."};
    }
}
} // namespace

auto make_reason_sentence(std::string reason) -> std::string
{
    const auto is_space = [](char c)
    {
        return std::isspace(static_cast<unsigned char>(c)) != 0;
    };
    while(!reason.empty() && is_space(reason.back()))
    {
        reason.pop_back();
    }
    const auto first = std::find_if_not(reason.begin(), reason.end(), is_space);
    reason.erase(reason.begin(), first);
    if(reason.empty())
    {
        return "The reason is unknown.";
    }
    reason.front() = static_cast<char>(std::toupper(static_cast<unsigned char>(reason.front())));
    const char last = reason.back();
    if(last != '.' && last != '!' && last != '?')
    {
        reason.push_back('.');
    }
    return reason;
}

auto user_file_queue::init(rtti::context& ctx) -> bool
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);
    auto& ev = ctx.get_cached<events>();
    ev.on_frame_update.connect(sentinel_, frame_update_priority::scene_systems, this, &user_file_queue::on_frame_update);
    ev.on_app_enter_background.connect(sentinel_,
                                       USER_FILES_BACKGROUND_PRIORITY,
                                       this,
                                       &user_file_queue::on_app_enter_background);
    ev.on_play_begin.connect(sentinel_, this, &user_file_queue::on_play_begin);
    ev.on_play_end.connect(sentinel_, USER_FILES_PLAY_END_PRIORITY, this, &user_file_queue::on_play_end);
    return true;
}

auto user_file_queue::deinit(rtti::context& /*ctx*/) -> bool
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);
    finish_all();
    ended_.clear();
    return true;
}

auto user_file_queue::push(std::string name, at_play_end when_play_ends, bool keeps_outcome, job work) -> uint32_t
{
    entry queued;
    queued.id = ++last_id_;
    queued.name = std::move(name);
    queued.when_play_ends = when_play_ends;
    queued.keeps_outcome = keeps_outcome;
    queued.work = std::move(work);
    queue_.push_back(std::move(queued));
    start_front();
    return last_id_;
}

auto user_file_queue::get_state(uint32_t id) const -> user_file_state
{
    if(id == 0 || id > last_id_ || is_forgotten(id))
    {
        return user_file_state::cancelled;
    }
    const auto it = std::find_if(queue_.begin(),
                                 queue_.end(),
                                 [id](const entry& queued)
                                 {
                                     return queued.id == id;
                                 });
    if(it != queue_.end())
    {
        if(it->is_cancelled)
        {
            return user_file_state::cancelled;
        }
        return it->future.valid() ? user_file_state::working : user_file_state::queued;
    }
    const auto ended = ended_.find(id);
    return ended != ended_.end() ? ended->second.state : user_file_state::cancelled;
}

auto user_file_queue::get_error(uint32_t id) const -> std::string
{
    if(is_forgotten(id))
    {
        return {};
    }
    const auto ended = ended_.find(id);
    return ended != ended_.end() ? ended->second.error : std::string{};
}

auto user_file_queue::is_ended(uint32_t id) const -> bool
{
    const auto state = get_state(id);
    return state != user_file_state::queued && state != user_file_state::working;
}

auto user_file_queue::is_idle() const -> bool
{
    return queue_.empty();
}

void user_file_queue::forget(uint32_t id)
{
    const auto it = std::find_if(queue_.begin(),
                                 queue_.end(),
                                 [id](const entry& queued)
                                 {
                                     return queued.id == id;
                                 });
    if(it != queue_.end())
    {
        // It still runs to its end, as a write must; its outcome is not kept.
        it->is_cancelled = true;
        return;
    }
    ended_.erase(id);
}

void user_file_queue::finish_all()
{
    while(!queue_.empty())
    {
        start_front();
        // In the single-threaded mode the wait runs the job here; with workers it waits for the one that took it.
        queue_.front().future.wait();
        take_front_if_ready();
    }
}

void user_file_queue::on_frame_update(rtti::context& /*ctx*/, const frame_times& /*times*/)
{
    if(queue_.empty())
    {
        return;
    }
    APP_SCOPE_PERF("Saves/Poll Files");
    while(take_front_if_ready())
    {
        start_front();
    }
}

void user_file_queue::on_app_enter_background(rtti::context& /*ctx*/)
{
    if(is_single_threaded() && !queue_.empty())
    {
        finish_all();
    }
}

void user_file_queue::on_play_begin(rtti::context& /*ctx*/)
{
    play_first_id_ = last_id_ + 1;
    is_playing_ = true;
}

void user_file_queue::on_play_end(rtti::context& /*ctx*/)
{
    if(!is_playing_)
    {
        return;
    }
    is_playing_ = false;
    for(auto it = queue_.begin(); it != queue_.end();)
    {
        const bool is_play_job = it->id >= play_first_id_;
        if(!is_play_job || it->when_play_ends == at_play_end::finish)
        {
            ++it;
            continue;
        }
        if(it->future.valid())
        {
            // Running: it ends on its own, and its outcome is dropped then.
            it->is_cancelled = true;
            ++it;
            continue;
        }
        it = queue_.erase(it);
    }
    ended_.erase(ended_.lower_bound(play_first_id_), ended_.end());
    if(play_first_id_ <= last_id_)
    {
        forgotten_.emplace_back(play_first_id_, last_id_);
    }
    play_first_id_ = last_id_ + 1;
    start_front();
}

void user_file_queue::start_front()
{
    if(queue_.empty() || queue_.front().future.valid())
    {
        return;
    }
    auto& front = queue_.front();
    auto& pool = *engine::context().get_cached<threader>().pool;
    front.future = pool.schedule(front.name,
                                 [work = front.work]()
                                 {
                                     return run_user_file_job(work);
                                 });
}

auto user_file_queue::take_front_if_ready() -> bool
{
    if(queue_.empty() || !queue_.front().future.valid() || !queue_.front().future.is_ready())
    {
        return false;
    }
    auto front = std::move(queue_.front());
    queue_.pop_front();
    end(front, front.future.get());
    return true;
}

void user_file_queue::end(entry& ended, user_file_outcome outcome)
{
    if(!ended.keeps_outcome || ended.is_cancelled || is_forgotten(ended.id))
    {
        // Nobody asks how it ended. A write or a delete that failed is logged, as it changed the files; a read that
        // failed after its caller stopped waiting changed nothing. The caller of a job whose outcome is kept reports
        // its own.
        if(outcome.state == user_file_state::failed && !outcome.error.empty() &&
           ended.when_play_ends == at_play_end::finish)
        {
            APPLOG_WARNING("{}", outcome.error);
        }
        return;
    }
    ended_[ended.id] = std::move(outcome);
}

auto user_file_queue::is_forgotten(uint32_t id) const -> bool
{
    return std::any_of(forgotten_.begin(),
                       forgotten_.end(),
                       [id](const auto& range)
                       {
                           return id >= range.first && id <= range.second;
                       });
}

} // namespace unravel
