#pragma once

#include <dotnetpp/dotnetpp.h>
#include <math/gradient.h>

#include <algorithm>
#include <vector>

namespace unravel
{

/// The numbers one key of a script Gradient crosses as: its time, then its color's red, green, blue and alpha.
constexpr size_t SCRIPT_GRADIENT_KEY_VALUES = 5;

/// Whether @p type is the scripts' Gradient class (Gradient.cs): a member of it saves, loads and shows as a gradient.
inline auto is_script_gradient_type(const dotnet::type& type) -> bool
{
    return type.valid() && type.get_fullname() == "Gradient";
}

/**
 * @brief The keys of the script Gradient @p gradient as a color gradient, linear between its keys as a script
 * evaluates it. A null gradient gives one without keys.
 */
inline auto read_script_gradient(const dotnet::object& gradient) -> math::gradient<math::color>
{
    math::gradient<math::color> result;
    if(!gradient.valid())
    {
        return result;
    }
    const auto method = gradient.get_type().get_method("internal_n2m_get_key_values", 0);
    const auto values = dotnet::make_method_invoker<std::vector<float>()>(method)(gradient);
    math::gradient<math::color>::points_t points;
    for(size_t at = 0; at + SCRIPT_GRADIENT_KEY_VALUES <= values.size(); at += SCRIPT_GRADIENT_KEY_VALUES)
    {
        points.push_back({values[at], math::color(values[at + 1], values[at + 2], values[at + 3], values[at + 4])});
    }
    std::sort(points.begin(), points.end());
    result.set_points_keeping_shape(points);
    return result;
}

/// A new script Gradient of the type @p type (the Gradient class) holding the keys of @p value.
inline auto make_script_gradient_object(const dotnet::type& type, const math::gradient<math::color>& value)
    -> dotnet::object
{
    std::vector<float> values;
    for(const auto& point : value.get_points())
    {
        const auto& color = point.element.value;
        values.insert(values.end(), {point.progress, color.r, color.g, color.b, color.a});
    }
    const auto method = type.get_method("internal_n2m_create", 1);
    return dotnet::make_method_invoker<dotnet::object(std::vector<float>)>(method)(values);
}

} // namespace unravel
