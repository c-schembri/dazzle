# Dear ImGui itself, which users include as <imgui.h>.
add_library(dazzle_imgui_library OBJECT "${DAZZLE_imgui_DIR}/imgui.cpp" "${DAZZLE_imgui_DIR}/imgui_draw.cpp"
  "${DAZZLE_imgui_DIR}/imgui_tables.cpp" "${DAZZLE_imgui_DIR}/imgui_widgets.cpp" "${DAZZLE_imgui_DIR}/imgui_demo.cpp")
target_include_directories(dazzle_imgui_library PUBLIC "${DAZZLE_imgui_DIR}")
target_compile_options(dazzle_imgui_library PRIVATE /W0 /EHs-c- /MP)

add_library(dazzle_imgui STATIC src/imgui.cpp $<TARGET_OBJECTS:dazzle_imgui_library>)
dazzle_module(imgui)
target_include_directories(dazzle_imgui SYSTEM PUBLIC "${DAZZLE_imgui_DIR}")
target_link_libraries(dazzle_imgui PUBLIC dazzle::gpu dazzle::window)
dazzle_add_shaders(dazzle_imgui SOURCE shaders/imgui.hlsl ENTRIES ImGuiVS ImGuiPS EMBED)
if(DAZZLE_BUILD_TESTS)
  dazzle_add_test(dazzle_imgui_tests tests/imgui.cpp)
  target_link_libraries(dazzle_imgui_tests PRIVATE dazzle::imgui)
  dazzle_deploy(dazzle_imgui_tests WARP)
  add_test(NAME dazzle_imgui_software_tests COMMAND dazzle_imgui_tests)
  set_tests_properties(dazzle_imgui_software_tests PROPERTIES TIMEOUT 60 ENVIRONMENT DAZZLE_TEST_SOFTWARE=1)
endif()
