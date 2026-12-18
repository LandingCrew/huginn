cmake_minimum_required(VERSION 3.25)  # add_subdirectory(... SYSTEM)

# Version can be overridden via -DPROJECT_VERSION=x.y.z
if(NOT DEFINED PROJECT_VERSION)
    set(PROJECT_VERSION "0.24.71")
endif()

project(
   Huginn
   VERSION ${PROJECT_VERSION}
   LANGUAGES CXX
)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if("${PROJECT_SOURCE_DIR}" STREQUAL "${PROJECT_BINARY_DIR}")
   message(FATAL_ERROR "in-source builds are not allowed")
endif()

macro(set_from_environment VARIABLE)
   if(NOT DEFINED ${VARIABLE} AND DEFINED ENV{${VARIABLE}})
      set(${VARIABLE} $ENV{${VARIABLE}})
   endif()
endmacro()

set_from_environment(CompiledPluginsPath)
if(NOT DEFINED CompiledPluginsPath)
   message(FATAL_ERROR "CompiledPluginsPath is not set")
endif()

option(COPY_OUTPUT "Copy the output of build operations to the game directory" ON)
option(ENABLE_SKYRIM_SE "Enable support for Skyrim SE in the dynamic runtime feature." ON)
option(ENABLE_SKYRIM_AE "Enable support for Skyrim AE in the dynamic runtime feature." ON)
option(ENABLE_SKYRIM_VR "Enable support for Skyrim VR in the dynamic runtime feature." OFF)
option(Huginn_TRACY "Enable Tracy profiler instrumentation" OFF)
set(BUILD_TESTS OFF)

# Get git commit hash (short form)
execute_process(
   COMMAND git rev-parse --short HEAD
   WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
   OUTPUT_VARIABLE GIT_COMMIT_HASH
   OUTPUT_STRIP_TRAILING_WHITESPACE
   ERROR_QUIET
)
if(NOT GIT_COMMIT_HASH)
   set(GIT_COMMIT_HASH "unknown")
endif()
message(STATUS "Git commit: ${GIT_COMMIT_HASH}")

list(APPEND CMAKE_MODULE_PATH "${PROJECT_SOURCE_DIR}/cmake")

# /W4 on first-party targets (huginn_enable_warnings); third-party stays quiet.
include(HuginnWarnings)

# Tracy profiler (opt-in via -DHuginn_TRACY=ON)
if(Huginn_TRACY)
   set(TRACY_ENABLE ON CACHE BOOL "" FORCE)
   set(TRACY_STATIC ON CACHE BOOL "" FORCE)
   add_subdirectory(extern/tracy SYSTEM)
   # Third-party: keep the /W0 the old global flags gave it.
   if(MSVC)
      target_compile_options(TracyClient PRIVATE /W0)
   endif()
   message(STATUS "Tracy profiler: ENABLED")
else()
   message(STATUS "Tracy profiler: disabled (use -DHuginn_TRACY=ON to enable)")
endif()

# The shipped settings files, compiled in (cmake/EmbedShipped.cmake): the one
# source of every setting's default, and what dMenu's Reset to Defaults writes
# back. Both Huginn and huginn_core_tests include the header and depend on the
# target, so an edit to either file regenerates it before they compile.
set(HUGINN_GENERATED_DIR "${PROJECT_BINARY_DIR}/generated")
set(HUGINN_SHIPPED_HEADER "${HUGINN_GENERATED_DIR}/huginn/ShippedFiles.h")
set(HUGINN_SHIPPED_MAIN_INI "${PROJECT_SOURCE_DIR}/configs/Huginn.ini")
set(HUGINN_SHIPPED_DMENU_JSON "${PROJECT_SOURCE_DIR}/Data/SKSE/Plugins/dmenu/customSettings/Huginn.json")
add_custom_command(
   OUTPUT "${HUGINN_SHIPPED_HEADER}"
   COMMAND "${CMAKE_COMMAND}" "-DMAIN_INI=${HUGINN_SHIPPED_MAIN_INI}" "-DDMENU_JSON=${HUGINN_SHIPPED_DMENU_JSON}"
           "-DOUT=${HUGINN_SHIPPED_HEADER}" -P "${PROJECT_SOURCE_DIR}/cmake/EmbedShipped.cmake"
   DEPENDS "${HUGINN_SHIPPED_MAIN_INI}" "${HUGINN_SHIPPED_DMENU_JSON}" "${PROJECT_SOURCE_DIR}/cmake/EmbedShipped.cmake"
   COMMENT "Embedding the shipped Huginn.ini and dMenu descriptor"
   VERBATIM)
# 0.24.57: the shipped bootstrap too (cmake/EmbedBootstrap.cmake), in a header
# of its own: the choice learner reads it when Data/SKSE/Plugins/
# Huginn_Bootstrap.json is missing or invalid.
set(HUGINN_SHIPPED_BOOTSTRAP_HEADER "${HUGINN_GENERATED_DIR}/huginn/ShippedBootstrap.h")
set(HUGINN_SHIPPED_BOOTSTRAP "${PROJECT_SOURCE_DIR}/configs/Huginn_Bootstrap.json")
add_custom_command(
   OUTPUT "${HUGINN_SHIPPED_BOOTSTRAP_HEADER}"
   COMMAND "${CMAKE_COMMAND}" "-DBOOTSTRAP=${HUGINN_SHIPPED_BOOTSTRAP}" "-DOUT=${HUGINN_SHIPPED_BOOTSTRAP_HEADER}"
           -P "${PROJECT_SOURCE_DIR}/cmake/EmbedBootstrap.cmake"
   DEPENDS "${HUGINN_SHIPPED_BOOTSTRAP}" "${PROJECT_SOURCE_DIR}/cmake/EmbedBootstrap.cmake"
   COMMENT "Embedding the shipped bootstrap"
   VERBATIM)
add_custom_target(huginn_shipped_files DEPENDS "${HUGINN_SHIPPED_HEADER}" "${HUGINN_SHIPPED_BOOTSTRAP_HEADER}")

add_subdirectory(src)

# Host tests over src/core/ (pure code, no game): ctest -C Debug --test-dir build
option(HUGINN_CORE_TESTS "Build huginn_core_tests, the host test target over src/core/" ON)
if(HUGINN_CORE_TESTS)
   enable_testing()
   add_subdirectory(tests)
endif()

include(cmake/packaging.cmake)
