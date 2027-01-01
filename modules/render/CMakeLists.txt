add_library(dazzle_render STATIC src/bounds.cpp src/environment.cpp src/mesh_streamer.cpp src/meshlets.cpp src/ranges.cpp src/renderer.cpp src/resolution.cpp src/view.cpp)
dazzle_module(render)
target_link_libraries(dazzle_render PUBLIC dazzle::gpu)
set(shared DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/scene.hlsli"
  "${CMAKE_CURRENT_SOURCE_DIR}/shaders/pose.hlsli" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/rays.hlsli" EMBED)
dazzle_add_shaders(dazzle_render SOURCE shaders/pose.hlsl ENTRIES PoseCS ${shared})
dazzle_add_shaders(dazzle_render SOURCE shaders/cull.hlsl ENTRIES CullCS MeshletsCS ${shared})
dazzle_add_shaders(dazzle_render SOURCE shaders/pyramid.hlsl ENTRIES PyramidCS ${shared})
dazzle_add_shaders(dazzle_render SOURCE shaders/bounce.hlsl ENTRIES BounceCS GatherCS SpreadCS ${shared})
dazzle_add_shaders(dazzle_render SOURCE shaders/environment.hlsl ENTRIES UnrollCS HalveCS BlurCS ${shared})
dazzle_add_shaders(dazzle_render SOURCE shaders/particles.hlsl ENTRIES ParticleVS EmitterVS ParticlePS ${shared})
dazzle_add_shaders(dazzle_render SOURCE shaders/clouds.hlsl ENTRIES CloudNoiseCS CloudsCS CloudsPS CloudShadowCS CloudVolumeCS
  ${shared})
dazzle_add_shaders(dazzle_render SOURCE shaders/clusters.hlsl ENTRIES ClustersCS ${shared})
dazzle_add_shaders(dazzle_render SOURCE shaders/effects.hlsl ENTRIES OcclusionCS SmoothCS AntialiasCS ShrinkCS GrowCS
  HistogramCS ExposureCS ${shared})
dazzle_add_shaders(dazzle_render SOURCE shaders/surface.hlsl ENTRIES SurfaceVS SurfacePS CutoutPS ${shared})
dazzle_add_shaders(dazzle_render SOURCE shaders/surface.hlsl ENTRIES SurfacePS DEFINES TRACED=1 SUFFIX Traced ${shared})
dazzle_add_shaders(dazzle_render SOURCE shaders/surface.hlsl ENTRIES SurfacePS DEFINES SKIN=1 SUFFIX Skin ${shared})
dazzle_add_shaders(dazzle_render SOURCE shaders/surface.hlsl ENTRIES SurfacePS DEFINES TRACED=1 SKIN=1
  SUFFIX TracedSkin ${shared})
dazzle_add_shaders(dazzle_render SOURCE shaders/skin.hlsl ENTRIES ScatterPS ${shared})
dazzle_add_shaders(dazzle_render SOURCE shaders/screen.hlsl ENTRIES ScreenVS SkyPS ToneMapPS ${shared})
if(DAZZLE_BUILD_TESTS)
  dazzle_add_test(dazzle_render_tests tests/render.cpp ARGUMENTS --last=16)
  target_link_libraries(dazzle_render_tests PRIVATE dazzle::render)
  target_include_directories(dazzle_render_tests PRIVATE src ../gpu/tests)
  dazzle_add_shaders(dazzle_render_tests SOURCE tests/upscale.hlsl ENTRIES SwapCS)
  dazzle_deploy(dazzle_render_tests WARP DEBUG_LAYER)
  # Parts that run side by side. Together they hold every case, because each starts where the one before it ends, and the
  # last one has no end.
  set_tests_properties(dazzle_render_tests PROPERTIES LABELS hardware)
  add_test(NAME dazzle_render_software_tests COMMAND dazzle_render_tests --last=16)
  set(second --first=17 --last=24)
  set(clouds --first=25 --last=27)
  set(third --first=28 --last=32)
  set(fourth --first=33 --last=34)
  set(fifth --first=35 --last=39)
  set(sixth --first=40 --last=40)
  set(seventh --first=41 --last=41)
  set(eighth --first=42 --last=42)
  set(ninth --first=43)
  foreach(part second clouds third fourth fifth sixth seventh eighth ninth)
    add_test(NAME dazzle_render_${part}_tests COMMAND dazzle_render_tests ${${part}})
    set_tests_properties(dazzle_render_${part}_tests PROPERTIES TIMEOUT ${DAZZLE_TEST_LIMIT} LABELS hardware)
    add_test(NAME dazzle_render_${part}_software_tests COMMAND dazzle_render_tests ${${part}})
  endforeach()
  set_tests_properties(dazzle_render_software_tests dazzle_render_second_software_tests dazzle_render_clouds_software_tests
    dazzle_render_third_software_tests dazzle_render_fourth_software_tests dazzle_render_fifth_software_tests
    dazzle_render_sixth_software_tests dazzle_render_seventh_software_tests dazzle_render_eighth_software_tests
    dazzle_render_ninth_software_tests PROPERTIES TIMEOUT ${DAZZLE_TEST_LIMIT} ENVIRONMENT DAZZLE_TEST_SOFTWARE=1)

  # Whole scenes: pictures like the stored ones, and every thread at work at once. The parts take and leave the same case.
  dazzle_add_test(dazzle_render_scene_tests tests/pictures.cpp tests/stress.cpp ARGUMENTS -tce=simulation* --last=5)
  target_link_libraries(dazzle_render_scene_tests PRIVATE dazzle::render)
  target_include_directories(dazzle_render_scene_tests PRIVATE ../gpu/tests)
  target_compile_definitions(dazzle_render_scene_tests PRIVATE
    DAZZLE_TEST_PICTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/pictures")
  dazzle_deploy(dazzle_render_scene_tests WARP DEBUG_LAYER)
  add_test(NAME dazzle_render_stress_tests COMMAND dazzle_render_scene_tests -tc=simulation*)
  add_test(NAME dazzle_render_scene_software_tests COMMAND dazzle_render_scene_tests -tce=simulation* --last=5)
  add_test(NAME dazzle_render_scene_second_tests COMMAND dazzle_render_scene_tests -tce=simulation* --first=6)
  add_test(NAME dazzle_render_scene_second_software_tests COMMAND dazzle_render_scene_tests -tce=simulation* --first=6)
  add_test(NAME dazzle_render_stress_software_tests COMMAND dazzle_render_scene_tests -tc=simulation*)
  set_tests_properties(dazzle_render_scene_tests dazzle_render_scene_second_tests dazzle_render_stress_tests PROPERTIES TIMEOUT ${DAZZLE_TEST_LIMIT} LABELS hardware)
  set_tests_properties(dazzle_render_scene_software_tests dazzle_render_scene_second_software_tests
    dazzle_render_stress_software_tests PROPERTIES TIMEOUT ${DAZZLE_TEST_LIMIT}
    ENVIRONMENT DAZZLE_TEST_SOFTWARE=1)

  # Start the longest ones first.
  set_tests_properties(dazzle_render_clouds_software_tests dazzle_render_third_software_tests
    dazzle_render_fourth_software_tests dazzle_render_fifth_software_tests dazzle_render_sixth_software_tests
    dazzle_render_seventh_software_tests dazzle_render_eighth_software_tests dazzle_render_scene_software_tests
    dazzle_render_scene_second_software_tests PROPERTIES COST 1000)
endif()
