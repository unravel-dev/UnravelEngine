file(GLOB_RECURSE libsrc *.h *.cpp *.hpp)

# Which libraries of its own folder an executable loads: the import tables of a Windows executable, ldd's
# listing elsewhere. Linked by the deploy library and by the tests, never by the game.
set(target_name binary_dependencies)

add_library(${target_name} STATIC ${libsrc})

target_include_directories(${target_name}
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/..
)
target_link_libraries(${target_name} PUBLIC engine PRIVATE subprocess)

set_target_properties(${target_name} PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED YES
    CXX_EXTENSIONS NO
    POSITION_INDEPENDENT_CODE ON
)
