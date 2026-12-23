# Video Clips

How an `.mp4`, `.m4v` or `.mov` becomes a Video Clip, where its pictures lie, and what decodes them. Import:
`editor/core/asset_compiler/importers/video/`. Streams: `engine/engine/video/`. A bgfx pin move that touches its video
code: skill `unravel-build-verify` (dependencies.md).

## Import

- The container is read by l-smash (`mp4_reader.cpp`, the library bgfx builds for texturev). Compiles read through it at
  once, each with its own root: bgfx patch 0002 fills its lookup tables once and treats a sample entry as the kind its
  track's handler allocated. New shared state in l-smash needs the same care.
- l-smash skips a box by seeking, so its memory stream seeks past the end as a file does: after a refused seek it reads
  the box's bytes as boxes.
- A key picture has the sync flag and is independent by its own flags (`is_key_sample`): l-smash alone trusts a
  fragment's random access index over them.
- A track an edit list trims is cut to the edit (`cut_to_presentation`). It keeps the pictures a shown one refers to and
  the key picture before the edit's start, a group earlier when shown pictures come before that key in display order.
  Those are timed a microsecond outside [0, duration], which the clock never reaches, and `get_video_frame_count` counts
  only the shown ones. An edit list that repeats or retimes pictures is refused.
- The format (bit depth, chroma, coded size) comes from the stream's own headers, never from the container's boxes,
  which writers leave out or get wrong. `stream_headers.cpp` reads them with bgfx's mini_video parsers as bgfx's
  decoders do.
- Import refuses a header those parsers cannot read, and a monochrome or 4:4:0 stream. Another format no GPU decoder
  takes imports, for the browser, and the device check names it (`get_video_decode_problem`).

## Compiled files

- The compiled clip holds its description and picture table. Its data (the pictures back to back, or a browser build's
  source file) is the by-product `<compiled>.video` beside it (`get_video_data_file`), written first with
  `fs::write_file_atomically`. A load reads no pictures, and a stream reads them as it plays (`open_video_data`,
  `fs::readable_file`: a pack entry where it lies, or the file on disk opened shared, so a recompile can replace it).
- A clip whose data file is missing recompiles, and every place that moves or ships a compiled file carries it: the
  watcher's files beside (`get_compiled_files_beside`), `get_compiled_paths`, the profile caches' `keep_cache_file` and
  packs (stored raw, `pack_input::is_stored_raw`). A web build keeps it out of the pack, as a `media` data file the page
  holds as a Blob (`fs::get_host_file_name` names it).
- A web profile compiles each clip with the source file whole as its data and no pictures: the deploy's Cooking Video
  step (`editor/core/deploy/video_variants.h`).

## Decoding on the GPU

- bgfx opens the GPU's decoder only when `bgfx::Init::videoDecode` is set at start (`boot_config::video_decode`: on in
  the editor and in a deployed game that ships a Video Clip). D3D12, D3D11, Vulkan (with the driver's video extensions)
  and Metal decode; OpenGL does not. Ask `device_caps::can_decode_video(codec, bit_depth, chroma)`.
- `get_video_decode_problem` says why a device cannot play a clip, the coded size against the largest texture included.
  bgfx refuses the rest at create (H.264 profiles other than Baseline, Main and High, H.265 range extension tools), and
  the stream's error says so.
- VP9 has no parameter sets: its decoder starts from the first picture, read from the data file
  (`write_video_decoder_init`).
- On D3D12 every entry of DecodeFrame's reference list names a picture (bgfx patch 0006): NVIDIA's AV1 decoder reads an
  entry the picture does not name for a frame with intra block copy, and an empty one loses the device.
- The decoder shows the newest picture at or before the clock, and the clock stops at the duration. While it catches up
  after a restart or a seek into a group of pictures, it still shows pictures before 0 when more of them come before the
  first shown one than its reorder pool holds.
- bgfx re-blits a decoder's texture only when its picked picture changes and reports nothing back, so
  `video_stream::get_picture_version` changes when it may have (`video_picture_watch`, or a page's element copied one),
  and a paused player's Target gets no copy.
- The stream's texture is cleared when made: a new texture's memory is undefined on Vulkan.

## In the browser

- The page's video element (`video_element`) plays the clip's data file from the Blob the page assembled from its chunks
  (`Module.unravelMediaFiles`, by the path `get_video_page_file_name` gives).
- Each update copies its picture into an RGBA8 render-target texture, with `copyExternalImageToTexture` on WebGPU and
  `texSubImage2D` on WebGL 2, through the native texture bgfx patch 0005's `bgfx::getInternal` returns: zero until the
  frame that creates it has run.
- The element applies the file's edit list itself (Chromium cuts both ends as the importer does), and the page measures
  drift against the clip's duration, not the element's, which counts the whole file when its header was not rewritten
  with the edit.

## Verify

- Suites "video clip import" and "video playback". A change to what a compile writes bumps
  `ex::get_format_version<video_clip>()`.
