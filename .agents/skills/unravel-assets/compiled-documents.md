# Compiled binary documents

The format of compiled assets, scenes and prefabs, and the rules for a type's SAVE and LOAD in it. Code:
`engine/core/serialization/binary_archive.h`. Suites: "compiled documents", "binary archive".

- A compiled asset is a binary document read by name like JSON: a field goes anywhere in SAVE and LOAD, and an absent
  one keeps its value.
- `save_to_file_bin` writes through `serialization::write_binary`, which returns false when the `try_save` its lambda
  returns failed. Write the file in binary mode.
- `load_from_file_bin` takes the file whole with `fs::read_readable_file` (a deployed game's packed file in place, not
  copied) and reads it with `serialization::read_binary`. That refuses a file that is no binary document, an older
  compile, quietly, so its caller treats it as not current, and a broken one with a warning. Neither throws.
- A check that needs a large file's first fields reads only its start (`serialization::read_binary_head`).
- Scenes and prefabs compile from their JSON source (`write_binary_document_file`,
  `serialization::json_to_binary_document`). A buffer of either format loads through `serialization::read_document`.
- What only a compiled file keeps (a graph material's binding and shader hash) is saved by the binary archive
  (`ser20::oarchive_binary_t`); its load reads it when present.
- Dense lists of one shape (triangles, bone weights, animation keys) are saved as `serialization::packed(list)`
  (`engine/core/serialization/types/packed.hpp`): rows of bare values in a binary document, an ordinary array in JSON.
  Rows are read back by the code that wrote them:
  - The element's LOAD reads every value its SAVE wrote, an element saves at least one byte, and a change to it bumps
    the asset's format version.
  - A value that fails, or elements that read less or more than was saved, fail the whole list, which keeps what it
    held.
  - No prefab override reaches inside the list: never use it for component data.
- Vectors, quaternions and colors are one packed value in a binary document and an object of named numbers in JSON
  (`engine/core/serialization/packed_value.h`). Their serializers go through `serialization::serialize_components`, and
  a new type of that shape specializes `ser20::is_packed_value` beside its serializer. A filtered load still takes one
  component by its name (`position/x`), and a document converted from JSON keeps the object form, which loads too.
- An older build may open a project this one compiled. It recompiles every asset whose manifest names another format
  version, so a change to what a compiled file holds bumps `get_format_version`. The 32 zero bytes a document starts
  with make an older build that reads one without a manifest (a graph material's shader files) read empty sizes and
  compile again instead of allocating what the header says.
- JSON holds a float as its short decimal (`serialization::get_short_decimal`), older files with more digits: what that
  means for comparing and converting documents is in `document_paths.h` and `document_convert.h`.
- Source files stay the JSON every build writes: never change their text for the binary format.
