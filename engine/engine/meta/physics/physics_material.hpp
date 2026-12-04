#pragma once

#include <engine/physics/physics_material.h>

#include <reflection/reflection.h>
#include <serialization/serialization.h>

namespace unravel
{
SAVE_EXTERN(physics_material);
LOAD_EXTERN(physics_material);
REFLECT_EXTERN(physics_material);

void save_to_file(const std::string& absolute_path, const physics_material::sptr& obj);
void save_to_file_bin(const std::string& absolute_path, const physics_material::sptr& obj);
void load_from_file(const std::string& absolute_path, physics_material::sptr& obj);
/// Loads the compiled physics material at @p absolute_path into @p obj; false when there is no such file or it holds no
/// physics material that loads.
auto load_from_file_bin(const std::string& absolute_path, physics_material::sptr& obj) -> bool;

} // namespace unravel
