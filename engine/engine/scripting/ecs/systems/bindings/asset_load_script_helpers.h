#pragma once

#include <engine/assets/asset_load.h>

#include <cstdint>

namespace unravel
{

/// The strategy a script passed. The C# side checks the value; a number past the last strategy reads the file only.
inline auto to_asset_load_strategy(uint8_t value) -> asset_load_strategy
{
    return value <= uint8_t(asset_load_strategy::all) ? asset_load_strategy(value) : asset_load_strategy::file;
}

} // namespace unravel
