cmake_minimum_required(VERSION 3.14)

# Recast (navmesh building), Detour (tiled navmesh and its queries) and the two path-following pieces of DetourCrowd
# the engine's crowd uses (dtPathCorridor, dtLocalBoundary), built as one library from the unmodified sources. The
# upstream build is not used: it adds its demo, tests and warnings-as-errors, and switches off RTTI and exceptions
# for everything after it.
set(RECAST_DIR ${CMAKE_CURRENT_SOURCE_DIR}/recastnavigation)

file(GLOB RECAST_SOURCES
    ${RECAST_DIR}/Recast/Source/*.cpp
    ${RECAST_DIR}/Detour/Source/*.cpp)
list(APPEND RECAST_SOURCES
    ${RECAST_DIR}/DetourCrowd/Source/DetourPathCorridor.cpp
    ${RECAST_DIR}/DetourCrowd/Source/DetourLocalBoundary.cpp)

add_library(recastnavigation STATIC ${RECAST_SOURCES})

target_include_directories(recastnavigation PUBLIC
    ${RECAST_DIR}/Recast/Include
    ${RECAST_DIR}/Detour/Include
    ${RECAST_DIR}/DetourCrowd/Include)

# DT_POLYREF64: 64-bit polygon references (16 salt, 28 tile and 20 polygon bits), so a world of 16 m tiles reaches
# kilometres from the origin. DT_VIRTUAL_QUERYFILTER: searches take the engine's filter (area masks, cost overlays).
# Both change Detour's types, so everything that includes Detour sees them. Asserts are on in Debug builds only, and
# go to the engine's handler (nav_world).
target_compile_definitions(recastnavigation PUBLIC
    DT_POLYREF64
    DT_VIRTUAL_QUERYFILTER
    $<$<NOT:$<CONFIG:Debug>>:RC_DISABLE_ASSERTS>)

set_target_properties(recastnavigation PROPERTIES
    CXX_STANDARD 17
    POSITION_INDEPENDENT_CODE ON
    OUTPUT_NAME unravel_recastnavigation
)
