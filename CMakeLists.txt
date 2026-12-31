cmake_minimum_required(VERSION 3.21)
include(cmake/Version.cmake)
project(Doodlebold VERSION ${DOODLEBOLD_VERSION_NUMBER} DESCRIPTION "Doodlebold painting application" LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "" FORCE)
endif()

# Bound the build's parallelism (Ninja only). An unbounded build starts one compiler per core, each up to ~0.7 GB on the
# Qt test files, and two such builds at once ran a 16 GB machine out of memory.
set(DOODLEBOLD_COMPILE_JOBS 6 CACHE STRING "Parallel compile jobs (Ninja)")
set(DOODLEBOLD_LINK_JOBS 2 CACHE STRING "Parallel link jobs (Ninja)")
set_property(GLOBAL PROPERTY JOB_POOLS doodlebold_compile=${DOODLEBOLD_COMPILE_JOBS} doodlebold_link=${DOODLEBOLD_LINK_JOBS})
set(CMAKE_JOB_POOL_COMPILE doodlebold_compile)
set(CMAKE_JOB_POOL_LINK doodlebold_link)

# With ccache installed, unchanged files are not compiled again in a new build folder or after a branch switch. CI passes
# its own launcher (sccache), which this leaves alone.
# Two of ccache's settings are given with it, so every checkout gets them, on any system ccache runs on: base_dir makes the paths
# under this checkout relative before they are hashed, and hash_dir off leaves the build folder's own path out. A file built in
# one worktree is then a hit in every other: 440 hits of 454 in a new worktree, where ccache's own settings gave 2 (147 s → 17 s,
# test and tooling research). The cost: an object's debug information names the folder of the worktree that built it first, so
# a debugger may open that worktree's copy of a source file.
find_program(DOODLEBOLD_CCACHE ccache)
if(DOODLEBOLD_CCACHE AND NOT CMAKE_CXX_COMPILER_LAUNCHER)
  set(doodlebold_ccache_launcher "${CMAKE_COMMAND}" -E env "CCACHE_BASEDIR=${CMAKE_SOURCE_DIR}" CCACHE_NOHASHDIR=1 "${DOODLEBOLD_CCACHE}")
  set(CMAKE_C_COMPILER_LAUNCHER ${doodlebold_ccache_launcher})
  set(CMAKE_CXX_COMPILER_LAUNCHER ${doodlebold_ccache_launcher})
endif()

find_package(Qt6 6.5 REQUIRED COMPONENTS Core Gui Widgets OpenGL OpenGLWidgets Svg Network Multimedia)

include(cmake/Warnings.cmake)
include(cmake/Lint.cmake)
include(cmake/FloatingPoint.cmake)

# <windows.h> defines min and max as macros, which breaks std::min / std::max (platform/SystemUsage.cpp includes it).
if(WIN32)
  add_compile_definitions(NOMINMAX)
endif()
# The main thread's stack: 1 MB by default on Windows, 8 MB on Linux, where the program is mostly developed.
if(MSVC)
  add_link_options(/STACK:8388608)
endif()

# A sanitizer build: "address,undefined" or "thread" with Clang, "address" with MSVC. The sanitizer presets in CMakePresets.json
# build one and run the tests in it; .github/workflows/ci.yml runs the address one.
set(DOODLEBOLD_SANITIZE "" CACHE STRING "Sanitizers to build with, e.g. address,undefined")
if(DOODLEBOLD_SANITIZE)
  if(MSVC)
    add_compile_options(/fsanitize=${DOODLEBOLD_SANITIZE})
    add_link_options(/INCREMENTAL:NO)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
      # CMake calls lld-link itself, so clang-cl never gets to add its sanitizer's libraries. The first must come before every other
      # library on the link: Windows starts DLLs in that order, and Qt's before the sanitizer's ends the program with a false "bad-free".
      # Given to the whole folder it does; as a link option it would come last where a long command line goes in a response file.
      execute_process(COMMAND "${CMAKE_CXX_COMPILER}" /clang:-print-file-name=clang_rt.asan_dynamic-x86_64.lib
                      OUTPUT_VARIABLE doodlebold_asan_library OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
      cmake_path(GET doodlebold_asan_library PARENT_PATH doodlebold_asan_folder)
      set(doodlebold_asan_dll clang_rt.asan_dynamic-x86_64.dll)
      set(doodlebold_sanitized "$<NOT:$<BOOL:$<TARGET_PROPERTY:DOODLEBOLD_UNSANITIZED>>>")
      link_libraries("$<${doodlebold_sanitized}:${doodlebold_asan_library}>")
      add_link_options("$<${doodlebold_sanitized}:/wholearchive:${doodlebold_asan_folder}/clang_rt.asan_dynamic_runtime_thunk-x86_64.lib>")
      # Beside the programs, where Windows looks first: a Developer prompt's PATH holds Microsoft's DLL of the same name.
      foreach(folder src tests)
        configure_file("${doodlebold_asan_folder}/${doodlebold_asan_dll}" "${CMAKE_BINARY_DIR}/${folder}/${doodlebold_asan_dll}" COPYONLY)
      endforeach()
    endif()
  else()
    add_compile_options(-fsanitize=${DOODLEBOLD_SANITIZE} -fno-omit-frame-pointer)
    add_link_options(-fsanitize=${DOODLEBOLD_SANITIZE})
  endif()
endif()
include(cmake/Hardening.cmake)

# The plugin helper and the plugins it loads stay out of a sanitizer build. The helper limits its own address space and system
# calls, and AddressSanitizer, which reserves terabytes of address space, can't run within that. A plugin built with a sanitizer
# can't be loaded by a helper built without it.
function(doodlebold_leave_unsanitized target)
  if(NOT DOODLEBOLD_SANITIZE OR CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    return()
  endif()
  target_compile_options(${target} PRIVATE -fno-sanitize=all)
  if(MSVC)
    set_property(TARGET ${target} PROPERTY DOODLEBOLD_UNSANITIZED ON)  # keeps the sanitizer's libraries off its link
  else()
    target_link_options(${target} PRIVATE -fno-sanitize=all)
  endif()
endfunction()

option(DOODLEBOLD_BUILD_TESTS "Build unit and golden-image tests" ON)

add_subdirectory(src)
add_subdirectory(plugins)

if(DOODLEBOLD_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

include(cmake/Packaging.cmake)
doodlebold_add_lint_targets()
