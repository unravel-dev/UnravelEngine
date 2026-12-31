#ifndef GPU_COUNTS_SH_HEADER_GUARD
#define GPU_COUNTS_SH_HEADER_GUARD

/*
 * The words of what the GPU counts of its own draws in a camera's frame: GPU_COUNT_WORDS for each of its sources. MIRROR of
 * gpu_frame_counts.h (the suite "cluster meshes" compares them).
 */

/// The sources: what the camera drew from clusters, what the shadow maps did, and the plants culled on the GPU.
#define GPU_COUNT_SOURCE_CLUSTERS 0
#define GPU_COUNT_SOURCE_SHADOW_CLUSTERS 1
#define GPU_COUNT_SOURCE_PLANTS 2
#define GPU_COUNT_SOURCES 3

/// The clusters or plants drawn, their triangles, those that found no room, and how many times larger than asked for the
/// allowed error is where it is largest: a float, 0 where nothing raised it.
#define GPU_COUNT_DRAWN 0
#define GPU_COUNT_TRIANGLES 1
#define GPU_COUNT_LOST 2
#define GPU_COUNT_ERROR 3
#define GPU_COUNT_WORDS 4

#endif // GPU_COUNTS_SH_HEADER_GUARD
