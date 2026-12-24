# Texture import

Contracts of the texture compile and of how it reads a normal map. General compile rules: [SKILL.md](SKILL.md).

## Formats and sizes

- High quality BC textures compile to BC1 (RGB) and BC3 (RGBA), never BC7 (`select_bc_format`,
  `editor/core/asset_compiler/asset_compiler.cpp`): BC7 encodes too slowly for an import default. Changing that is the
  user's call.
- texturec rounds a compressed texture's size up to whole blocks, before and after the `--max` cap, and resamples the
  image to that size (no padding). A variant must keep the size of the texture it stands in for, since UI sprite
  rectangles are measured in texels: `select_astc_ldr_format` picks the most compressed ASTC block whose rounded size
  equals the unblocked size (`get_texturec_output_size`, `editor/core/asset_compiler/texture_target.cpp`), 4x4
  otherwise. A new block format or a texturec option that changes the size goes through the same check. BC's 4x4 blocks
  resample sizes that are not multiples of 4.
- A texture tagged sRGB compiles only to a format every renderer samples through an sRGB view (`has_srgb_view`,
  `select_srgb_format`): BC4/BC5 become BC1, EAC becomes ETC2, R8/RG8 become RGBA8. The engine loader drops the tag of a
  format without a view and samples it raw, which reads too light, and never fails the texture.
- Color Space Automatic stores a texture's values as they are, so one shown as a color looks pale. Whatever puts a
  texture into a material slot (the Inspector, the Material Graph window, an MCP tool) or a terrain layer's Albedo gives
  it sRGB through `asset_actions::use_srgb_for_new_color_textures` or `use_srgb_color_space`, when
  `asset_compiler::is_color_space_undecided` says nobody chose: a Color Space someone set is never changed. It writes a
  `.meta`, so it runs where an edit is committed, never in code that also runs on a trial copy (the MCP value writers),
  and an edit of the scene goes through `use_srgb_for_scene_texture`, which does nothing during play.
  Which slots are colors comes from the graph's links (`find_material_graph_color_textures`), never from a slot's name.
- Keep Alpha Coverage (`texture_importer_meta::keep_alpha_coverage`, texturec `--ref`) makes each mip keep the share of
  texels that pass the alpha test at Alpha Cutoff. A Foliage Type's save turns it on for the textures its materials clip
  by (`graph_material::get_coverage_textures`), and audit rule `texture.alpha_coverage` reports the others.
- bimg parses a KTX2 ETC2 RGB container as ETC1, which Vulkan and Direct3D cannot sample and which has no sRGB view. The
  engine loader maps ETC1 to ETC2 after every parse (`readEtc1AsEtc2`, `engine/core/graphics/utils/bgfx_utils.cpp`); a
  new load path through bimg does the same.

## Normal maps

- The shaders read a normal map with green pointing up the image (`NORMAL_MAP_Y_UP`,
  `engine_data/data/shaders/shaderlib.sh`): they negate the sampled Y before Z is rebuilt and add it along the mesh's
  bitangent, the same for BC5, ASTC and RGBA8. That needs a bitangent along growing v, down the image, on every mesh: a
  file's own tangents and the built-in shapes come out so, and the importer turns the bitangents assimp computes
  (`get_bitangent_side`, `mesh_import_geometry.cpp`). Check a change to either half on a rendered surface, with a model
  that has tangents and one that has none.
- A green-down (DirectX) source compiles with its Y turned over. The source's format does not decide which a file is:
  glTF files with green-down maps exist, and packs mix both.
- `texture_importer_meta::normal_y` is Auto, Up or Down. The texture compile resolves Auto every time it compiles a
  normal map (`load_normal_map_to_invert`, `asset_compiler.cpp`): a convention word in the file's name first (`_nor_gl`,
  `NormalDX`), else a test on the texels that answers unknown rather than guess
  (`editor/core/asset_compiler/normal_map_green.h`). A `.meta` saved with the `invert_normal_y` checkbox loads true as
  Down and false as Auto.
- A change to the test or its thresholds raises `NORMAL_Y_READING_VERSION` (`texture_target.cpp`), which compiles the
  normal maps on Auto again and no other texture. Check it on maps whose convention is known
  (`UNRAVEL_NORMAL_MAP_CORPUS`, suite "normal map green"). Maps baked for one object score about 0.1 with either sign,
  which is why `GREEN_MIN_SCORE` is higher.
- The texel test must read surface alone, and the padding a baker paints around the UV islands can outvote them. The
  mesh importer has the UVs: it marks a `normal_map_coverage` and, where the drawn texels read differently from the
  whole map, writes Up or Down into the `.meta` (`find_normal_y_to_record`), which the compile follows. A map that
  repeats over the model, or of which the vertices mark too little (`normal_map_coverage::is_usable`), is read whole.
- A map with detail that runs one way (planks, brushed metal, fabric) cannot tell its direction. It takes the one its
  model's other maps agree on (`find_common_normal_green`), and the import writes Down for it when that is green down; a
  flat map is left alone.
- An import writes only what the compile would not find, every other map stays on Auto, and a Normal Y someone chose is
  never changed.
- Audit rule `texture.normal_green_down` reads the compiled file, without a mesh, and reports a normal map that still
  reads green down: an Up or Down that states the wrong direction, or a map Auto could not tell.

## Verify

- `bimg::imageWritePng` with R8 data writes an RGBA header, a corrupt grayscale PNG: tests write their grayscale PNGs by
  hand.
- Tests read compiled formats through the engine's parse functions (`bgfx_utils.cpp`), so they see what the engine
  loads, not what bimg alone reports.
- Suites: "settings profiles" for texture formats per target, "normal map green" for the green direction test and the
  import that applies it.
