# A program that brings its own window and Dear ImGui, and takes as little of Dazzle as it can.
cmake_minimum_required(VERSION 3.25)
project(embedded LANGUAGES CXX)

add_library(own_imgui STATIC "${OWN_IMGUI}/imgui.cpp" "${OWN_IMGUI}/imgui_draw.cpp" "${OWN_IMGUI}/imgui_tables.cpp"
  "${OWN_IMGUI}/imgui_widgets.cpp")
target_include_directories(own_imgui PUBLIC "${OWN_IMGUI}")
target_compile_options(own_imgui PRIVATE /MP)

set(DAZZLE_MODULES imgui)
set(DAZZLE_IMGUI_TARGET own_imgui)
add_subdirectory("${DAZZLE_SOURCE}" dazzle)
if(TARGET dazzle::window OR TARGET dazzle_imgui_library)
  message(FATAL_ERROR "Dazzle brought more than it was asked for")
endif()

add_executable(embedded embedded.cpp)
target_link_libraries(embedded PRIVATE dazzle::imgui)
dazzle_deploy(embedded DEBUG_LAYER Checked)
