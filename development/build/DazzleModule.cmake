function(dazzle_no_exceptions target)
  target_compile_options(${target} PRIVATE /W4 /permissive- /EHs-c- /utf-8 /MP)
  target_compile_definitions(${target} PRIVATE _HAS_EXCEPTIONS=0 WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE
    _CRT_SECURE_NO_WARNINGS)
endfunction()

function(dazzle_module name)
  set(target dazzle_${name})
  add_library(dazzle::${name} ALIAS ${target})
  dazzle_no_exceptions(${target})
  set_target_properties(${target} PROPERTIES EXPORT_NAME ${name})
  target_include_directories(${target} PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)
  string(TOUPPER "${name}" module_define)
  target_compile_definitions(${target} INTERFACE DAZZLE_HAS_${module_define}=1)
  if(DAZZLE_INSTALL)
    install(TARGETS ${target} EXPORT dazzle-targets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}/$<CONFIG>")
    install(DIRECTORY include/ DESTINATION include)
  endif()
endfunction()

# Copy files for an option of dazzle_deploy(), whose variables this uses.
macro(dazzle_deploy_option option folder)
  if(ARG_${option} OR "${option}" IN_LIST ARG_KEYWORDS_MISSING_VALUES)
    set(wanted 1)
    if(ARG_${option})
      set(wanted "$<CONFIG:${ARG_${option}}>")
      string(REPLACE ";" "," wanted "${wanted}")
    endif()
    # Does nothing in the other configurations.
    set(copy "${CMAKE_COMMAND}" -E copy_if_different ${ARGN} "$<TARGET_FILE_DIR:${target}>${folder}")
    add_custom_command(TARGET ${target} POST_BUILD
      COMMAND "$<${wanted}:${copy}>" COMMAND_EXPAND_LISTS VERBATIM)
  endif()
endmacro()

# dazzle_deploy(target [COMPILER [configuration ...]] [DEBUG_LAYER [configuration ...]] [WARP] [FSR])
#
# Put the Direct3D 12 runtime beside a program and tell Windows to load it. Every executable that links dazzle::gpu needs
# this once. The rest is only for programs that use it:
#   COMPILER     The shader compiler, for dazzle::shaders.
#   DEBUG_LAYER  The checks of DeviceOptions::validation.
#   WARP         The software renderer, for DeviceOptions::software.
#   FSR          The libraries of AMD, for dazzle::fsr.
# The first two may name configurations, such as Debug, and then stay out of all others.
function(dazzle_deploy target)
  cmake_parse_arguments(ARG "WARP;FSR" "" "COMPILER;DEBUG_LAYER" ${ARGN})
  if(ARG_UNPARSED_ARGUMENTS)
    message(FATAL_ERROR "dazzle_deploy does not know ${ARG_UNPARSED_ARGUMENTS}")
  endif()
  set(exports "${PROJECT_BINARY_DIR}/dazzle_agility_exports.cpp")
  file(CONFIGURE OUTPUT "${exports}" @ONLY CONTENT [[
extern "C" {
__declspec(dllexport) extern const unsigned int D3D12SDKVersion = @DAZZLE_AGILITY_VERSION@;
__declspec(dllexport) extern const char *D3D12SDKPath = ".\\D3D12\\";
}
]])
  target_sources(${target} PRIVATE "${exports}")
  if(ARG_WARP AND NOT EXISTS "${DAZZLE_warp_DIR}/bin/x64/d3d10warp.dll")
    message(FATAL_ERROR "WARP comes only with a Dazzle that was built with DAZZLE_BUILD_TESTS")
  endif()
  set(bin "${DAZZLE_agility_DIR}/bin/x64")
  add_custom_command(TARGET ${target} POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:${target}>/D3D12"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${bin}/D3D12Core.dll"
      "$<TARGET_FILE_DIR:${target}>/D3D12"
    VERBATIM)
  dazzle_deploy_option(COMPILER "" "${DAZZLE_dxc_DIR}/bin/x64/dxcompiler.dll" "${DAZZLE_dxc_DIR}/bin/x64/dxil.dll")
  dazzle_deploy_option(DEBUG_LAYER "/D3D12" "${bin}/d3d12SDKLayers.dll")
  if(DAZZLE_storage_DIR)
    add_custom_command(TARGET ${target} POST_BUILD
      COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${DAZZLE_storage_DIR}/bin/x64/dstorage.dll"
        "${DAZZLE_storage_DIR}/bin/x64/dstoragecore.dll" "$<TARGET_FILE_DIR:${target}>"
      VERBATIM)
  endif()
  if(ARG_FSR)
    if(NOT DAZZLE_fsr_DIR)
      message(FATAL_ERROR "This Dazzle was built without the fsr module")
    endif()
    add_custom_command(TARGET ${target} POST_BUILD
      COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${DAZZLE_fsr_DIR}/signedbin/amd_fidelityfx_loader_dx12.dll"
        "${DAZZLE_fsr_DIR}/signedbin/amd_fidelityfx_upscaler_dx12.dll"
        "${DAZZLE_fsr_DIR}/signedbin/amd_fidelityfx_framegeneration_dx12.dll" "$<TARGET_FILE_DIR:${target}>"
      VERBATIM)
  endif()
  if(ARG_WARP)
    # Windows refuses to load it from the folder of the program itself.
    add_custom_command(TARGET ${target} POST_BUILD
      COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:${target}>/WARP"
      COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${DAZZLE_warp_DIR}/bin/x64/d3d10warp.dll"
        "$<TARGET_FILE_DIR:${target}>/WARP"
      VERBATIM)
  endif()
endfunction()

function(dazzle_add_test target)
  cmake_parse_arguments(PARSE_ARGV 1 TEST "" "" "ARGUMENTS")
  add_executable(${target} ${TEST_UNPARSED_ARGUMENTS})
  target_link_libraries(${target} PRIVATE doctest::doctest)
  target_compile_definitions(${target} PRIVATE DOCTEST_CONFIG_NO_EXCEPTIONS_BUT_WITH_ALL_ASSERTS
    DOCTEST_CONFIG_USE_STD_HEADERS)
  dazzle_no_exceptions(${target})
  add_test(NAME ${target} COMMAND ${target} ${TEST_ARGUMENTS})
  set_tests_properties(${target} PROPERTIES TIMEOUT ${DAZZLE_TEST_LIMIT})
endfunction()
