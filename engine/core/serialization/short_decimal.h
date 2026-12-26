#pragma once

#include <cmath>

namespace serialization
{

/**
 * @brief The number to write as text for a float: the decimal with the fewest places that reads back as that float, so
 *        0.2f is written as 0.2 and not with the digits of the double it converts to.
 *
 * @return The value itself when there is no such decimal: for floats very close to 0 and for what is not a number.
 */
inline auto get_short_decimal(float value) -> double
{
    // 1e22 is the largest power of ten a double holds exactly.
    for(double scale = 1.0; scale <= 1.0e22; scale *= 10.0)
    {
        const double candidate = std::round(value * scale) / scale;
        if(static_cast<float>(candidate) == value)
        {
            return candidate;
        }
    }
    return value;
}

} // namespace serialization
