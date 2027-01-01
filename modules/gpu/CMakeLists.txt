set(DAZZLE_SHADER_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/shaders/include" CACHE INTERNAL "")

# Third-party code with warnings of its own.
add_library(dazzle_memory_allocator OBJECT "${DAZZLE_memory_DIR}/src/D3D12MemAlloc.cpp"
  "${DAZZLE_memory_DIR}/src/Common.cpp")
target_include_directories(dazzle_memory_allocator PUBLIC "${DAZZLE_memory_DIR}/include"
  "${DAZZLE_agility_DIR}/include")
target_compile_features(dazzle_memory_allocator PRIVATE cxx_std_20)
target_compile_options(dazzle_memory_allocator PRIVATE /W0 /EHs-c-)
target_compile_definitions(dazzle_memory_allocator PRIVATE _HAS_EXCEPTIONS=0 WIN32_LEAN_AND_MEAN NOMINMAX)

add_library(dazzle_gpu STATIC
  src/copy.cpp src/device.cpp src/format.cpp src/frame.cpp src/image.cpp src/mips.cpp src/pass.cpp src/pipeline.cpp src/rays.cpp src/residency.cpp src/resource.cpp
  src/streaming.cpp src/swapchain.cpp src/temporary.cpp $<TARGET_OBJECTS:dazzle_memory_allocator>)
dazzle_module(gpu)
target_include_directories(dazzle_gpu PRIVATE "${DAZZLE_agility_DIR}/include" "${DAZZLE_memory_DIR}/include")
target_link_libraries(dazzle_gpu PUBLIC dazzle::core PRIVATE d3d12 dxgi dxguid ole32 user32 windowscodecs)
dazzle_add_shaders(dazzle_gpu SOURCE shaders/mips.hlsl ENTRIES MipFlatCS MipVolumeCS EMBED)
if(DAZZLE_BUILD_TESTS)
  dazzle_add_test(dazzle_gpu_tests tests/gpu.cpp tests/lost.cpp tests/rays.cpp tests/streaming.cpp tests/hooks.cpp
    ARGUMENTS --last=15)
  target_link_libraries(dazzle_gpu_tests PRIVATE dazzle::gpu dazzle::window)
  target_include_directories(dazzle_gpu_tests PRIVATE "${DAZZLE_agility_DIR}/include")
  dazzle_add_shaders(dazzle_gpu_tests SOURCE tests/test.hlsl ENTRIES MultiplyCS GatherCS AddColorCS FullVS HalfVS ShiftVS
    UniformPS ValuePS FirstPS PlacePS SecondPS SamplePS VertexVS VertexPS FullMS
    ColumnVS CellsAS CellsMS AloneMS StripsAS StripsMS)
  dazzle_add_shaders(dazzle_gpu_tests SOURCE tests/rays.hlsl ENTRIES InlineRaysCS InlineBoxesCS TraceRT)
  dazzle_add_shaders(dazzle_gpu_tests SOURCE tests/streaming.hlsl ENTRIES FeedbackPS ReadLevelsCS)
  dazzle_add_shaders(dazzle_gpu_tests SOURCE tests/graph.hlsl ENTRIES GraphRT MODEL 6_8)
  dazzle_deploy(dazzle_gpu_tests WARP DEBUG_LAYER)
  # The same again on the processor, for machines without a suitable graphics card.
  # Two halves run side by side, and together hold every case, because the second one has no end.
  set_tests_properties(dazzle_gpu_tests PROPERTIES LABELS hardware)
  add_test(NAME dazzle_gpu_more_tests COMMAND dazzle_gpu_tests --first=16)
  set_tests_properties(dazzle_gpu_more_tests PROPERTIES TIMEOUT ${DAZZLE_TEST_LIMIT} LABELS hardware)
  add_test(NAME dazzle_gpu_software_tests COMMAND dazzle_gpu_tests --last=15)
  add_test(NAME dazzle_gpu_more_software_tests COMMAND dazzle_gpu_tests --first=16)
  set_tests_properties(dazzle_gpu_software_tests dazzle_gpu_more_software_tests PROPERTIES
    TIMEOUT ${DAZZLE_TEST_LIMIT} ENVIRONMENT DAZZLE_TEST_SOFTWARE=1)
endif()
