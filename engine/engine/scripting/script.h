#pragma once
#include <engine/engine_export.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace unravel
{

struct script
{
    using sptr = std::shared_ptr<script>; ///< Shared pointer to a physics material.
    using wptr = std::weak_ptr<script>;   ///< Weak pointer to a physics material.
    using uptr = std::unique_ptr<script>; ///< Unique pointer to a physics material.

};

/// A library a project holds among its assets, .NET or native: its scripts use it. The asset is the file itself.
struct plugin_library
{
    using sptr = std::shared_ptr<plugin_library>;
    using wptr = std::weak_ptr<plugin_library>;
    using uptr = std::unique_ptr<plugin_library>;
};

struct script_library
{
    enum compilation_flags : uint32_t
    {
        optimized,
        debug,
    };
};

} // namespace unravel
