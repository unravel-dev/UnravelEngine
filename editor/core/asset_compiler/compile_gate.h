#pragma once

#include <filesystem/filesystem.h>

#include <condition_variable>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>

namespace unravel::asset_compiler
{

/**
 * @brief Keeps the compiles of one compiled file from running at the same time.
 *
 * Every change of an asset's source or import settings asks for a compile, and a compile reads the settings when
 * it starts. Two compiles of one file that ran together would finish in either order, so one that started first,
 * with the older settings, could write its result over the newer one: a texture's first compile, as a color
 * texture, over its compile as the normal map a model import made of it meanwhile.
 *
 * Through the gate a request that arrives while the file compiles starts nothing. The compile that runs compiles
 * the file once more when it is done, so the last compile to finish always started after the last request.
 *
 * Files are told apart as fs::make_path_key compares their paths, so two spellings of one file share its place.
 */
class compile_gate
{
public:
    /**
     * @brief Calls `compile` to compile `output`, unless a compile of it runs: that one then calls its own
     * `compile` again once it is done, and this call returns at once. Any thread.
     * @return Whether this call compiled.
     */
    template<typename Compile>
    auto run(const std::string& output, Compile&& compile) -> bool
    {
        const auto file = fs::make_path_key(output);
        if(!enter(file))
        {
            return false;
        }
        compile_until_not_asked(file, compile);
        return true;
    }

    /**
     * @brief Calls `compile` to compile `output` on this thread. When a compile of it runs, this call waits for
     * that one to end, then compiles: when it returns, the last compile of the file began after this call did. For a
     * caller that reads the compiled file next, such as the save of a scene that is opened right after.
     *
     * A request that arrives while this call compiles makes it compile once more, as run does. The compile of
     * `output` must never wait for the calling thread, or the two wait for each other. Any thread.
     */
    template<typename Compile>
    void run_waiting(const std::string& output, Compile&& compile)
    {
        const auto file = fs::make_path_key(output);
        enter_waiting(file);
        compile_until_not_asked(file, compile);
    }

private:
    /// Compiles `file`, which the caller holds, until no request came for it during the last compile. A compile that
    /// ends by an exception lets go of the file, so the next request compiles it.
    template<typename Compile>
    void compile_until_not_asked(const std::string& file, Compile& compile)
    {
        try
        {
            do
            {
                compile();
            } while(is_asked_again(file));
        }
        catch(...)
        {
            leave(file);
            throw;
        }
    }

    /// Whether the caller compiles `file` now. When a compile of it runs, that compile is asked to run again.
    auto enter(const std::string& file) -> bool
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        const auto [entry, is_new] = compiling_.emplace(file, false);
        if(!is_new)
        {
            entry->second = true;
        }
        return is_new;
    }

    /// Takes `file` for the caller once no compile of it runs.
    void enter_waiting(const std::string& file)
    {
        std::unique_lock<std::mutex> lock(mutex_);
        released_.wait(lock,
                       [&]
                       {
                           return compiling_.find(file) == compiling_.end();
                       });
        compiling_.emplace(file, false);
    }

    /// Whether a request came for `file` since its compile started; that request is taken, and the caller
    /// compiles again. Without one the file is let go.
    auto is_asked_again(const std::string& file) -> bool
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        const auto entry = compiling_.find(file);
        if(entry == compiling_.end())
        {
            return false;
        }
        if(entry->second)
        {
            entry->second = false;
            return true;
        }
        compiling_.erase(entry);
        released_.notify_all();
        return false;
    }

    void leave(const std::string& file)
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        compiling_.erase(file);
        released_.notify_all();
    }

    std::mutex mutex_;
    /// Signalled when a file is let go, for the callers waiting to compile it.
    std::condition_variable released_;
    /// The files compiling now, each with whether it was asked for again since its compile started.
    std::unordered_map<std::string, bool> compiling_;
};

} // namespace unravel::asset_compiler
