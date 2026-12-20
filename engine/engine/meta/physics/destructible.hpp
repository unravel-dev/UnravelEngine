#pragma once

#include <engine/physics/destruction/destructible.h>

#include <reflection/reflection.h>
#include <serialization/serialization.h>

#include <string>

namespace unravel
{
REFLECT_EXTERN(fracture_pattern);
REFLECT_EXTERN(fracture_axis);
REFLECT_EXTERN(destructible_recipe);
SAVE_EXTERN(destructible_recipe);
LOAD_EXTERN(destructible_recipe);
SAVE_EXTERN(destructible_piece);
LOAD_EXTERN(destructible_piece);
SAVE_EXTERN(destructible_bond);
LOAD_EXTERN(destructible_bond);
SAVE_EXTERN(destructible_chunk);
LOAD_EXTERN(destructible_chunk);
SAVE_EXTERN(destructible_report);
LOAD_EXTERN(destructible_report);
SAVE_EXTERN(destructible);
LOAD_EXTERN(destructible);

/// The .destructible source: a JSON document of the recipe.
void save_to_file(const std::string& absolute_path, const destructible::sptr& obj);
/// The compiled destructible: the recipe with the pieces the compile cut.
void save_to_file_bin(const std::string& absolute_path, const destructible::sptr& obj);
/// Reads the recipe of the .destructible source at @p absolute_path into @p obj; false when it does not load.
auto load_from_file(const std::string& absolute_path, destructible::sptr& obj) -> bool;
/// Loads the compiled destructible at @p absolute_path into @p obj; false when there is no such file or it holds no
/// destructible that loads.
auto load_from_file_bin(const std::string& absolute_path, destructible::sptr& obj) -> bool;

} // namespace unravel
