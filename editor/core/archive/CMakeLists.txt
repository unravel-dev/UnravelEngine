file(GLOB_RECURSE libsrc *.h *.cpp *.hpp)

# Reading ZIP archives, with the miniz sources bimg carries for its own use. Used by the sample catalog; linked by the
# editor and by the tests, never by the game.
set(target_name zip_archive)

# BIMG_DIR is the bimg checkout bgfx.cmake builds, fetched into the build tree unless it is set to one.
get_directory_property(bimg_dir DIRECTORY ${PROJECT_SOURCE_DIR}/deps/3rdparty/bgfx/bgfx DEFINITION BIMG_DIR)
set(miniz_include_dir ${bimg_dir}/3rdparty/tinyexr/deps)
if(NOT EXISTS ${miniz_include_dir}/miniz/miniz.c)
    message(FATAL_ERROR "The miniz sources are not in ${miniz_include_dir}.")
endif()

add_library(${target_name} STATIC ${libsrc})

target_include_directories(${target_name}
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/..
)
target_include_directories(${target_name} SYSTEM PRIVATE ${miniz_include_dir})
target_link_libraries(${target_name} PUBLIC engine)

set_target_properties(${target_name} PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED YES
    CXX_EXTENSIONS NO
    POSITION_INDEPENDENT_CODE ON
)
