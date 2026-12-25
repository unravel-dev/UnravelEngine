#pragma once
#include <math/math.h>
#include <hpp/small_vector.hpp>
#include <engine/ecs/ecs.h>
#include <engine/input/action_map/key.hpp>
#include <engine/engine.h>
#include <dotnetpp/dotnetpp.h>
#include <dotnetpp/dotnet_managed.h>

namespace dotnetpp_backend
{
namespace managed_interface
{

struct vector2
{
	float x;
	float y;
};

struct vector3
{
	float x;
	float y;
	float z;
};

struct vector4
{
	float x;
	float y;
	float z;
	float w;
};

struct quaternion
{
	float x;
	float y;
	float z;
	float w;
};

struct color
{
	float r;
	float g;
	float b;
	float a;
};

struct bbox
{
	vector3 min{};
	vector3 max{};
};

/// Managed Range<float> and Range<uint>. The engine's range<T> has constructors, which make the
/// Windows x64 ABI return it through memory, while managed code expects an 8-byte struct in a
/// register: internal calls take and return these plain structs instead.
struct float_range
{
	float min{};
	float max{};
};

struct uint_range
{
	uint32_t min{};
	uint32_t max{};
};

struct raycast_hit
{
	entt::entity entity{};
	vector3 point{};
	vector3 normal{};
	float distance{};
	int part{-1};
};

struct ray
{
	vector3 origin{};
	vector3 direction{};
};

/// Managed NavHit: a point of a navigation mesh a query found.
struct nav_hit
{
	vector3 position{};
	vector3 normal{};
	float distance{};
	int32_t area{};
	uint32_t island{};
	uint64_t polygon{};
};

/// Managed NavPath's fields apart from its corners and reason, which are read after it.
struct nav_path_info
{
	int32_t status{};
	int32_t corner_count{};
	float length{};
	float cost{};
	int32_t polygons_explored{};
	int32_t has_reason{};
};

/// Managed NavLinkState: where a group member is in crossing a link.
struct nav_link_state
{
	int32_t phase{};
	int32_t traversal{};
	float progress{};
	float duration{};
	vector3 start{};
	vector3 end{};
};

/// Managed NavLinkAhead: the next link on an agent's way.
struct nav_link_ahead
{
	int32_t traversal{};
	vector3 start{};
	vector3 end{};
	float distance{};
	entt::entity link{};
};

struct manifold_point
{
	vector3 point{};
	vector3 normal{};
	float distance{};
	float impulse{};
	float speed{};
};

/// Managed ParticleEvent: something that happened to a particle (ps_soa::particle_event).
struct particle_event
{
	int32_t type{};
	vector3 position{};
	vector3 velocity{};
	vector3 normal{};
	vector3 surface_point{};
	color color{};
	float size{};
	/// The entity whose collider was touched; 0: none.
	entt::entity entity{};
};

} // namespace managed_interface
} // namespace dotnetpp_backend

// Converter specializations are implemented in script_interop.cpp inside
// dotnetpp_backend::managed_interface (alias of dotnetpp_backend:: or clr::).
namespace dotnetpp_backend::managed_interface
{
template<>
auto converter::convert(const math::vec2& v) -> dotnetpp_backend::managed_interface::vector2;
template<>
auto converter::convert(const dotnetpp_backend::managed_interface::vector2& v) -> math::vec2;
template<>
auto converter::convert(const math::vec3& v) -> dotnetpp_backend::managed_interface::vector3;
template<>
auto converter::convert(const dotnetpp_backend::managed_interface::vector3& v) -> math::vec3;
template<>
auto converter::convert(const math::vec4& v) -> dotnetpp_backend::managed_interface::vector4;
template<>
auto converter::convert(const dotnetpp_backend::managed_interface::vector4& v) -> math::vec4;
template<>
auto converter::convert(const math::quat& q) -> dotnetpp_backend::managed_interface::quaternion;
template<>
auto converter::convert(const dotnetpp_backend::managed_interface::quaternion& q) -> math::quat;
template<>
auto converter::convert(const math::color& v) -> dotnetpp_backend::managed_interface::color;
template<>
auto converter::convert(const dotnetpp_backend::managed_interface::color& v) -> math::color;
template<>
auto converter::convert(const math::bbox& v) -> dotnetpp_backend::managed_interface::bbox;
template<>
auto converter::convert(const dotnetpp_backend::managed_interface::bbox& v) -> math::bbox;
}

template <typename T, size_t StaticCapacity>
struct dotnet_converter<hpp::small_vector<T, StaticCapacity>>
{
	using native_type = hpp::small_vector<T, StaticCapacity>;
	using managed_type = dotnet::managed_ptr;

	static auto to_managed(const native_type& obj) -> managed_type
	{
		std::vector<T> vec(obj.begin(), obj.end());
		return dotnet_converter<std::vector<T>>::to_managed(vec);
	}

	static auto from_managed(const managed_type& obj) -> native_type
	{
		if(!obj)
		{
			return {};
		}
		auto vec = dotnet_converter<std::vector<T>>::from_managed(obj);
		return native_type(vec.begin(), vec.end());
	}
};

dotnet_register_converter_for_pod(math::vec2, dotnetpp_backend::managed_interface::vector2);
dotnet_register_converter_for_pod(math::vec3, dotnetpp_backend::managed_interface::vector3);
dotnet_register_converter_for_pod(math::vec4, dotnetpp_backend::managed_interface::vector4);
dotnet_register_converter_for_pod(math::quat, dotnetpp_backend::managed_interface::quaternion);
dotnet_register_converter_for_pod(math::color, dotnetpp_backend::managed_interface::color);
dotnet_register_converter_for_pod(math::bbox, dotnetpp_backend::managed_interface::bbox);

namespace unravel
{

/// The id C# knows @p entity by: Entity.Invalid (id 0) for none or a destroyed one.
inline auto to_script_entity(const entt::handle& entity) -> entt::entity
{
    return entity ? entity.entity() : entt::entity(0);
}

/// The entity of @p registry that C# knows by @p id; an empty handle for Entity.Invalid.
template<typename Registry>
auto from_script_entity(Registry& registry, entt::entity id) -> entt::basic_handle<Registry>
{
    return id == entt::entity(0) ? entt::basic_handle<Registry>{} : entt::basic_handle<Registry>(registry, id);
}

} // namespace unravel
