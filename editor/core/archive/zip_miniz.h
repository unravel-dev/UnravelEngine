#pragma once

// The part of miniz that reads ZIP archives. bimg builds the same sources without that part and exports the rest, so
// the functions both builds hold get names of their own here: without them the editor does not link. A name miniz
// adds later shows up as a duplicate symbol at link time and joins this list.
#define MINIZ_NO_STDIO
#define MINIZ_NO_TIME
#define MINIZ_NO_DEFLATE_APIS
#define MINIZ_NO_ZLIB_APIS

#define miniz_def_alloc_func unravel_zip_miniz_def_alloc_func
#define miniz_def_free_func unravel_zip_miniz_def_free_func
#define miniz_def_realloc_func unravel_zip_miniz_def_realloc_func
#define mz_adler32 unravel_zip_mz_adler32
#define mz_crc32 unravel_zip_mz_crc32
#define mz_free unravel_zip_mz_free
#define mz_version unravel_zip_mz_version
#define tinfl_decompress unravel_zip_tinfl_decompress
#define tinfl_decompress_mem_to_callback unravel_zip_tinfl_decompress_mem_to_callback
#define tinfl_decompress_mem_to_heap unravel_zip_tinfl_decompress_mem_to_heap
#define tinfl_decompress_mem_to_mem unravel_zip_tinfl_decompress_mem_to_mem
#define tinfl_decompressor_alloc unravel_zip_tinfl_decompressor_alloc
#define tinfl_decompressor_free unravel_zip_tinfl_decompressor_free

#include <miniz/miniz.h>
