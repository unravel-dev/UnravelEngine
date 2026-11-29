#include "foliage_component.h"

#include <algorithm>
#include <cmath>

namespace unravel
{

void foliage_component::set_types(const std::vector<asset_handle<foliage_type>>& types)
{
    types_ = types;
}

void foliage_component::set_store(const asset_handle<foliage_store>& store)
{
    store_ = store;
}

void foliage_component::set_density_scale(float scale)
{
    density_scale_ = std::isfinite(scale) ? std::clamp(scale, 0.0f, 1.0f) : 1.0f;
}

void foliage_component::set_distance_scale(float scale)
{
    distance_scale_ = std::isfinite(scale) ? std::clamp(scale, 0.01f, 100.0f) : 1.0f;
}

void foliage_component::hide_instance(uint32_t id)
{
    if(hidden_.insert(id).second)
    {
        ++overlay_revision_;
    }
}

void foliage_component::show_instance(uint32_t id)
{
    if(hidden_.erase(id) != 0)
    {
        ++overlay_revision_;
    }
}

} // namespace unravel
