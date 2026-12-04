#pragma once

#include <engine/foliage/foliage_store.h>
#include <engine/foliage/foliage_type.h>

#include <reflection/reflection.h>
#include <serialization/serialization.h>

#include <string>

namespace unravel
{
SAVE_EXTERN(foliage_type);
LOAD_EXTERN(foliage_type);
REFLECT_EXTERN(foliage_collision);
REFLECT_EXTERN(foliage_interaction_mode);
REFLECT_EXTERN(foliage_type);

/// The .foliage source: a JSON document of the type.
void save_to_file(const std::string& absolute_path, const foliage_type::sptr& obj);
void save_to_file_bin(const std::string& absolute_path, const foliage_type::sptr& obj);
void load_from_file(const std::string& absolute_path, foliage_type::sptr& obj);
/// Loads the compiled Foliage Type at @p absolute_path into @p obj; false when there is no such file or it holds no
/// Foliage Type that loads.
auto load_from_file_bin(const std::string& absolute_path, foliage_type::sptr& obj) -> bool;

SAVE_EXTERN(foliage_instance);
LOAD_EXTERN(foliage_instance);
SAVE_EXTERN(foliage_cell);
LOAD_EXTERN(foliage_cell);
SAVE_EXTERN(foliage_store);
LOAD_EXTERN(foliage_store);

/// The .finst source and its compiled copy are both binary documents of the store: what the editor's tools write.
void save_to_file(const std::string& absolute_path, const foliage_store::sptr& obj);
void save_to_file_bin(const std::string& absolute_path, const foliage_store::sptr& obj);
/// Loads the store; false when there is no such file or it does not load (logged).
auto load_from_file(const std::string& absolute_path, foliage_store::sptr& obj) -> bool;
/// Loads the store; false when there is no such file or it does not load (logged).
auto load_from_file_bin(const std::string& absolute_path, foliage_store::sptr& obj) -> bool;

} // namespace unravel
