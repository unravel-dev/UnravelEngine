# clusterlod.h from meshoptimizer's demo folder (https://github.com/zeux/meshoptimizer/blob/v1.3/demo/clusterlod.h): the
# loop that makes a hierarchy of triangle clusters with meshoptimizer's functions. bgfx's meshoptimizer does not bring
# it. One source file of the engine holds its implementation, after meshoptimizer.h.
add_library(clusterlod INTERFACE)
target_include_directories(clusterlod SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}")
