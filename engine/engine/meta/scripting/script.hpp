#pragma once

#include <engine/scripting/script.h>

#include <reflection/reflection.h>
#include <serialization/serialization.h>

namespace unravel
{
SAVE_EXTERN(script);
LOAD_EXTERN(script);
REFLECT_EXTERN(script);

void save_to_file(const std::string& absolute_path, const script::sptr& obj);
void load_from_file(const std::string& absolute_path, script::sptr& obj);

REFLECT_EXTERN(plugin_library);

} // namespace unravel
