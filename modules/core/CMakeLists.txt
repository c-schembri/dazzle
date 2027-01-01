add_library(dazzle_core STATIC src/result.cpp src/workers.cpp)
dazzle_module(core)
# <dazzle> cannot sit beside the folder of the same name.
target_include_directories(dazzle_core PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/umbrella>
  $<INSTALL_INTERFACE:include/dazzle-umbrella>)
if(DAZZLE_INSTALL)
  install(FILES umbrella/dazzle DESTINATION include/dazzle-umbrella)
endif()
target_compile_features(dazzle_core PUBLIC cxx_std_23)
target_compile_options(dazzle_core PUBLIC /permissive- /Zc:preprocessor)
if(DAZZLE_BUILD_TESTS)
  dazzle_add_test(dazzle_core_tests tests/core.cpp)
  target_link_libraries(dazzle_core_tests PRIVATE dazzle::core)
endif()
