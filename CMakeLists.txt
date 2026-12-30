cmake_minimum_required(VERSION 3.16)

project (Unravel)

# ————————————————————————
# Gather detailed host info
# ————————————————————————
# OS name (e.g. "Windows")
cmake_host_system_information(RESULT OS_NAME      QUERY OS_NAME)
# OS sub‐type / edition (e.g. "Professional")
cmake_host_system_information(RESULT OS_RELEASE   QUERY OS_RELEASE)
# OS build / version string
cmake_host_system_information(RESULT OS_VERSION   QUERY OS_VERSION)
# Host processor "platform" (duplicates CMAKE_HOST_SYSTEM_PROCESSOR,
# e.g. "AMD64" on 64-bit Windows, "x86_64" on Linux)
cmake_host_system_information(RESULT OS_PLATFORM  QUERY OS_PLATFORM)
# Whether the CPU is 64-bit (1=yes, 0=no)
cmake_host_system_information(RESULT IS_64BIT     QUERY IS_64BIT)

cmake_host_system_information(RESULT DISTRO_NAME  QUERY  DISTRIB_NAME)

cmake_host_system_information(RESULT DISTRO_VERSION QUERY  DISTRIB_VERSION_ID)

message(STATUS
  "Host system: ${OS_NAME} ${OS_RELEASE} "
  "(build ${OS_VERSION}), processor=${OS_PLATFORM}, 64-bit=${IS_64BIT}"
)


set(CMAKE_MODULE_PATH ${CMAKE_MODULE_PATH} "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
set(CMAKE_MODULE_PATH ${CMAKE_MODULE_PATH} "${CMAKE_CURRENT_SOURCE_DIR}/cmake/utility")
set(CMAKE_MODULE_PATH ${CMAKE_MODULE_PATH} "${CMAKE_CURRENT_SOURCE_DIR}/cmake/git")
set(CMAKE_MODULE_PATH ${CMAKE_MODULE_PATH} "${CMAKE_CURRENT_SOURCE_DIR}/cmake/sanitizers")


if(NOT CMAKE_RUNTIME_OUTPUT_DIRECTORY)
	set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR}/bin)
endif()
if(NOT CMAKE_LIBRARY_OUTPUT_DIRECTORY)
    set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR}/bin)
endif()
if(NOT CMAKE_ARCHIVE_OUTPUT_DIRECTORY)
	set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR}/lib)
endif()

message(STATUS "CMAKE_RUNTIME_OUTPUT_DIRECTORY=${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")
message(STATUS "CMAKE_ARCHIVE_OUTPUT_DIRECTORY=${CMAKE_ARCHIVE_OUTPUT_DIRECTORY}")
message(STATUS "CMAKE_LIBRARY_OUTPUT_DIRECTORY=${CMAKE_LIBRARY_OUTPUT_DIRECTORY}")

include(ECMEnableSanitizers)
include(GetGitRevisionDescription)

# Include the module for checking compiler flags
include(CheckCXXCompilerFlag)

# The engine version is what git describe prints: the last tag, the commits since it and the commit, then -dirty
# when tracked files differ from that commit. The player stamps carry it, so the editor refuses a player built from
# another state of the sources.
git_describe(GIT_VERSION --tags --abbrev=8 --dirty)
if(NOT GIT_VERSION MATCHES "^v[0-9]+\\.[0-9]+\\.[0-9]+")
    message(WARNING "The engine version could not be read: git describe --tags answered \"${GIT_VERSION}\". "
                    "The binaries, the player stamps and the package are named after that answer. Sources without "
                    "their git history have no version; a shallow clone gets its tags with "
                    "git fetch --tags --unshallow.")
endif()

#parse the version information into pieces.
string(REGEX REPLACE "^v([0-9]+)\\..*" "\\1" GIT_VERSION_MAJOR "${GIT_VERSION}")
string(REGEX REPLACE "^v[0-9]+\\.([0-9]+).*" "\\1" GIT_VERSION_MINOR "${GIT_VERSION}")
string(REGEX REPLACE "^v[0-9]+\\.[0-9]+\\.([0-9]+).*" "\\1" GIT_VERSION_PATCH "${GIT_VERSION}")
string(REGEX REPLACE "^v[0-9]+\\.[0-9]+\\.[0-9]+(.*)" "\\1" GIT_VERSION_SHA1 "${GIT_VERSION}")
string(REGEX REPLACE "-g[0-9a-f]+((-dirty)?)$" "\\1" GIT_VERSION_NO_SHA "${GIT_VERSION}")
set(VERSION_SHORT "${GIT_VERSION_MAJOR}.${GIT_VERSION_MINOR}.${GIT_VERSION_PATCH}${GIT_VERSION_SHA1}")
string(REGEX REPLACE "^v" "" VERSION_SHORT_NO_SHA "${GIT_VERSION_NO_SHA}")

# The platform part of a package's name (Windows-AMD64, Linux-x86_64-Ubuntu-24.04). CPack names the package with
# it, and the editor's update check finds its own build in a release's latest.json by it.
set(UNRAVEL_PACKAGE_PLATFORM "${CMAKE_SYSTEM_NAME}-${CMAKE_HOST_SYSTEM_PROCESSOR}")
if(DISTRO_NAME)
    string(APPEND UNRAVEL_PACKAGE_PLATFORM "-${DISTRO_NAME}")
endif()
if(DISTRO_VERSION)
    string(APPEND UNRAVEL_PACKAGE_PLATFORM "-${DISTRO_VERSION}")
endif()

message(STATUS "Version ${GIT_VERSION}")
message(STATUS "Version (no sha) ${VERSION_SHORT_NO_SHA}")
message(STATUS "CMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}")

option(BUILD_ENGINE_SHARED "Build as a shared library." ON)
option(BUILD_ENGINE_TESTS "Build the tests" OFF)
option(BUILD_ENGINE_WITH_CODE_STYLE_CHECKS "Build with code style checks." OFF)

set(BUILD_ENGINE_SHARED OFF CACHE BOOL "" FORCE)
if(BUILD_ENGINE_SHARED)
    set(BUILD_SHARED_LIBS ON CACHE BOOL "" FORCE)
else()
    set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
endif()

if(BUILD_ENGINE_WITH_CODE_STYLE_CHECKS)
	set(BUILD_WITH_CODE_STYLE_CHECKS ON)
endif()

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
#set(CMAKE_SUPPORT_WINDOWS_EXPORT_ALL_SYMBOLS ON)
if(MSVC)
    add_compile_options(/Zc:__cplusplus)
endif()

if(MSVC OR (CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND WIN32))
    add_definitions("-D_SILENCE_ALL_MS_EXT_DEPRECATION_WARNINGS")
    add_definitions("-D_CRT_SECURE_NO_WARNINGS")
endif()

# Add bigobj to allow larger object files
#set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} /OPT:REF")

if(MINGW)
    set (CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -Wl,--export-all-symbols" )
    set (CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -Wl,--export-all-symbols" )
   #add_compile_options("-Wl,--export-all-symbols")
endif()

# Function to check if a compiler flag is supported and add it if so
function(add_flag_if_supported flag)
  # Create a unique variable name for the flag
  string(REPLACE "-" "_" flag_var "${flag}")
  string(REPLACE "," "_" flag_var "${flag_var}")
  string(REGEX REPLACE "[^A-Za-z0-9_]" "_" flag_var "${flag_var}")
  set(flag_var "FLAG_SUPPORTED${flag_var}")

  # Check if the compiler supports the flag
  check_cxx_compiler_flag("${flag}" ${flag_var})
  if (${flag_var})
    # If supported, add the flag
    add_compile_options("${flag}")
    message(STATUS "Added compiler flag ${flag}")
  else()
    message(STATUS "Compiler does not support flag ${flag}")
  endif()
endfunction()

# Default thread stack reserve for executables that run bgfx. bgfx creates its render thread with
# the default stack size, which on Windows is the executable's reserve (1 MB unless set). The
# OpenGL backend copies each shader's GLSL source onto that stack twice while patching it, and the
# SPIRV-Cross output of the largest shaders is ~850 KB, so 1 MB overflows while creating them.
set(UNRAVEL_DEFAULT_THREAD_STACK_SIZE 8388608)
function(unravel_set_default_thread_stack target)
  if(NOT WIN32)
    return()
  endif()
  if(MINGW)
    target_link_options(${target} PRIVATE "LINKER:--stack,${UNRAVEL_DEFAULT_THREAD_STACK_SIZE}")
  else()
    target_link_options(${target} PRIVATE "LINKER:/STACK:${UNRAVEL_DEFAULT_THREAD_STACK_SIZE}")
  endif()
endfunction()

# The Windows settings of every executable the build ships, merged into its manifest by the linker. The process's
# code page is UTF-8, so a narrow path or command line holds any name: a game installed under a folder outside the
# system's code page finds its data, and a tool reads the path the editor passed it. Paths may also pass 260
# characters where the system allows them. The common controls are version 6, so the message boxes ospp shows are
# task dialogs, whose buttons fit their labels.
set(UNRAVEL_WINDOWS_MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/rc/UnravelEngine.manifest")
function(unravel_add_windows_manifest target)
  if(WIN32 AND NOT MINGW)
    target_sources(${target} PRIVATE "${UNRAVEL_WINDOWS_MANIFEST}")
  endif()
endfunction()

# The browser player is linked into the .NET runtime's wasm module (dotnet.native.wasm), so everything is compiled
# the way the runtime is: wasm exception handling and SIMD. The Emscripten that .NET ships has no clang-scan-deps,
# and the engine uses no C++ modules, so module scanning is off.
if(EMSCRIPTEN)
    add_compile_options(-fwasm-exceptions -sWASM_LEGACY_EXCEPTIONS=0 -msimd128)
    add_link_options(-fwasm-exceptions -sWASM_LEGACY_EXCEPTIONS=0)
    set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
endif()

# Static libraries that need the same library put it on a link line more than once, which linkers that read the
# line in order rely on. Apple's linker does not and warns about each one. Its versions before Xcode 15 know
# neither the warning nor this option.
if(APPLE)
    include(CheckLinkerFlag)
    check_linker_flag(CXX "LINKER:-no_warn_duplicate_libraries" UNRAVEL_LINKER_HAS_DUPLICATE_LIBRARIES_WARNING)
    if(UNRAVEL_LINKER_HAS_DUPLICATE_LIBRARIES_WARNING)
        add_link_options("LINKER:-no_warn_duplicate_libraries")
    endif()
endif()

# Set compiler flags based on the compiler and platform
if (MSVC)
  # For Microsoft Visual C++, use /bigobj
  add_flag_if_supported("/bigobj")
elseif (CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  # For GCC
  if (WIN32)
    # For MinGW or GCC on Windows, use -Wa,-mbig-obj
    add_flag_if_supported("-Wa,-mbig-obj")
  endif()
elseif (CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
  # For Clang
  if (WIN32)
    # For Clang on Windows, try /bigobj
    add_flag_if_supported("/bigobj")
  endif()
  if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    add_flag_if_supported("-fno-limit-debug-info")
  endif()
endif()

# Set the sanitizers you want to enable
#set(ECM_ENABLE_SANITIZERS "address")

# Call the function to enable sanitizers for the current compiler
#enable_sanitizers_for_compiler()


set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_SKIP TRUE)
include(InstallRequiredSystemLibraries)
# The module finds the VC++ runtime for cl.exe only, not for clang targeting the MSVC ABI.
if(NOT CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS AND WIN32 AND CMAKE_CXX_SIMULATE_ID STREQUAL "MSVC")
    include(msvc_runtime_libraries)
    unravel_find_msvc_runtime_libraries(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS)
endif()

if(MINGW)
    get_filename_component( Mingw_Path ${CMAKE_CXX_COMPILER} PATH )
    file(GLOB MINGW_SYSTEM_RUNTIME_LIBS "${Mingw_Path}/*.dll")
    set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS ${CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS} ${MINGW_SYSTEM_RUNTIME_LIBS})
endif()
message(STATUS ${CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS})

set(CMAKE_BUILD_RPATH_USE_ORIGIN TRUE)
#include(cmake/modules.cmake)

include(cmake/utility/target_ide_support.cmake)

if (MSVC)
    # Disable iterator debugging in Debug mode
    add_compile_definitions($<$<CONFIG:Debug>:_ITERATOR_DEBUG_LEVEL=1>)

endif()

set(UNRAVEL_UNITY_BUILD ON)

# A player-only build turns both off: it leaves out the editor, the test runner, the editor
# libraries they share and the asset tools, which a cross-compiled player cannot use.
option(UNRAVEL_BUILD_EDITOR "Build the editor." ON)
option(UNRAVEL_BUILD_TESTS "Build the test runner." ON)
if(UNRAVEL_BUILD_EDITOR OR UNRAVEL_BUILD_TESTS)
    set(UNRAVEL_BUILD_ASSET_TOOLS ON)
else()
    set(UNRAVEL_BUILD_ASSET_TOOLS OFF)
endif()

add_subdirectory(deps)
# shaderc's WGSL backend (tint) recurses deeply: with the 1 MB default its Debug build overflowed the stack on the
# largest compute shaders (gi/cs_gi_visualize_rc_stats.eshader).
if(TARGET shaderc)
  unravel_set_default_thread_stack(shaderc)
endif()
#add_subdirectory(version)
# The Windows API level of the engine's own targets (engine, editor, game, tests): Windows 10, which the
# code is written against. Left undefined, base/platform/config.hpp and bx/platform.h default to Windows 7
# when either comes before <windows.h>, so the API a source file saw depended on its include order.
if(WIN32)
    add_compile_definitions(WINVER=0x0A00 _WIN32_WINNT=0x0A00)
endif()
# base/platform/config.hpp, like bx/platform.h, requires MSVC's standard-conforming preprocessor. Files that
# never include bx (the logging library, for one) do not get bx's own /Zc:preprocessor.
if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    add_compile_options($<$<COMPILE_LANGUAGE:CXX>:/Zc:preprocessor>)
endif()
add_subdirectory(engine)
if(UNRAVEL_BUILD_ASSET_TOOLS)
    add_subdirectory(editor)
endif()
add_subdirectory(game)
if(UNRAVEL_BUILD_TESTS)
    add_subdirectory(tests)
endif()
# The player templates the editor's deploys package (cmake/android_player.cmake, cmake/web_player.cmake).
if(UNRAVEL_BUILD_EDITOR AND NOT ANDROID)
    option(UNRAVEL_PLAYERS_AFTER_EDITOR
           "Build the player templates after the editor, so their compiles do not compete with its for memory. Off: building a player template alone builds no editor."
           ON)
    include(cmake/android_player.cmake)
    include(cmake/web_player.cmake)
endif()


file(GLOB_RECURSE SOURCES ${PROJECT_SOURCE_DIR}/engine_data/data/shaders/* ${PROJECT_SOURCE_DIR}/engine_data/data/scripts/*)
add_custom_target(engine_data
                  ALL
                  COMMAND ${CMAKE_COMMAND} -E copy ${UNRAVEL_BGFX_DIR}/src/bgfx_shader.sh ${PROJECT_SOURCE_DIR}/engine_data/data/shaders
                  COMMAND ${CMAKE_COMMAND} -E copy ${UNRAVEL_BGFX_DIR}/src/bgfx_compute.sh ${PROJECT_SOURCE_DIR}/engine_data/data/shaders
                  COMMAND ${CMAKE_COMMAND} -E copy_directory ${PROJECT_SOURCE_DIR}/engine_data ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/data/engine

                  SOURCES ${SOURCES}
                  COMMENT "Copying engine data..."
                  VERBATIM
)



if(UNRAVEL_BUILD_EDITOR)
    file(GLOB_RECURSE SOURCES ${PROJECT_SOURCE_DIR}/editor_data/data/shaders/* )
    add_custom_target(editor_data
                      ALL
                      COMMAND ${CMAKE_COMMAND} -E copy_directory ${PROJECT_SOURCE_DIR}/editor_data ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/data/editor

                      SOURCES
                      ${SOURCES}
                      COMMENT "Copying editor data..."
                      VERBATIM
    )
endif()



if(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS)
    # Beside the binaries, where the desktop deploy's dependency scan finds them and ships them with
    # the player. copy_if_different leaves alone the copies a running editor has loaded. Multi-config
    # generators put the binaries in a folder per configuration, which may not exist yet: a copy of
    # several files needs its destination folder.
    get_property(is_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
    set(system_runtime_libs_dir "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")
    if(is_multi_config)
        set(system_runtime_libs_dir "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/$<CONFIG>")
    endif()
    add_custom_target(copy_system_runtime_libs ALL
        COMMAND ${CMAKE_COMMAND} -E make_directory "${system_runtime_libs_dir}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS} "${system_runtime_libs_dir}"
        COMMENT "Copying system runtime libs..."
        VERBATIM
    )
    add_dependencies(game copy_system_runtime_libs)
endif()


function(get_target_filename target outvar)
    set(outname "${target}")

    get_target_property(prop_outname "${target}" OUTPUT_NAME)
    if(NOT ("${prop_outname}" STREQUAL "prop_outname-NOTFOUND"))
        set(outname "${prop_outname}")
    endif()

    get_target_property(prop_cfg_outname "${target}" "${OUTPUT_NAME}_${CMAKE_BUILD_TYPE}")
    if(NOT ("${prop_cfg_outname}" STREQUAL "prop_cfg_outname-NOTFOUND"))
        set(outname "${prop_cfg_outname}")
    endif()

    get_target_property(prop_archive_outname "${target}" ARCHIVE_OUTPUT_NAME)
    get_target_property(prop_library_outname "${target}" LIBRARY_OUTPUT_NAME)
    get_target_property(prop_runtime_outname "${target}" RUNTIME_OUTPUT_NAME)
    get_target_property(prop_archive_cfg_outname "${target}" "${ARCHIVE_OUTPUT_NAME}_${CMAKE_BUILD_TYPE}")
    get_target_property(prop_library_cfg_outname "${target}" "${LIBRARY_OUTPUT_NAME}_${CMAKE_BUILD_TYPE}")
    get_target_property(prop_runtime_cfg_outname "${target}" "${RUNTIME_OUTPUT_NAME}_${CMAKE_BUILD_TYPE}")
    if(NOT ("${prop_archive_cfg_outname}" STREQUAL "prop_archive_cfg_outname-NOTFOUND"))
        set(prop_archive_outname "${prop_archive_cfg_outname}")
    endif()
    if(NOT ("${prop_library_cfg_outname}" STREQUAL "prop_library_cfg_outname-NOTFOUND"))
        set(prop_library_outname "${prop_library_cfg_outname}")
    endif()
    if(NOT ("${prop_runtime_cfg_outname}" STREQUAL "prop_runtime_cfg_outname-NOTFOUND"))
        set(prop_runtime_outname "${prop_runtime_cfg_outname}")
    endif()


    get_target_property(prop_type "${target}" TYPE)
    get_target_property(prop_is_framework "${target}" FRAMEWORK)
    if("${prop_is_framework}")
        set(filename "${outname}")
    elseif(prop_type STREQUAL "STATIC_LIBRARY")
        if(NOT ("${prop_archive_outname}" STREQUAL "prop_archive_outname-NOTFOUND"))
            set(outname "${prop_archive_outname}")
        endif()
        set(prefix "${CMAKE_STATIC_LIBRARY_PREFIX}")
        set(suffix "${CMAKE_STATIC_LIBRARY_SUFFIX}")
    elseif(prop_type STREQUAL "MODULE_LIBRARY")
        if(NOT ("${prop_library_outname}" STREQUAL "prop_library_outname-NOTFOUND"))
            set(outname "${prop_library_outname}")
        endif()
        set(prefix "${CMAKE_SHARED_MODULE_LIBRARY_PREFIX}")
        set(suffix "${CMAKE_SHARED_MODULE_LIBRARY_SUFFIX}")
    elseif(prop_type STREQUAL "SHARED_LIBRARY")
        if(WIN32)
            if(NOT ("${prop_runtime_outname}" STREQUAL "prop_runtime_outname-NOTFOUND"))
                set(outname "${prop_runtime_outname}")
            endif()
        else()
            if(NOT ("${prop_library_outname}" STREQUAL "prop_library_outname-NOTFOUND"))
                set(outname "${prop_library_outname}")
            endif()
        endif()
        set(prefix "${CMAKE_SHARED_LIBRARY_PREFIX}")
        set(suffix "${CMAKE_SHARED_LIBRARY_SUFFIX}")
    elseif(prop_type STREQUAL "EXECUTABLE")
        if(NOT ("${prop_runtime_outname}" STREQUAL "prop_runtime_outname-NOTFOUND"))
            set(outname "${prop_runtime_outname}")
        endif()
        set(prefix "${CMAKE_EXECUTABLE_PREFIX}")
        set(suffix "${CMAKE_EXECUTABLE_SUFFIX}")
    else()
        message(FATAL_ERROR "target \"${target}\" is not of type STATIC_LIBRARY, MODULE_LIBRARY, SHARED_LIBRARY, or EXECUTABLE.")
    endif()

    get_target_property(prop_prefix "${target}" PREFIX)
    if(NOT ("${prop_prefix}" STREQUAL "prop_prefix-NOTFOUND"))
        set(prefix "${prop_prefix}")
    endif()
    get_target_property(prop_suffix "${target}" PREFIX)
    if(NOT ("${prop_suffix}" STREQUAL "prop_suffix-NOTFOUND"))
        set(suffix "${prop_suffix}")
    endif()

    set("${outvar}" "${prefix}${outname}${suffix}" PARENT_SCOPE)
endfunction()

function (_get_all_cmake_targets out_var current_dir)
    get_property(targets DIRECTORY ${current_dir} PROPERTY BUILDSYSTEM_TARGETS)
    get_property(subdirs DIRECTORY ${current_dir} PROPERTY SUBDIRECTORIES)

    foreach(subdir ${subdirs})
        _get_all_cmake_targets(subdir_targets ${subdir})
        list(APPEND targets ${subdir_targets})
    endforeach()

    set(${out_var} ${targets} PARENT_SCOPE)
endfunction()

# Run at end of top-level CMakeLists
_get_all_cmake_targets(all_targets ${CMAKE_CURRENT_LIST_DIR})

# Collect all executable targets defined in your project.
#get_property(all_targets GLOBAL PROPERTY TARGETS)

# The executables a package ships: the editor, the player its desktop deploys copy, and the tools the editor
# compiles shaders and textures with. The others the build puts beside them stay out: the test runner, and the
# tools, samples and viewers of dependencies.
set(UNRAVEL_PACKAGED_EXECUTABLES editor game shaderc texturec)

set(exec_targets "")
set(unshipped_exec_files "")
foreach(target ${all_targets})
  get_target_property(target_type ${target} TYPE)
  if(NOT target_type STREQUAL "EXECUTABLE")
    continue()
  endif()
  # EXCLUDE_FROM_ALL executables (the gi_tests / animation_tests / ik_tests harnesses,
  # dependency samples) are not part of the default build, so they must not be packaged:
  # install(PROGRAMS $<TARGET_FILE:...>) fails CPack when the binary was never produced.
  # Remember the file names of every unshipped executable - the runtime tree install below
  # is a plain filesystem sweep that would otherwise pick up what sits next to the editor.
  get_target_property(exclude_from_all ${target} EXCLUDE_FROM_ALL)
  if(exclude_from_all OR NOT target IN_LIST UNRAVEL_PACKAGED_EXECUTABLES)
    get_target_filename(${target} target_filename)
    list(APPEND unshipped_exec_files "${target_filename}")
    continue()
  endif()
  list(APPEND exec_targets ${target})
endforeach()
list(REMOVE_DUPLICATES unshipped_exec_files)

# Turn each unshipped executable into install(DIRECTORY) exclusions: the binary itself plus
# the debug/link sidecars MSVC drops beside it under the same stem. A pattern names its file by
# the runtime tree's whole path (after the root, which a pattern cannot start with), so it
# excludes that file alone: a data folder may hold a file or a folder of the same name.
# Multi-config generators put the binaries in a folder per configuration.
string(REGEX REPLACE "^[^/]*/" "" runtime_tree_pattern "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")
get_property(is_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(is_multi_config)
  string(APPEND runtime_tree_pattern "/*")
endif()
set(unshipped_exec_patterns "")
foreach(unshipped_file ${unshipped_exec_files})
  get_filename_component(unshipped_stem "${unshipped_file}" NAME_WE)
  list(APPEND unshipped_exec_patterns
       PATTERN "${runtime_tree_pattern}/${unshipped_file}" EXCLUDE
       PATTERN "${runtime_tree_pattern}/${unshipped_stem}.pdb" EXCLUDE
       PATTERN "${runtime_tree_pattern}/${unshipped_stem}.ilk" EXCLUDE
       )
endforeach()

# Runtime tree (data, clrpp, player templates, runtime libraries). The unshipped executables and
# the folder the test runner writes its data into stay out even when they are next to the editor.
install(DIRECTORY ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/
        COMPONENT UnravelEngine
        DESTINATION .
        FILES_MATCHING PATTERN "*"
        ${unshipped_exec_patterns}
        PATTERN "${runtime_tree_pattern}/data/tests" EXCLUDE
        )

# Install each shipped executable using its generator expression for its file path.
foreach(exec ${exec_targets})
  install(PROGRAMS "$<TARGET_FILE:${exec}>"
          COMPONENT UnravelEngine
          DESTINATION .
          )
endforeach()

# The licence, and the third-party notices with this build's engine version where the text names it, which the
# engine fills into the copy it compiles in the same way (engine/engine/third_party_notices.cpp).
file(READ "${PROJECT_SOURCE_DIR}/THIRD_PARTY_NOTICES.txt" package_notices)
string(REPLACE "@ENGINE_VERSION@" "${GIT_VERSION}" package_notices "${package_notices}")
file(WRITE "${PROJECT_BINARY_DIR}/THIRD_PARTY_NOTICES.txt" "${package_notices}")
install(FILES "${PROJECT_SOURCE_DIR}/LICENSE.txt" "${PROJECT_BINARY_DIR}/THIRD_PARTY_NOTICES.txt"
        COMPONENT UnravelEngine
        DESTINATION .
        )


# Basic settings

set(CPACK_PACKAGE_NAME "UnravelEngine")
set(CPACK_PACKAGE_VERSION "${VERSION_SHORT_NO_SHA}")
set(CPACK_COMPONENTS_ALL UnravelEngine)
# An archive holds the UnravelEngine component alone, in one folder named after the package. The install rules of
# dependencies (their static libraries, headers and tools) belong to other components, which no archive takes.
set(CPACK_ARCHIVE_COMPONENT_INSTALL ON)
set(CPACK_COMPONENTS_GROUPING ALL_COMPONENTS_IN_ONE)
set(CPACK_COMPONENT_INCLUDE_TOPLEVEL_DIRECTORY ON)


# The file name for all generators (ZIP, NSIS, DEB, RPM, etc): <name>-<version>-<platform>.<ext>
set(CPACK_PACKAGE_FILE_NAME "${CPACK_PACKAGE_NAME}-${CPACK_PACKAGE_VERSION}-${UNRAVEL_PACKAGE_PLATFORM}")

message(STATUS "PACKAGE_FILE_NAME ${CPACK_PACKAGE_FILE_NAME}")

set(CPACK_PACKAGE_CONTACT "Your Name <you@example.com>")
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_SOURCE_DIR}/LICENSE.txt")
set(CPACK_PACKAGE_DESCRIPTION "UnravelEngine is a great tool for developing games.")
set(CPACK_PACKAGE_INSTALL_DIRECTORY "UnravelEngine-${CPACK_PACKAGE_VERSION}")
set(CPACK_THREADS 0)
if(WIN32)
    #set(CPACK_GENERATOR "ZIP;NSIS")
    set(CPACK_GENERATOR "ZIP")

    set(CPACK_NSIS_MUI_ICON "${CMAKE_SOURCE_DIR}\\\\rc\\\\UnravelEngine.ico")
    set(CPACK_NSIS_INSTALLED_ICON_NAME "${CMAKE_SOURCE_DIR}\\\\rc\\\\UnravelEngine.ico")
    set(CPACK_WIX_PRODUCT_ICON "${CMAKE_SOURCE_DIR}/rc/UnravelEngine.ico")

    file(TO_CMAKE_PATH "${CMAKE_BINARY_DIR}" _bin_dir)   # "C:/..."
    string(SUBSTRING "${_bin_dir}" 0 2 _drive)           # "C:"
    set(_drive_root "${_drive}/")

    # message(STATUS "Drive root: ${_drive_root}")
    set(CPACK_PACKAGE_DIRECTORY  "${_drive_root}_cpack")
    set(CPACK_OUTPUT_FILE_PREFIX  "${CMAKE_BINARY_DIR}")

    message(STATUS "CPACK_PACKAGE_DIRECTORY: ${CPACK_PACKAGE_DIRECTORY}")
    message(STATUS "CPACK_OUTPUT_FILE_PREFIX: ${CPACK_OUTPUT_FILE_PREFIX}")
endif()

# For macOS DMG:
if(APPLE)
    set(CPACK_GENERATOR "DragNDrop")
endif()

# Linux ships an archive that unpacks into the editor's folder, as on Windows, so it names no install prefix:
# CPACK_PACKAGING_INSTALL_PREFIX would nest that prefix inside the archive. A package that installs into the
# system (DEB, RPM) names its prefix for its own generator (CPACK_PROJECT_CONFIG_FILE).
if(UNIX AND NOT APPLE)
    #set(CPACK_GENERATOR "ZIP;DEB;")
    set(CPACK_GENERATOR "ZIP")
endif()
# Include CPack
include(CPack)

