# For programs with surface shaders or passes of their own, too.
set(DAZZLE_RENDER_SHADER_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/shaders/include" CACHE INTERNAL "")
add_library(dazzle_render STATIC src/bounds.cpp src/environment.cpp src/mesh_streamer.cpp src/meshlets.cpp src/ranges.cpp src/renderer.cpp src/resolution.cpp src/view.cpp)
dazzle_module(render)
target_link_libraries(dazzle_render PUBLIC dazzle::gpu)
dazzle_add_shaders(dazzle_render SOURCE shaders/pose.hlsl ENTRIES PoseCS EMBED)
dazzle_add_shaders(dazzle_render SOURCE shaders/cull.hlsl ENTRIES CullCS MeshletsCS DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/view.hlsli" EMBED)
dazzle_add_shaders(dazzle_render SOURCE shaders/sets.hlsl ENTRIES FindCS ArrangeCS SortCS DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/view.hlsli" EMBED)
dazzle_add_shaders(dazzle_render SOURCE shaders/pyramid.hlsl ENTRIES PyramidCS EMBED)
dazzle_add_shaders(dazzle_render SOURCE shaders/bounce.hlsl ENTRIES BounceCS GatherCS SpreadCS EMBED)
dazzle_add_shaders(dazzle_render SOURCE shaders/environment.hlsl ENTRIES UnrollCS HalveCS BlurCS WavesCS EMBED)
dazzle_add_shaders(dazzle_render SOURCE shaders/particles.hlsl ENTRIES ParticleVS EmitterVS ParticlePS EMBED)
dazzle_add_shaders(dazzle_render SOURCE shaders/clouds.hlsl ENTRIES CloudNoiseCS CloudsCS CloudsPS CloudShadowCS CloudVolumeCS
  EMBED)
dazzle_add_shaders(dazzle_render SOURCE shaders/fog.hlsl ENTRIES FogLightCS FogSumCS EMBED)
dazzle_add_shaders(dazzle_render SOURCE shaders/probes.hlsl ENTRIES ProbeCS ProbeDistanceCS ProbeFollowCS EMBED)
dazzle_add_shaders(dazzle_render SOURCE shaders/clusters.hlsl ENTRIES ClustersCS EMBED)
dazzle_add_shaders(dazzle_render SOURCE shaders/effects.hlsl ENTRIES PickCS OcclusionCS SmoothCS AntialiasCS ShrinkCS GrowCS
  HistogramCS ExposureCS EMBED)
dazzle_add_shaders(dazzle_render SOURCE shaders/surface.hlsl ENTRIES SurfaceVS SurfacePS CutoutPS EMBED)
dazzle_add_shaders(dazzle_render SOURCE shaders/surface.hlsl ENTRIES SurfacePS DEFINES TRACED=1 SUFFIX Traced EMBED)
dazzle_add_shaders(dazzle_render SOURCE shaders/surface.hlsl ENTRIES SurfacePS DEFINES SKIN=1 SUFFIX Skin EMBED)
dazzle_add_shaders(dazzle_render SOURCE shaders/surface.hlsl ENTRIES SurfacePS DEFINES TRACED=1 SKIN=1
  SUFFIX TracedSkin EMBED)
dazzle_add_shaders(dazzle_render SOURCE shaders/skin.hlsl ENTRIES ScatterPS EMBED)
dazzle_add_shaders(dazzle_render SOURCE shaders/screen.hlsl ENTRIES ScreenVS SkyPS ToneMapPS EMBED)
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

  # Functions of a program for surfaces.
  dazzle_add_test(dazzle_render_surface_tests tests/surfaces.cpp)
  target_link_libraries(dazzle_render_surface_tests PRIVATE dazzle::render)
  target_include_directories(dazzle_render_surface_tests PRIVATE ../gpu/tests)
  dazzle_add_surface(dazzle_render_surface_tests SOURCE tests/surfaces.hlsl NAME Test)
  dazzle_add_surface(dazzle_render_surface_tests SOURCE tests/surfaces.hlsl NAME Generated DEFINES GENERATED=1)
  dazzle_add_surface(dazzle_render_surface_tests SOURCE tests/surfaces.hlsl NAME Green DEFINES GREEN=1)
  dazzle_deploy(dazzle_render_surface_tests WARP DEBUG_LAYER)
  add_test(NAME dazzle_render_surface_software_tests COMMAND dazzle_render_surface_tests)
  set_tests_properties(dazzle_render_surface_tests PROPERTIES TIMEOUT ${DAZZLE_TEST_LIMIT} LABELS hardware)
  set_tests_properties(dazzle_render_surface_software_tests PROPERTIES TIMEOUT ${DAZZLE_TEST_LIMIT} ENVIRONMENT DAZZLE_TEST_SOFTWARE=1)

  # Things that stay on the GPU.
  dazzle_add_test(dazzle_render_set_tests tests/sets.cpp)
  target_link_libraries(dazzle_render_set_tests PRIVATE dazzle::render)
  target_include_directories(dazzle_render_set_tests PRIVATE ../gpu/tests)
  dazzle_add_shaders(dazzle_render_set_tests SOURCE tests/sets.hlsl ENTRIES PlaceCS)
  dazzle_deploy(dazzle_render_set_tests WARP DEBUG_LAYER)
  add_test(NAME dazzle_render_set_software_tests COMMAND dazzle_render_set_tests)
  set_tests_properties(dazzle_render_set_tests PROPERTIES TIMEOUT ${DAZZLE_TEST_LIMIT} LABELS hardware)
  set_tests_properties(dazzle_render_set_software_tests PROPERTIES TIMEOUT ${DAZZLE_TEST_LIMIT} ENVIRONMENT DAZZLE_TEST_SOFTWARE=1)

  # Passes, skies, views and options of a program. Two parts run side by side.
  dazzle_add_test(dazzle_render_program_tests tests/program.cpp ARGUMENTS --last=6)
  target_link_libraries(dazzle_render_program_tests PRIVATE dazzle::render)
  target_include_directories(dazzle_render_program_tests PRIVATE ../gpu/tests)
  dazzle_add_shaders(dazzle_render_program_tests SOURCE tests/program.hlsl ENTRIES RectVS RectPS FlatPS)
  dazzle_add_shaders(dazzle_render_program_tests SOURCE tests/program.hlsl DEFINES MESH=1 ENTRIES MeshVS MeshPS)
  dazzle_add_surface(dazzle_render_program_tests SOURCE tests/program.hlsl NAME Water DEFINES WATER=1)
  dazzle_add_sky(dazzle_render_program_tests SOURCE tests/program.hlsl NAME Evening DEFINES SKY=1)
  dazzle_add_sky(dazzle_render_program_tests SOURCE tests/program.hlsl NAME Second DEFINES SKY=1 SECOND=1)
  dazzle_deploy(dazzle_render_program_tests WARP DEBUG_LAYER)
  add_test(NAME dazzle_render_program_second_tests COMMAND dazzle_render_program_tests --first=7)
  add_test(NAME dazzle_render_program_software_tests COMMAND dazzle_render_program_tests --last=6)
  add_test(NAME dazzle_render_program_second_software_tests COMMAND dazzle_render_program_tests --first=7)
  set_tests_properties(dazzle_render_program_tests dazzle_render_program_second_tests PROPERTIES
    TIMEOUT ${DAZZLE_TEST_LIMIT} LABELS hardware)
  set_tests_properties(dazzle_render_program_software_tests dazzle_render_program_second_software_tests PROPERTIES
    TIMEOUT ${DAZZLE_TEST_LIMIT} ENVIRONMENT DAZZLE_TEST_SOFTWARE=1)

  # Haze, probes, shadows where things touch, decals and grading.
  dazzle_add_test(dazzle_render_light_tests tests/light.cpp)
  target_link_libraries(dazzle_render_light_tests PRIVATE dazzle::render)
  target_include_directories(dazzle_render_light_tests PRIVATE ../gpu/tests)
  dazzle_deploy(dazzle_render_light_tests WARP DEBUG_LAYER)
  add_test(NAME dazzle_render_light_software_tests COMMAND dazzle_render_light_tests)
  set_tests_properties(dazzle_render_light_tests PROPERTIES TIMEOUT ${DAZZLE_TEST_LIMIT} LABELS hardware)
  set_tests_properties(dazzle_render_light_software_tests PROPERTIES TIMEOUT ${DAZZLE_TEST_LIMIT} ENVIRONMENT DAZZLE_TEST_SOFTWARE=1)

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
