set(target_name process)

# Everything about processes: the running one, its restart, programs started to live on their own and programs whose
# output is read. subprocess.h is https://github.com/sheredom/subprocess.h at commit dd21826, unchanged:
# only subprocess.cpp includes it, and what it lacks goes there.
set(process_sources
    command_line.h
    command_line.cpp
    current_process.h
    current_process.cpp
    environment.h
    environment.cpp
    restart.h
    restart.cpp
    spawn_detached.h
    startup_arguments.h
    startup_arguments.cpp
    subprocess.h
    subprocess.hpp
    subprocess.cpp
)

if(WIN32)
    list(APPEND process_sources restart_windows.cpp spawn_detached_windows.cpp windows_helpers.h)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    list(APPEND process_sources restart_linux.cpp spawn_detached_posix.cpp)
else()
    list(APPEND process_sources restart_unsupported.cpp spawn_detached_posix.cpp)
endif()

add_library(${target_name} ${process_sources})

target_include_directories(${target_name}
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/..
)

target_link_libraries(${target_name} PUBLIC base)

set_target_properties(${target_name} PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED YES
    CXX_EXTENSIONS NO
    POSITION_INDEPENDENT_CODE ON
    WINDOWS_EXPORT_ALL_SYMBOLS ON
)
