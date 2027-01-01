cmake_minimum_required(VERSION 3.25)
project(dazzle VERSION 0.2.0 LANGUAGES CXX)

if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "Dazzle supports 64-bit Windows and Direct3D 12 only.")
endif()

string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
set(CMAKE_VS_GLOBALS "VcpkgEnabled=false;VcpkgApplocalDeps=false")

set(DAZZLE_MODULES "core;window;gpu;shaders;imgui;render;compress;streaming;latency;fsr" CACHE STRING "Components to build (dependencies are included automatically)")
set(DAZZLE_IMGUI_TARGET "" CACHE STRING "A target of the program that holds Dear ImGui, instead of one of Dazzle")
option(DAZZLE_BUILD_TESTS "Build correctness tests" ${PROJECT_IS_TOP_LEVEL})
set(DAZZLE_TEST_LIMIT 120 CACHE STRING "Seconds that a test may take. Without a graphics card some need many minutes")
option(DAZZLE_BUILD_EXAMPLES "Build examples" ${PROJECT_IS_TOP_LEVEL})
option(DAZZLE_INSTALL "Make install rules" ${PROJECT_IS_TOP_LEVEL})

include(GNUInstallDirs)

# What each module needs besides core.
set(DAZZLE_shaders_NEEDS gpu)
set(DAZZLE_imgui_NEEDS gpu)
set(DAZZLE_render_NEEDS gpu)
set(DAZZLE_compress_NEEDS gpu)
set(DAZZLE_streaming_NEEDS gpu)
set(DAZZLE_latency_NEEDS gpu)
set(DAZZLE_fsr_NEEDS gpu render)

# Keep dependency order explicit; each module owns its sources, headers and tests.
set(DAZZLE_ALL_MODULES core window gpu shaders imgui render compress streaming latency fsr)
set(DAZZLE_ENABLED_MODULES core)
foreach(module IN LISTS DAZZLE_MODULES)
  if(NOT module IN_LIST DAZZLE_ALL_MODULES)
    message(FATAL_ERROR "Unknown Dazzle component: ${module}")
  endif()
  list(APPEND DAZZLE_ENABLED_MODULES "${module}" ${DAZZLE_${module}_NEEDS})
endforeach()
if(DAZZLE_BUILD_TESTS OR DAZZLE_BUILD_EXAMPLES)
  # They show windows.
  list(APPEND DAZZLE_ENABLED_MODULES window)
endif()
list(REMOVE_DUPLICATES DAZZLE_ENABLED_MODULES)

include(development/build/DazzlePackages.cmake)
include(development/build/DazzleModule.cmake)
include(development/build/DazzleShaders.cmake)

if(DAZZLE_BUILD_TESTS)
  enable_testing()
  include(FetchContent)
  set(DOCTEST_NO_INSTALL ON CACHE BOOL "" FORCE)
  FetchContent_Declare(doctest GIT_REPOSITORY https://github.com/doctest/doctest.git
    GIT_TAG 1da23a3e8119ec5cce4f9388e91b065e20bf06f5)
  FetchContent_MakeAvailable(doctest)
endif()

foreach(module IN LISTS DAZZLE_ALL_MODULES)
  if(module IN_LIST DAZZLE_ENABLED_MODULES)
    add_subdirectory(modules/${module})
  endif()
endforeach()

if(DAZZLE_INSTALL)
  add_subdirectory(development/packaging)
endif()

if(DAZZLE_BUILD_EXAMPLES)
  foreach(module IN LISTS DAZZLE_ENABLED_MODULES)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/modules/${module}/examples/CMakeLists.txt")
      add_subdirectory(modules/${module}/examples)
    endif()
  endforeach()
endif()
