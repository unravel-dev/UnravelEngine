#pragma once

#include "package_manifest.h"

#include <serialization/serialization.h>

namespace unravel::packages
{

SAVE_EXTERN(package_dependency);
LOAD_EXTERN(package_dependency);

/// Saves a field only when it holds something: a folder's package.json then lists what its author set.
template<typename Archive, typename T>
void save_if_set(Archive& ar, const char* name, const T& value)
{
    if(!value.empty())
    {
        try_save(ar, ser20::make_nvp(name, value));
    }
}

/// Saves a flag only when it is on.
template<typename Archive>
void save_if_set(Archive& ar, const char* name, bool value)
{
    if(value)
    {
        try_save(ar, ser20::make_nvp(name, value));
    }
}

} // namespace unravel::packages
