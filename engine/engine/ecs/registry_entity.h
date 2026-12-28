#pragma once

#include <base/hash.hpp>
#include <entt/entity/entity.hpp>
#include <entt/entity/fwd.hpp>

#include <cstddef>
#include <functional>

namespace unravel
{

/// An entity of one registry, a key for what is kept of it across scenes. The entity carries its version, so a recycled id
/// is another one.
struct registry_entity
{
    const entt::registry* registry = nullptr;
    entt::entity entity = entt::null;

    auto operator==(const registry_entity& other) const -> bool
    {
        return registry == other.registry && entity == other.entity;
    }
};

struct registry_entity_hash
{
    auto operator()(const registry_entity& key) const noexcept -> std::size_t
    {
        std::size_t hash = std::hash<const void*>{}(key.registry);
        utils::hash_combine(hash, entt::to_integral(key.entity));
        return hash;
    }
};

} // namespace unravel
