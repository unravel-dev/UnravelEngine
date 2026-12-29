# What shows the dialogs: OSPP is the system's own through ospp, TFD is tinyfiledialogs.
set(FILEDIALOG_BACKEND "OSPP" CACHE STRING "What shows the native dialogs: OSPP or TFD (tinyfiledialogs).")
set_property(CACHE FILEDIALOG_BACKEND PROPERTY STRINGS OSPP TFD)
message(STATUS "Native dialogs: ${FILEDIALOG_BACKEND}")

add_library(filedialog filedialog.h filedialog.cpp backend/backend.h)
if(FILEDIALOG_BACKEND STREQUAL "OSPP")
    target_sources(filedialog PRIVATE backend/ospp.cpp)
    target_link_libraries(filedialog PRIVATE ospp)
elseif(FILEDIALOG_BACKEND STREQUAL "TFD")
    target_sources(filedialog PRIVATE backend/tfd.cpp tfd/tinyfiledialogs.h tfd/tinyfiledialogs.c)
else()
    message(FATAL_ERROR "FILEDIALOG_BACKEND is OSPP or TFD, not \"${FILEDIALOG_BACKEND}\".")
endif()

# Add definitions
set_target_properties(filedialog PROPERTIES
    CXX_STANDARD 14
    CXX_STANDARD_REQUIRED YES
    CXX_EXTENSIONS NO
    POSITION_INDEPENDENT_CODE ON
    WINDOWS_EXPORT_ALL_SYMBOLS ON
)

if(MSVC)
	target_compile_definitions(filedialog PUBLIC _CRT_SECURE_NO_WARNINGS _CRT_SECURE_NO_DEPRECATE)
endif()

target_include_directories(filedialog PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
