#pragma once

#include <engine/meta/ecs/components/all_components.h>

#include <tuple>
#include <utility>

namespace unravel
{

/// The components the Add Component menu and the MCP tools offer: the ones users may add, and in developer builds the
/// test component, which serves the engine's own checks.
#if defined(UNRAVEL_DEVELOPER_BUILD)
using offered_components =
    decltype(std::tuple_cat(std::declval<std::tuple<test_component>>(), std::declval<all_addable_components>()));
#else
using offered_components = all_addable_components;
#endif

} // namespace unravel
