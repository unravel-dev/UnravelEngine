#pragma once

// This file is not named uuid.h: engine/core is on the include path, so it would stand in for the system's
// <uuid/uuid.h>, which macOS's own headers include.

#include <hpp/uuid.hpp>

namespace unravel
{

auto generate_uuid() -> hpp::uuid;
auto generate_uuid(const std::string& key) -> hpp::uuid;

}
