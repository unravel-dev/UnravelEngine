file(GLOB_RECURSE libsrc *.h *.cpp *.hpp *.c *.cc)

set(target_name editor)

if(WIN32 AND NOT MINGW)
    list(APPEND libsrc "${CMAKE_CURRENT_SOURCE_DIR}/../../rc/UnravelEngine.rc")
endif()

add_executable(${target_name} ${libsrc})

target_include_directories(${target_name}
    PUBLIC
		${CMAKE_CURRENT_SOURCE_DIR}/..
)
add_dependencies(${target_name} engine)
target_link_libraries(${target_name} PUBLIC 
    engine
    deploy
    asset_compiler
    packages
    update_check
    sample_catalog
    script_editor
    audit
    imgui
    filedialog 
    httplib
)

set_target_properties(${target_name} PROPERTIES OUTPUT_NAME "unravel-editor")
unravel_set_default_thread_stack(${target_name})
unravel_add_windows_manifest(${target_name})
add_definitions(-DEDITOR_NAME="unravel-editor")
add_definitions(-DPLAYER_NAME="unravel-player")

# Default MCP tool surface: debuggable builds expose the engine diagnostics, a shipped
# editor does not. --mcp-profile overrides it either way.
target_compile_definitions(${target_name} PRIVATE
    $<$<OR:$<CONFIG:Debug>,$<CONFIG:RelWithDebInfo>>:UNRAVEL_DEVELOPER_BUILD=1>
)
# The configuration the Android player beside the editor must have been built in (cmake/android_player.cmake).
target_compile_definitions(${target_name} PRIVATE UNRAVEL_BUILD_CONFIGURATION="$<CONFIG>")

set_target_properties(${target_name} PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED YES
    CXX_EXTENSIONS NO
    POSITION_INDEPENDENT_CODE ON
    WINDOWS_EXPORT_ALL_SYMBOLS ON
)

# UNITY_BUILD is configure-time, not per-config. Enable for Release / RelWithDebInfo / MinSizeRel.
if(UNRAVEL_UNITY_BUILD AND NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
    set_target_properties(${target_name} PROPERTIES
        UNITY_BUILD ON
        UNITY_BUILD_UNIQUE_ID "ANONYMOUS"
    )
    # cpp-httplib includes winsock2.h, which breaks after the windows.h another file of a batch brought in first.
    set_source_files_properties(system/mcp_manager.cpp system/local_http.cpp deploy/web_preview_server.cpp
                                PROPERTIES SKIP_UNITY_BUILD_INCLUSION ON)
endif()

if (CMAKE_C_COMPILER_ID MATCHES GNU|Clang AND NOT WIN32 AND NOT APPLE)
  target_link_options(${target_name} PRIVATE -no-pie)
endif()

